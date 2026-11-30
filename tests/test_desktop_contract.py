import json
import subprocess
import sys
import unittest

WORKER = sys.argv.pop(1)


class DesktopContract(unittest.TestCase):
    def validate(self, parameters=None, **replacements):
        definition = {
            "schemaVersion": 1, "versionId": "work-1", "window": "desktop-window",
            "application": {"image": "C:/Demo/editor.exe", "className": "DemoWindow"},
            "steps": [
                {"id": "edit-first", "action": "setValue", "target": {"automationId": "field", "type": "edit"},
                 "parameter": "field1"},
                {"id": "save-record", "action": "invoke", "target": {"name": "Save", "type": "button"},
                 "observation": {"automationId": "status", "type": "text"}, "contains": "Saved"},
            ],
        }
        message = {"schemaVersion": 1, "requestId": "validate", "command": "validateWorkflow",
                   "workflow": {**definition, **replacements},
                   "parameters": {"field1": "Example"} if parameters is None else parameters}
        result = subprocess.run([WORKER], input=(json.dumps(message) + "\n").encode("utf-8"),
                                capture_output=True, timeout=10, check=True)
        return json.loads(result.stdout)

    def test_generic_workflow_accepts_an_independent_application_and_parameter(self):
        self.assertEqual(self.validate()["event"], "workflowValidated")

    def test_unknown_action_and_unverified_invoke_are_rejected(self):
        for action in ("invoke", "executeCommand"):
            with self.subTest(action=action):
                result = self.validate(steps=[{"id": "action-1", "action": action,
                                               "target": {"name": "Save", "type": "button"}}])
                self.assertEqual(result["event"], "rejected")

    def test_navigation_plan_has_typed_actions_and_pinned_controls(self):
        toggle = {"id": "switch", "action": "toggle",
                  "target": {"automationId": "5102", "type": "checkbox", "expectedName": "Show changes only"},
                  "checked": True}
        read = {"id": "read", "action": "readText",
                "target": {"automationId": "5103", "type": "text"}, "contains": "Changes only"}
        self.assertEqual(self.validate(parameters={}, steps=[toggle, read])["event"], "workflowValidated")
        for invalid in [
            {**toggle, "checked": "true"},
            {**toggle, "target": {"name": "Show changes only", "type": "checkbox", "expectedName": "Show changes only"}},
            {**read, "contains": "  "},
        ]:
            with self.subTest(step=invalid):
                self.assertEqual(self.validate(parameters={}, steps=[invalid])["event"], "rejected")

    def test_visual_click_requires_bounded_coordinates_and_distinct_screen_evidence(self):
        before = ("102030" * 48) + ("e0b080" * 48)
        after = ("b0d030" * 48) + ("4080e0" * 48)
        visual = {"x": 180, "y": 160, "width": 640, "height": 420,
                  "before": before, "after": after, "anchor": ("507090" * 32) + ("b05040" * 32)}
        step = {"id": "click-card", "action": "visualClick", "visual": visual}
        self.assertEqual(self.validate(parameters={}, steps=[step])["event"], "workflowValidated")
        for invalid in [
            {**visual, "x": 640}, {**visual, "y": -1},
            {**visual, "before": "00"}, {**visual, "after": before},
            {**visual, "anchor": "00" * 192}, {**visual, "script": "unsupported"},
        ]:
            with self.subTest(visual=invalid.keys()):
                self.assertEqual(self.validate(parameters={}, steps=[{**step, "visual": invalid}])["event"], "rejected")
        self.assertEqual(self.validate(parameters={}, steps=[{**step, "target": {}}])["event"], "rejected")
        disconnected = {"id": "unrelated-click", "action": "visualClick", "visual": visual}
        result = self.validate(parameters={}, steps=[step, disconnected])
        self.assertEqual(result.get("code"), "unverifiedVisualSequence")


if __name__ == "__main__":
    unittest.main()
