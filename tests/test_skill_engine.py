import json
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

from lingxi_skill.contract import validate
from lingxi_skill.engine import SkillEngine
from lingxi_skill.desktop import DesktopAdapter, recording_diagnostics
from lingxi_skill.recording import draft
from lingxi_skill.store import SkillStore


def workflow():
    return {
        "name": "新建资产记录",
        "targets": {"desk": {"kind": "desktop", "image": "C:/Fixtures/inventory.exe", "className": "Inventory"}},
        "fields": [{"id": "serial", "label": "设备编号"}, {"id": "zone", "label": "存放区"}],
        "steps": [
            {"id": "serial", "target": "desk", "action": "fill", "locator": "serial", "field": "serial"},
            {"id": "zone", "target": "desk", "action": "fill", "locator": "zone", "field": "zone"},
            {"id": "save", "target": "desk", "action": "submit", "locator": "button",
             "verify": {"locator": "result", "field": "serial"}},
        ],
    }


class Fixture:
    def __init__(self):
        self.attributes = {"serial": "", "zone": "", "result": ""}
        self.calls = []
        self.lose_response = False
        self.unavailable = False
        self.submit_receipt = None

    def perform(self, target, step, action, value=None, mode="background"):
        locator = step["locator"]
        self.calls.append((action, locator, mode))
        if action == "read":
            if locator == "result" and self.unavailable:
                return {"status": "blocked", "reason": "Unavailable"}
            return {"status": "ok", "value": self.attributes[locator]}
        if action == "fill":
            self.attributes[locator] = value
        if action == "click":
            self.attributes["result"] = self.submit_receipt or self.attributes["serial"]
            if self.lose_response:
                self.unavailable = True
                return {"status": "unknown"}
        return {"status": "ok"}


class SkillEngineTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.store = SkillStore(Path(directory.name) / "skills.sqlite")
        self.addCleanup(self.store.close)
        self.fixture = Fixture()
        self.engine = SkillEngine(self.store, self.fixture.perform)
        self.addCleanup(self.engine.close)
        self.skill = self.store.save(json.dumps(workflow(), ensure_ascii=False))

    def start(self, text):
        run = self.store.new_run(self.skill)
        return self.engine.start(run["id"], self.skill, text, [])

    def test_reviews_missing_values_after_filling_known_fields(self):
        run = self.start("设备编号: X-001")
        self.assertEqual(run["status"], "review")
        self.assertEqual(self.fixture.attributes["serial"], "X-001")
        self.assertEqual([field["id"] for field in run["review"]["fields"]], ["zone"])
        run = self.engine.resume(run["id"], "fill", {"zone": "B-7"})
        self.assertEqual(run["status"], "approval")
        self.assertEqual([field["value"] for field in run["review"]["fields"]], ["X-001", "B-7"])
        self.assertNotIn(("click", "button", "background"), self.fixture.calls)
        run = self.engine.resume(run["id"], "submit", token=run["review"]["token"])
        self.assertEqual(run["status"], "succeeded")
        self.assertEqual(self.fixture.attributes["result"], "X-001")

    def test_unknown_submit_is_read_back_after_restart_without_resending(self):
        run = self.start("设备编号: X-002\n存放区: A-2")
        self.fixture.lose_response = True
        run = self.engine.resume(run["id"], "submit", token=run["review"]["token"])
        self.assertEqual(run["status"], "blocked")
        self.fixture.unavailable = False
        self.engine.close()
        replacement = SkillEngine(self.store, self.fixture.perform)
        self.addCleanup(replacement.close)
        self.assertEqual(replacement.resume(run["id"], "retry")["status"], "succeeded")
        self.assertEqual(self.fixture.calls.count(("click", "button", "background")), 1)

    def test_version_and_consent(self):
        run = self.start("设备编号: X-003")
        updated = workflow()
        updated["fields"][1]["default"] = "C-9"
        with self.assertRaises(ValueError):
            self.store.save(json.dumps(updated), self.skill["id"])
        self.skill = self.store.save(json.dumps(updated), self.skill["id"], True)
        self.assertEqual(self.skill["version"], 2)
        self.assertEqual(self.engine.resume(run["id"], "fill", {"zone": "E-7"})["version"], 1)
        fresh = self.start("设备编号: X-004")
        self.assertEqual(fresh["version"], 2)
        self.assertEqual(fresh["status"], "approval")
        self.assertEqual(self.fixture.attributes["zone"], "C-9")

    def test_matching_reference_in_an_error_receipt_is_not_success(self):
        updated = workflow()
        updated["steps"][-1].update(timeoutMs=150, verify={
            "locator": "result", "field": "serial", "contains": True, "wholeValue": True,
        })
        self.skill = self.store.save(json.dumps(updated), self.skill["id"])
        for receipt in ("Error: X-008 already exists", "登记失败：X-008", "X-008 | Pending"):
            with self.subTest(receipt=receipt):
                self.fixture.attributes["result"] = ""
                self.fixture.submit_receipt = receipt
                self.fixture.calls.clear()
                run = self.start("设备编号: X-008\n存放区: A-2")
                token = run["review"]["token"]
                self.assertEqual(self.engine.resume(run["id"], "submit", token=token)["status"], "blocked")
                self.assertEqual(self.engine.resume(run["id"], "retry")["status"], "blocked")
                self.assertEqual(self.fixture.calls.count(("click", "button", "background")), 1)
                self.fixture.attributes["result"] = "Saved | X-008"
                self.assertEqual(self.engine.resume(run["id"], "retry")["status"], "succeeded")
        self.fixture.attributes["result"] = "Error: X-008 already exists"
        self.fixture.calls.clear()
        run = self.start("设备编号: X-008\n存放区: A-2")
        self.assertEqual(self.engine.resume(run["id"], "submit", token=run["review"]["token"])["status"], "blocked")
        self.assertNotIn(("click", "button", "background"), self.fixture.calls)

    def test_rechecks_approval_if_target_was_changed_by_another_operator(self):
        run = self.start("设备编号: X-005\n存放区: A-2")
        token = run["review"]["token"]
        self.fixture.attributes["zone"] = "outside-change"
        run = self.engine.resume(run["id"], "submit", token=token)
        self.assertEqual(run["status"], "blocked")
        self.assertNotIn(("click", "button", "background"), self.fixture.calls)
        self.fixture.attributes["zone"] = "A-2"
        run = self.engine.resume(run["id"], "retry")
        self.assertEqual(run["status"], "approval")
        self.assertNotEqual(run["review"]["token"], token)
        self.assertEqual(self.engine.resume(run["id"], "submit", token=run["review"]["token"])["status"], "succeeded")

    def test_explicit_foreground_permission_is_limited_to_the_failed_step(self):
        seen = []

        def backend(target, step, action, value, mode):
            seen.append((step["locator"], action, mode))
            if (step["locator"], action, mode) == ("serial", "fill", "background"):
                return {"status": "blocked", "reason": "Fixture requires explicit foreground"}
            return self.fixture.perform(target, step, action, value, mode)

        self.engine.adapter = backend
        run = self.start("设备编号: X-006\n存放区: C-3")
        self.assertEqual(run["status"], "blocked")
        self.assertNotIn(("serial", "fill", "foreground"), seen)
        run = self.engine.resume(run["id"], "foreground")
        self.assertEqual(run["status"], "approval")
        self.assertIn(("serial", "fill", "foreground"), seen)
        self.assertIn(("zone", "fill", "background"), seen)

    def test_submit_rechecks_context_changed_after_human_review(self):
        document = workflow()
        document["steps"][-1]["when"] = {"locator": "tenant", "equals": "intended-tenant"}
        self.fixture.attributes["tenant"] = "intended-tenant"
        self.skill = self.store.save(json.dumps(document))
        run = self.start("设备编号: X-007\n存放区: C-3")
        self.assertEqual(run["status"], "approval")
        self.fixture.attributes["tenant"] = "unexpected-tenant"
        run = self.engine.resume(run["id"], "submit", token=run["review"]["token"])
        self.assertEqual(run["status"], "blocked")
        self.assertNotIn(("click", "button", "background"), self.fixture.calls)

    def test_recording_merges_focus_click_with_the_following_edit(self):
        target = {"kind": "browser", "url": "https://test.invalid/receive"}
        controls = ["#first", "#second"]
        events = []
        for selector in controls:
            locator = {"selector": selector, "fingerprint": {"tag": "input"}}
            events.extend([{"eventTime": len(events), "target": target, "action": "click", "locator": locator | {"button": "left"}},
                           {"eventTime": len(events) + 1, "target": target, "action": "fill", "locator": locator, "label": selector}])
        document = json.loads(draft("Recorded", events)["document"])
        self.assertEqual([step["action"] for step in document["steps"]], ["fill", "fill"])

    def test_recording_reuses_new_control_names_and_observed_result_references(self):
        from lingxi_skill.inputs import resolve

        target = {"kind": "browser", "url": "https://test.invalid/witness"}
        cue = {"selector": "#polar"}
        outcome = {"selector": "output"}
        result = draft("合成校准", [
            {"target": target, "action": "fill", "locator": cue, "label": "归弦签",
             "fieldLabels": ["锚印凭本"], "fieldContext": "西平台"},
            {"target": target, "action": "click", "locator": {"selector": "#btn"},
             "label": "转册", "submitCandidate": True,
             "resultEvidence": {"kind": "field", "locator": outcome, "fieldLocator": cue, "contains": True}},
        ])
        document = validate(json.loads(result["document"]))
        field = document["fields"][0]
        self.assertEqual(field["context"], "西平台")
        self.assertIn("锚印凭本", field["aliases"])
        self.assertNotIn("default", field)
        self.assertEqual(resolve(document, "锚印凭本：CHRONO-200", [])[0], {field["id"]: "CHRONO-200"})
        self.assertEqual(document["steps"][1]["verify"], {"locator": outcome, "field": field["id"],
                                                         "contains": True, "wholeValue": True})

    def test_recording_verifies_an_ordinary_selection_without_requesting_inputs(self):
        target = {"kind": "browser", "url": "https://test.invalid/witness"}
        control = {"selector": "#wxd"}
        state = control | {"readMode": "selectionState"}
        result = draft("阴角栅", [{"target": target, "action": "click", "locator": control, "label": "审批队列",
                                    "selectionEvidence": {"locator": state, "state": "selected"}}])
        document = validate(json.loads(result["document"]))
        self.assertEqual(document["fields"], [])
        self.assertEqual([item["kind"] for item in result["suggestions"]], ["selection"])
        step = document["steps"][0]
        self.assertEqual(step["action"], "click")
        self.assertEqual(step["verify"], {"locator": state, "equals": "selected"})
        self.assertEqual(step["when"], {"locator": state, "equals": "unselected"})
        self.skill = self.store.save(result["document"])
        calls = []
        selected = False

        def perform(target, step, action, value, mode):
            nonlocal selected
            calls.append(action)
            if action == "read":
                return {"status": "ok", "value": "selected" if selected else "unselected"}
            selected = not selected
            return {"status": "ok"}

        self.engine.adapter = perform
        self.assertEqual(self.start("")["status"], "succeeded")
        self.assertEqual(self.start("")["status"], "succeeded")
        self.assertTrue(selected)
        self.assertEqual(calls.count("click"), 1)

    def test_unknown_receipt_change_suggests_a_location_without_claiming_success(self):
        target = {"kind": "desktop", "image": "C:/Fixtures/inventory.exe", "className": "Inventory"}
        result = draft("合成回执", [{"target": target, "action": "click", "locator": "control", "label": "记册",
                                     "submitCandidate": True, "resultEvidence": {"kind": "changed", "locator": "receipt"}}])
        step = json.loads(result["document"])["steps"][0]
        self.assertEqual(step["suggestedVerifyLocator"], "receipt")
        self.assertNotIn("verify", step)
        self.assertIn("结果位置", next(item["detail"] for item in result["suggestions"] if item["kind"] == "needsReview"))

    def test_windows_recording_recovery_retains_events_and_explains_empty_capture(self):
        desktop = DesktopAdapter("fixture-worker.exe")
        desktop.events.append({"event": "skillRecorded", "action": "click"})
        with patch.object(desktop, "_request", side_effect=TimeoutError):
            recorded, warnings = desktop.record_stop()
        self.assertEqual(recorded, desktop.events)
        self.assertIn("已保留", warnings[0])
        diagnostics = recording_diagnostics({"stats": {"pointerDown": 0, "keyboardDown": 0, "events": 0}})
        self.assertIn("0 次点击、0 次按键", diagnostics[0])
        filtered = recording_diagnostics({"stats": {"pointerDown": 0, "keyboardDown": 0, "events": 0,
                                                    "hookPointerDown": 4, "hookKeyboardDown": 2}})
        self.assertIn("鼠标钩子 4 次", filtered[0])
        silent = recording_diagnostics({"stats": {"pointerDown": 0, "keyboardDown": 0, "events": 0,
                                                  "hookPointerDown": 0, "inputDesktop": "different"}})
        self.assertIn("同一桌面", silent[0])

    def test_recording_suggests_field_aliases_and_supported_result_without_demo_value(self):
        from lingxi_skill.inputs import resolve

        target = {"kind": "browser", "url": "https://test.invalid/enrol"}
        result = draft("合成登记", [
            {"eventTime": 1, "target": target, "action": "fill", "locator": {"selector": "#mail"},
             "fieldType": "text", "label": "Email address", "value": "private-demo@example.invalid"},
            {"eventTime": 2, "target": target, "action": "click", "locator": {"selector": "#register"},
             "label": "提交", "submitCandidate": True, "resultEvidence": {
                 "kind": "status", "locator": {"selector": "#status"}, "text": "提交成功"}},
        ])
        self.assertNotIn("private-demo@example.invalid", json.dumps(result))
        document = json.loads(result["document"])
        field = document["fields"][0]
        self.assertEqual(field["type"], "email")
        self.assertNotIn("default", field)
        self.assertEqual(resolve(document, "电子邮箱：new@example.invalid", [])[0], {field["id"]: "new@example.invalid"})
        self.assertEqual(document["steps"][1]["verify"], {"locator": {"selector": "#status"}, "equals": "提交成功"})
        self.assertEqual({suggestion["kind"] for suggestion in result["suggestions"]}, {"field", "submit", "verification"})

    def test_recording_only_suggests_readback_from_recognized_proof_and_prior_fields(self):
        target = {"kind": "browser", "url": "https://test.invalid/enrol"}
        reference = {"selector": "#reference"}
        actions = [{"eventTime": 1, "target": target, "action": "fill", "locator": reference, "label": "Batch reference"}]
        submit = {"eventTime": 2, "target": target, "action": "click", "locator": {"selector": "#save"},
                  "label": "保存", "submitCandidate": True, "verifyLocator": {"selector": "#status"}}
        result = draft("合成登记", actions + [submit | {"resultEvidence": {
            "kind": "field", "locator": {"selector": "#status"}, "fieldLocator": reference, "contains": True}}])
        document = json.loads(result["document"])
        self.assertEqual(document["steps"][1]["verify"], {"locator": {"selector": "#status"}, "field": "input1",
                                                         "contains": True, "wholeValue": True})
        for evidence in ({}, {"kind": "field", "locator": reference, "fieldLocator": {"selector": "#unobserved"}},
                         {"kind": "status", "locator": reference, "text": "私人资料 1234"}):
            with self.subTest(evidence=evidence):
                unresolved = draft("合成登记", actions + [submit | {"resultEvidence": evidence}])
                self.assertNotIn("verify", json.loads(unresolved["document"])["steps"][1])
                self.assertIn("needsReview", {suggestion["kind"] for suggestion in unresolved["suggestions"]})
                self.assertNotIn("私人资料", unresolved["document"])

    def test_recording_does_not_guess_between_same_kind_fields_or_different_dates(self):
        target = {"kind": "browser", "url": "https://test.invalid/enrol"}
        labels = ["Email address", "邮箱", "报到日期", "合同生效日"]
        document = json.loads(draft("合成登记", [
            {"eventTime": index, "target": target, "action": "fill", "locator": {"selector": f"#input{index}"}, "label": label}
            for index, label in enumerate(labels)
        ])["document"])
        self.assertTrue(all("aliases" not in field for field in document["fields"][:2]))
        self.assertNotIn("合同生效日期", document["fields"][2]["aliases"])
        self.assertIn("合同生效日期", document["fields"][3]["aliases"])

    def test_complete_reference_check_does_not_match_a_different_record(self):
        document = workflow()
        step = document["steps"][-1]
        condition = {"locator": "result", "field": "serial", "contains": True, "wholeValue": True}
        state = {"document": document, "values": {"serial": "X-004"}}
        for other in ("X-0041", "ABC-X-004", "X-004/3", "X-004.2"):
            self.fixture.attributes["result"] = f"Saved | {other}"
            self.assertFalse(self.engine.match(state, step, condition))
        self.fixture.attributes["result"] = "Saved | X-004 | 1"
        self.assertTrue(self.engine.match(state, step, condition))

    def test_same_name_automatic_source_is_not_reused_for_distinct_fields(self):
        from lingxi_skill.inputs import resolve

        recorded = draft("合成登记", [
            {"target": {"kind": "browser", "url": "https://test.invalid/entry"}, "action": "fill",
             "locator": {"selector": f"#input{index}"}, "label": label}
            for index, label in enumerate(("日期", "日期", "输入 3"))
        ])
        self.assertEqual([item["kind"] for item in recorded["suggestions"]], ["fieldReview"] * 3)
        document = {"fields": [{"id": "initial", "label": "日期"}, {"id": "final", "label": "日期"}]}
        values, issues, _ = resolve(document, "日期：2026-09-23", [])
        self.assertEqual(values, {})
        self.assertEqual(set(issues), {"initial", "final"})
        document["fields"][0]["source"] = "开始日期"
        document["fields"][1]["source"] = "结束日期"
        values, issues, _ = resolve(document, "开始日期：2026-09-23\n结束日期：2026-10-01", [])
        self.assertEqual(values, {"initial": "2026-09-23", "final": "2026-10-01"})
        self.assertEqual(issues, {})

    def test_elevated_window_warning_is_available_as_soon_as_recording_starts(self):
        desktop = DesktopAdapter("fixture-worker.exe")
        ready = {"event": "skillRecordingReady", "higherIntegrityTargets": 1}
        with patch.object(desktop, "_start"), patch.object(desktop, "_request", return_value=ready):
            warnings = desktop.record_start([{"hwnd": "123"}])
        self.assertTrue(desktop.recording)
        self.assertEqual(len(warnings), 1)
        self.assertIn("权限高于灵犀", warnings[0])
        self.assertIn("以管理员身份运行", warnings[0])
