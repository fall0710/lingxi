import json
import os
import unittest
from unittest.mock import patch

from ai.contract import ContractError
from tools.plan_desktop import respond, validate_actions


CONTROLS = [
    {"id": "c1", "role": "list", "label": "Sections", "options": [
        {"id": "o1", "label": "Maintenance"}, {"id": "o2", "label": "Release notes"}]},
    {"id": "c2", "role": "toggle", "label": "Show changes only", "checked": False},
    {"id": "c3", "role": "text", "label": "Overview"},
    {"id": "c4", "role": "button", "label": "Refresh"},
    {"id": "c5", "role": "text", "label": "Ready"},
]
PLAN = {"steps": [
    {"action": "select", "controlId": "c1", "optionId": "o2"},
    {"action": "toggle", "controlId": "c2", "checked": True},
    {"action": "read", "controlId": "c3", "contains": "Changes only"},
], "after": "finish"}


class DesktopTaskPlanTests(unittest.TestCase):
    @staticmethod
    def projected_reply(_, payload, token, **options):
        controls = payload["controls"]
        return {"steps": [
            {"action": "select", "controlId": controls[0]["id"], "optionId": controls[0]["options"][1]["id"]},
            {"action": "read", "controlId": controls[2]["id"]},
        ], "after": "finish"}

    def test_accepts_multi_step_non_form_task(self):
        self.assertEqual(validate_actions(PLAN, CONTROLS), PLAN)

    def test_checks_every_control_option_and_postcondition(self):
        invalid = [
            {"action": "select", "controlId": "c1", "optionId": "n/a"},
            {"action": "invoke", "controlId": "c4", "observeId": "c5"},
            {"action": "invoke", "controlId": "c4", "observeId": "c2", "contains": "Ready"},
            {"action": "toggle", "controlId": "c1", "checked": True},
            {"action": "read", "controlId": "c3", "command": "launch"},
            {"action": "invoke", "controlId": "c4", "observeId": "c5", "contains": "  "},
        ]
        for step in invalid:
            with self.subTest(step=step), self.assertRaises(ContractError):
                validate_actions({"steps": [step], "after": "finish"}, CONTROLS)

    def test_allows_requesting_another_observation_only_after_actions(self):
        plan = {"steps": PLAN["steps"][:1], "after": "observeAgain"}
        self.assertEqual(validate_actions(plan, CONTROLS), plan)
        with self.assertRaises(ContractError):
            validate_actions({"steps": [], "after": "observeAgain"}, CONTROLS)

    def test_uses_readiness_condition_after_a_change(self):
        steps = PLAN["steps"][:2] + [{"action": "read", "controlId": "c3"}]
        with self.assertRaises(ContractError):
            validate_actions({"steps": steps, "after": "finish"}, CONTROLS)
        current = {"steps": [steps[-1]], "after": "finish"}
        self.assertEqual(validate_actions(current, CONTROLS), current)

    @patch("tools.plan_desktop.complete_json")
    def test_does_not_send_secrets_or_unapproved_locator_data(self, complete):
        request = {"schemaVersion": 1, "requestId": "navigation-1", "command": "planDesktop",
                   "task": "Open Release notes and read the overview. contact person@example.invalid",
                   "controls": CONTROLS + [{"id": "c6", "role": "text", "label": "Password: sample-secret"}]}
        complete.side_effect = self.projected_reply
        with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "test-token"}):
            result = respond(json.dumps(request).encode())
            invalid = {**request, "controls": [{**CONTROLS[0], "locator": "local-selector"}]}
            rejected = respond(json.dumps(invalid).encode())
        self.assertEqual(result["event"], "desktopPlanned")
        self.assertTrue(result["requiresConfirmation"])
        self.assertEqual(rejected["code"], "invalidRequest")
        payload = json.dumps(complete.call_args.args[1])
        self.assertNotIn("sample-secret", payload)
        self.assertNotIn("person@example.invalid", payload)
        self.assertNotIn("local-selector", payload)

    @patch("tools.plan_desktop.complete_json")
    def test_prior_progress_remains_local(self, complete):
        complete.side_effect = self.projected_reply
        request = {"schemaVersion": 1, "requestId": "round-2", "command": "planDesktop",
                   "task": "Review release notes", "controls": CONTROLS,
                   "progress": "Opened search\nPassword: sample-secret"}
        with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "test-token"}):
            self.assertEqual(respond(json.dumps(request).encode())["event"], "desktopPlanned")
        self.assertEqual(set(complete.call_args.args[1]), {"controls"})
        self.assertNotIn("Opened search", json.dumps(complete.call_args.args[1]))


if __name__ == "__main__":
    unittest.main()
