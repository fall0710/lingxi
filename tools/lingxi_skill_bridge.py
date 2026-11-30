"""UTF-8 JSON Lines service for the Lingxi Qt Skills workspace."""

import argparse
import json
import os
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


if not __package__:
    root = Path(__file__).resolve().parent
    sys.path.insert(0, str(root if (root / "lingxi_skill").is_dir() else root.parent))

# LangGraph checkpoints are local; inherited tracing settings must not export graph state.
os.environ["LANGSMITH_TRACING"] = "false"
os.environ["LANGCHAIN_TRACING_V2"] = "false"
os.environ["LANGCHAIN_TRACING"] = "false"

from lingxi_skill.browser import BrowserAdapter
from lingxi_skill.contract import require, string
from lingxi_skill.desktop import DesktopAdapter
from lingxi_skill.engine import SkillEngine
from lingxi_skill.recording import draft
from lingxi_skill.store import SkillStore


class Bridge:
    def __init__(self, path, worker):
        self.store = SkillStore(path)
        self.desktop = DesktopAdapter(worker)
        self.browser = BrowserAdapter(profile_dir=path.parent / (path.stem + "-browser"))
        self.engine = SkillEngine(self.store, self.perform)
        self.jobs = ThreadPoolExecutor(max_workers=1, thread_name_prefix="lingxi-skill")
        self.job = None
        self.job_run_id = None
        self.recording = (False, False)

    def perform(self, target, step, action, value=None, mode="background"):
        return (self.browser if target["kind"] == "browser" else self.desktop).perform(target, step, action, value, mode)

    def close(self):
        self.jobs.shutdown(wait=True, cancel_futures=True)
        self.engine.close()
        self.desktop.close()
        self.browser.close()

    def idle(self):
        return self.job is None or self.job.done()

    def enqueue(self, run_id, function, *arguments):
        require(self.idle() and not any(self.recording), "请先结束当前录制或等待执行暂停")

        def work():
            try:
                return function(run_id, *arguments)
            except ValueError as error:
                current = self.store.run(run_id)
                self.store.snapshot(run_id, message=str(error), status=current["status"])
            except Exception:
                # Never print object reprs from a failed graph node; they may contain raw business values.
                self.store.snapshot(run_id, status="blocked", message="运行已中断，可以尝试从本地检查点恢复")
            return self.store.run(run_id)

        self.job_run_id = run_id
        self.job = self.jobs.submit(work)
        return self.run_result(run_id)

    def run_result(self, run_id):
        return {"run": self.store.run(run_id), "busy": run_id == self.job_run_id and not self.idle()}

    def record_start(self, request):
        require(self.idle() and not any(self.recording), "请先结束当前录制或等待执行暂停")
        windows = request.get("windows", [])
        browser = request.get("browser") is True
        require(isinstance(windows, list) and len(windows) <= 16 and (windows or browser), "请选择录制目标")
        warnings = self.desktop.record_start(windows) if windows else []
        try:
            if browser:
                self.browser.record_start()
        except Exception:
            if windows:
                self.desktop.record_stop()
            raise
        self.recording = bool(windows), browser
        return {"recording": True, "warnings": warnings}

    def record_stop(self, name):
        require(any(self.recording), "当前没有录制")
        use_windows, use_browser = self.recording
        self.recording = (False, False)
        events, warnings = [], []
        if use_windows:
            try:
                captured, diagnostics = self.desktop.record_stop()
                events.extend(captured)
                warnings.extend(diagnostics if isinstance(diagnostics, list) else [])
            except (OSError, ValueError):
                warnings.append("Windows 录制连接已中断，已保留其他适配器的步骤")
        if use_browser:
            try:
                captured = self.browser.record_stop()
                events.extend(captured)
                warnings.extend(self.browser.recording_warnings)
                if not captured and not self.browser.recording_warnings:
                    warnings.append("录制浏览器没有收到页面操作。请在灵犀打开的专用浏览器页面中演示。")
            except (OSError, RuntimeError, ValueError):
                warnings.append("浏览器录制连接已中断，已保留其他适配器的步骤")
        result = draft(name, events)
        if warnings and result["stepCount"] == 0:
            result["warnings"] = warnings
        else:
            result["warnings"] += warnings
        return result

    def select_skill(self, skill_id, instruction):
        all_skills = self.store.skills()
        if skill_id:
            choices = [skill for skill in all_skills if skill["id"] == skill_id]
        else:
            choices = [skill for skill in all_skills if skill["name"].casefold() in instruction.casefold()]
            if choices:
                longest = max(len(skill["name"]) for skill in choices)
                choices = [skill for skill in choices if len(skill["name"]) == longest]
            elif len(all_skills) == 1:
                choices = all_skills
        require(len(choices) == 1, "请在指令中写明 Skill 名称，或在界面上选择 Skill")
        return choices[0]

    def request(self, request):
        method = request.get("method")
        if method == "listSkills":
            return {"skills": self.store.skills()}
        if method == "saveSkill":
            return self.store.save(request.get("document"), request.get("skillId"), request.get("confirmDefaults"))
        if method == "openBrowser":
            require(self.idle() and not any(self.recording), "请先结束正在执行或录制的任务")
            return self.browser.open(request.get("url", ""))
        if method == "recordStart":
            return self.record_start(request)
        if method == "recordStop":
            return self.record_stop(str(request.get("name", ""))[:120])
        if method == "listRuns":
            return {"runs": self.store.runs()}
        if method == "getRun":
            return self.run_result(request.get("runId"))
        if method == "startRun":
            require(self.idle() and not any(self.recording), "请先结束当前录制或等待执行暂停")
            instruction = request.get("instruction", "")
            attachments = request.get("attachments", [])
            require(isinstance(instruction, str) and len(instruction) <= 16000, "指令过长或格式无效")
            require(isinstance(attachments, list) and len(attachments) <= 12 and all(string(item, 4096) for item in attachments), "附件列表无效")
            skill = self.select_skill(request.get("skillId"), instruction)
            run = self.store.new_run(skill)
            return self.enqueue(run["id"], self.engine.start, skill, instruction, attachments)
        if method == "continueRun":
            run_id = request.get("runId")
            run = self.store.run(run_id)
            require(run["status"] in {"running", "review", "approval", "blocked"}, "该运行已经结束")
            decision = request.get("decision")
            if run["status"] == "running":
                require(decision in {"retry", "foreground"}, "中断的运行需要恢复检查点")
                return self.enqueue(run_id, self.engine.recover)
            if run["status"] == "blocked" and run["message"].startswith("运行已中断"):
                return self.enqueue(run_id, self.engine.recover)
            return self.enqueue(run_id, self.engine.resume, decision, request.get("values"), request.get("token"))
        raise ValueError("不支持的 Skill 服务请求")


def response_for(bridge, request):
    if not isinstance(request, dict) or not string(request.get("id"), 180):
        return {"id": "", "ok": False, "error": "无效的请求标识"}
    request_id = request["id"]
    try:
        return {"id": request_id, "ok": True, "result": bridge.request(request)}
    except ValueError as error:
        return {"id": request_id, "ok": False, "error": str(error)}
    except (OSError, RuntimeError):
        return {"id": request_id, "ok": False, "error": "目标执行适配器不可用，请核对目标窗口和录制浏览器"}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--db", required=True, type=Path)
    parser.add_argument("--worker", required=True, type=Path)
    options = parser.parse_args()
    bridge = Bridge(options.db.resolve(), str(options.worker.resolve()))
    try:
        for line in sys.stdin.buffer:
            try:
                request = json.loads(line) if len(line) < 900_000 else None
            except (ValueError, RecursionError):
                request = None
            response = response_for(bridge, request)
            sys.stdout.buffer.write(json.dumps(response, ensure_ascii=False).encode("utf-8") + b"\n")
            sys.stdout.buffer.flush()
    finally:
        bridge.close()


if __name__ == "__main__":
    main()
