import json
import os
import queue
import subprocess
import threading
import uuid


class DesktopAdapter:
    def __init__(self, worker):
        self.worker = worker
        self.process = None
        self.responses = None
        self.events = []
        self.recording = False
        self.lock = threading.Lock()

    def _receive(self, process, responses, events):
        for line in process.stdout:
            try:
                reply = json.loads(line)
            except (UnicodeError, ValueError):
                continue
            if not isinstance(reply, dict):
                continue
            if reply.get("event") == "skillRecorded":
                if len(events) < 10000:
                    events.append(reply)
            else:
                responses.put(reply)
        responses.put(None)

    def _start(self):
        if self.process and self.process.poll() is None:
            return
        self.responses = queue.Queue()
        self.events = []
        env = {key: value for key, value in os.environ.items() if not key.upper().startswith(
            ("DEEPSEEK_", "LANGSMITH_", "LANGCHAIN_", "LINGXI_LOCAL_MODEL_"))}
        self.process = subprocess.Popen([self.worker], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL, env=env,
                                        creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        threading.Thread(target=self._receive, args=(self.process, self.responses, self.events), daemon=True).start()

    def _request(self, command, **args):
        request_id = str(uuid.uuid4())
        self._start()
        try:
            self.process.stdin.write(json.dumps({"schemaVersion": 1, "requestId": request_id, "command": command, **args},
                                                ensure_ascii=False).encode("utf-8") + b"\n")
            self.process.stdin.flush()
            while True:
                response = self.responses.get(timeout=7)
                if response is None:
                    raise OSError("Windows 执行器已退出")
                if response.get("requestId") == request_id:
                    return response
                if command == "stopSkillRecording" and response.get("event") == "skillRecordingStopped" and response.get("reason"):
                    return response
        except (OSError, queue.Empty) as error:
            self.close()
            raise TimeoutError("Windows 执行器没有在期限内响应") from error

    def perform(self, target, step, action, value=None, mode="background"):
        args = {key: step[key] for key in ("locator", "keys", "delta", "endLocator") if key in step}
        if value is not None and action in {"fill", "paste"}:
            args["value"] = value
        if step.get("action") == "submit":
            args["approved"] = True
        with self.lock:
            reply = self._request("skillAction", target=target, action=action, mode=mode, **args)
        if reply.get("event") != "skillActionResult":
            return {"status": "unknown", "reason": "无法确认 Windows 执行器是否已发出动作"}
        return reply

    def record_start(self, windows):
        with self.lock:
            self._start()
            self.events.clear()
            response = self._request("recordSkillDesktop", windows=windows)
            if response.get("event") != "skillRecordingReady":
                raise ValueError("Windows 录制未启动。请核对选定窗口是否仍然打开。")
            self.recording = True
            return integrity_warnings(response)

    def record_stop(self):
        with self.lock:
            captured = self.events
            try:
                response = self._request("stopSkillRecording")
                if response.get("event") != "skillRecordingStopped":
                    raise ValueError("Windows 执行器未确认录制停止")
                return list(captured), recording_diagnostics(response)
            except (OSError, ValueError):
                return list(captured), ["Windows 录制中断。已保留中断前收到的步骤。" if captured else "Windows 录制中断，执行器没有返回步骤。"]
            finally:
                self.recording = False

    def close(self):
        if not self.process:
            return
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(timeout=2)
        self.process.stdin.close()
        self.process.stdout.close()
        self.process = None


def integrity_warnings(status):
    if not status.get("higherIntegrityTargets"):
        return []
    return ["有选定窗口的权限高于灵犀，Windows 可能限制录制与回放。"
            "如果业务软件支持普通权限启动，优先以普通权限重开它。"
            "如果业务软件必须使用管理员权限且你的环境允许，请退出灵犀，右键 lingxi.exe 选择「以管理员身份运行」后重试。"]


def recording_diagnostics(response):
    warnings = []
    reason = response.get("reason")
    if reason == "recordingTimedOut":
        warnings.append("Windows 录制已达到 15 分钟上限。")
    elif reason == "recordingQueueOverflow":
        warnings.append("Windows 控件响应慢，录制队列已满。已保留之前收到的步骤。")
    elif reason:
        warnings.append("Windows 录制提前结束。已保留之前收到的步骤。")
    stats = response.get("stats")
    if not isinstance(stats, dict):
        return warnings
    down, keys, gestures = (int(stats.get(key, 0)) for key in ("pointerDown", "keyboardDown", "gestures"))
    unresolved = int(stats.get("unresolved", 0))
    points = int(stats.get("coordinateClicks", 0))
    hook_clicks, poll_clicks, hook_keys = (int(stats.get(key, 0)) for key in
                                          ("hookPointerDown", "polledPointerDown", "hookKeyboardDown"))
    hosted_keys = int(stats.get("hostedKeyboardDown", 0))
    warnings.extend(integrity_warnings(stats))
    if stats.get("keyboardHook") is False:
        warnings.append("Windows 键盘监听未能启动。当前录制只能使用可用的鼠标输入路径。")
    if not stats.get("events"):
        if not (down or keys):
            if "hookPointerDown" not in stats:
                warnings.append("Windows 录制已启动，选定窗口收到 0 次点击、0 次按键。")
            elif hook_clicks or poll_clicks or hook_keys:
                warnings.append(f"Windows 收到了输入（鼠标钩子 {hook_clicks} 次、后备鼠标 {poll_clicks} 次、键盘 {hook_keys} 次），"
                                "其中归属于选定窗口的有 0 次点击、0 次按键。点击灵犀的停止按钮也计入收到的输入。")
            elif stats.get("inputDesktop") in {"different", "unavailable"}:
                warnings.append("录制器没有收到输入，且无法确认它与当前输入桌面处于同一桌面。")
            else:
                warnings.append("录制期间，Windows 输入监听没有观察到鼠标点击或按键。")
        elif not gestures:
            warnings.append(f"选定窗口收到 {down} 次鼠标按下、{keys} 次按键，未形成完整的可录制动作。")
    if hosted_keys:
        warnings.append(f"检测到 {hosted_keys} 次输入发生在跨进程嵌入控件中。该路径只录制鼠标点击。")
    if stats.get("hostedUnresolved"):
        warnings.append("有嵌入控件点击缺少可验证的接收窗口身份，未生成步骤。")
    if unresolved:
        warnings.append(f"有 {unresolved} 次动作未能定位到可复用控件。")
    if points:
        warnings.append(f"有 {points} 次点击已按窗口坐标录制。请在保存前核对位置并配置结果验证。")
    return warnings
