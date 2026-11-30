"""Run the product bridge through a real Windows source and a managed Chromium destination."""

import argparse
import contextlib
import http.server
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

from openpyxl import Workbook

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from lingxi_skill.browser import BrowserAdapter
from tests.test_skill_browser import Fixture
from tools.lingxi_skill_bridge import Bridge


def until(check, detail):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        time.sleep(0.08)
    raise AssertionError(detail)


def same(value, expected):
    if value != expected:
        raise AssertionError(f"expected {expected!r}, found {value!r}")


def native_submission(bridge, fixture, folder, lifespan):
    artifact = folder / "submitted-candidate.json"
    app = subprocess.Popen([str(fixture.resolve()), "--record", str(artifact)])
    lifespan.callback(app.wait, 5)
    lifespan.callback(app.terminate)
    target = {"kind": "desktop", "image": str(fixture.resolve()), "className": "Lingxi.ResumeFixture.v1"}
    status = {"kind": "uia", "controlType": "Text", "automationId": "2105"}
    fields = [{"id": "name", "label": "姓名"}, {"id": "email", "label": "电子邮箱", "type": "email"},
              {"id": "phone", "label": "联系电话", "type": "phone"}]
    steps = [{"id": "write_" + field["id"], "target": "client", "action": "fill", "field": field["id"],
              "locator": {"kind": "uia", "controlType": "Edit", "automationId": str(control)}}
             for field, control in zip(fields, (2101, 2102, 2103))]
    steps.append({"id": "accept", "target": "client", "action": "submit",
                  "locator": {"kind": "uia", "controlType": "Button", "automationId": "2104"},
                  "verify": {"locator": status, "equals": "1|saved"}})
    skill = {"name": "候选人合成验证", "fields": fields, "targets": {"client": target}, "steps": steps}
    bridge.request({"method": "saveSkill", "document": json.dumps(skill, ensure_ascii=False)})
    until(lambda: bridge.desktop.perform(target, {"locator": status}, "read").get("value") == "0|idle", "Native submission fixture unavailable")
    data = {"name": "Synthetic Applicant", "email": "fixture@example.invalid", "phone": "+1 202 555 0161"}
    instruction = "使用候选人合成验证\n" + "\n".join(f"{field['label']}：{data[field['id']]}" for field in fields)
    queued = bridge.request({"method": "startRun", "instruction": instruction})["run"]
    until(bridge.idle, "native Skill did not pause")
    run = bridge.store.run(queued["id"])
    same(run["status"], "approval")
    same({field["id"]: field["value"] for field in run["review"]["fields"]}, data)
    same(artifact.exists(), False)
    bridge.request({"method": "continueRun", "runId": run["id"], "decision": "submit", "token": run["review"]["token"]})
    until(bridge.idle, "native confirmed submit did not complete")
    same(bridge.store.run(run["id"])["status"], "succeeded")
    same(json.loads(artifact.read_text(encoding="utf-8")), data)
    return {"status": bridge.desktop.perform(target, {"locator": status}, "read")["value"], "artifact": data}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("worker", type=Path)
    parser.add_argument("fixture", type=Path)
    parser.add_argument("submit_fixture", type=Path)
    parser.add_argument("evidence", type=Path)
    options = parser.parse_args()
    evidence = {}
    with contextlib.ExitStack() as lifespan:
        folder = Path(lifespan.enter_context(tempfile.TemporaryDirectory()))
        server = lifespan.enter_context(http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        lifespan.callback(server.shutdown)
        app = subprocess.Popen([str(options.fixture.resolve()), str(folder), "normal"])
        lifespan.callback(app.wait, 5)
        lifespan.callback(app.terminate)
        bridge = Bridge(folder / "test.sqlite3", str(options.worker.resolve()))
        bridge.browser.close()
        browser = BrowserAdapter(folder / "browser", headless=True)
        bridge.browser = browser
        lifespan.callback(bridge.close)
        lifespan.callback(browser.close, True)

        url = f"http://127.0.0.1:{server.server_port}/handoff"
        desk = {"kind": "desktop", "image": str(options.fixture.resolve()), "className": "Lingxi.ReportFixture.v1"}
        web = {"kind": "browser", "url": url}
        source = {"kind": "uia", "controlType": "Edit", "automationId": "1001"}
        batch, notes, outcome = ({"selector": selector} for selector in ("#batch", "#notes", "#outcome"))
        same(bridge.request({"method": "openBrowser", "url": url})["url"], url)
        bridge.request({"method": "recordStart", "windows": [], "browser": True})
        same(browser.perform(web, {"locator": batch}, "fill", "DEMONSTRATION-ONLY")["status"], "ok")
        same(browser.perform(web, {"locator": notes}, "fill", "DO-NOT-SAVE-DEMO")["status"], "ok")
        same(browser.perform(web, {"locator": {"selector": "#commit"}, "action": "submit"}, "click")["status"], "ok")
        recorded = bridge.request({"method": "recordStop", "name": "库存条码转交"})["document"]
        if "DEMONSTRATION-ONLY" in recorded or "DO-NOT-SAVE-DEMO" in recorded:
            raise AssertionError("recording retains demonstration values")
        skill = json.loads(recorded)
        same([step["action"] for step in skill["steps"] if step["action"] != "hover"], ["fill", "fill", "submit"])
        skill["targets"]["sourceApp"] = desk
        reference, packaging = [field["id"] for field in skill["fields"]]
        skill["fields"] = [field for field in skill["fields"] if field["id"] != reference]
        for step in skill["steps"]:
            if step.get("field") == reference:
                step["action"] = "paste"
                step.pop("field")
            if step["action"] == "submit":
                step["verify"] = {"locator": outcome, "field": packaging, "contains": True}
        skill["steps"].insert(0, {"id": "readNative", "target": "sourceApp", "action": "copy", "locator": source})
        saved = bridge.request({"method": "saveSkill", "document": json.dumps(skill, ensure_ascii=False)})

        def run_once(serial, detail, version, column):
            browser.open(url)
            until(lambda: bridge.desktop.perform(desk, {"locator": source}, "read")["status"] == "ok", "Windows source unavailable")
            same(bridge.desktop.perform(desk, {"locator": source}, "fill", serial)["status"], "ok")
            attachment = folder / f"attachment-{version}.xlsx"
            book = Workbook()
            book.active.append([column, detail])
            book.save(attachment)
            book.close()
            queued = bridge.request({"method": "startRun", "instruction": "请使用库存条码转交处理这份附件", "attachments": [str(attachment)]})
            run_id = queued["run"]["id"]
            until(bridge.idle, "workflow did not pause")
            run = bridge.store.run(run_id)
            same((run["status"], run["version"]), ("approval", version))
            same([field["value"] for field in run["review"]["fields"]], [serial, detail])
            same(browser.perform(web, {"locator": outcome}, "read")["value"], "No record")
            bridge.request({"method": "continueRun", "runId": run_id, "decision": "submit", "token": run["review"]["token"]})
            until(bridge.idle, "approved workflow did not complete")
            result = bridge.store.run(run_id)
            same(result["status"], "succeeded")
            actual = browser.perform(web, {"locator": outcome}, "read")["value"]
            same(actual, f"{serial} | {detail} | 1")
            return {"version": result["version"], "approval": [serial, detail], "readBack": actual}

        packaging_field = skill["fields"][0]
        evidence["firstRun"] = run_once("2026-11-24", "crate A", 1, packaging_field["label"])
        packaging_field["source"] = "Handling instructions"
        next_version = bridge.request({"method": "saveSkill", "skillId": saved["id"], "document": json.dumps(skill, ensure_ascii=False)})
        same(next_version["version"], 2)
        evidence["editedRule"] = run_once("2026-11-25", "crate B", 2, "Handling instructions")
        evidence["targets"] = ["Windows report fixture (UIA scoped copy)", "managed Chromium inventory handoff (recorded DOM steps)"]
        evidence["nativeSubmission"] = native_submission(bridge, options.submit_fixture, folder, lifespan)

    options.evidence.parent.mkdir(parents=True, exist_ok=True)
    options.evidence.write_text(json.dumps(evidence, ensure_ascii=False, indent=2), encoding="utf-8")
    print(json.dumps(evidence, ensure_ascii=True))


if __name__ == "__main__":
    main()
