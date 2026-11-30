import json
import os
import subprocess
import sys
import unittest
from unittest.mock import patch

from ai.contract import ContractError, parse_request, validate_proposal
from ai.suggest_draft import query_deepseek, respond
from tools.suggest_report import make_request, preview

REQUEST = {
    "schemaVersion": 1,
    "requestId": "report-demo",
    "command": "suggestDraft",
    "steps": [
        {"stepId": "set-report-date", "role": "reportDate", "observed": True},
        {"stepId": "query", "role": "query", "observed": True},
    ],
}
PROPOSAL = {"steps": [
    {"stepId": "set-report-date", "label": "填写报表日期",
     "parameter": {"type": "date", "source": "runtime"}, "check": "valueEquals"},
    {"stepId": "query", "label": "查询报表", "check": "freshResult"},
]}


def fake_process(output):
    return [sys.executable, "-c", f"import sys; sys.stdin.read(); print({output!r})"]


class SuggestDraftTest(unittest.TestCase):
    def test_accepts_only_known_roles_fields_and_types(self):
        request = parse_request(REQUEST)
        self.assertEqual(validate_proposal(PROPOSAL, request), PROPOSAL)
        for change in (
            {"stepId": "fabricated"},
            {"action": "invoke"},
            {"check": "alwaysPass"},
            {"parameter": {"type": "enum", "source": "runtime"}},
            {"parameter": {"type": "date", "source": "today"}},
        ):
            with self.subTest(change=change):
                proposal = {"steps": [{**PROPOSAL["steps"][0], **change}]}
                with self.assertRaises(ContractError):
                    validate_proposal(proposal, request)
        with self.assertRaises(ContractError):
            parse_request({**REQUEST, "rawEvent": "synthetic-private-value"})

    def test_preview_filters_all_raw_event_values(self):
        event = {"event": "stepResult", "stepId": "query", "dispatchState": "confirmed",
                 "sessionId": "private-session", "orderCount": 12, "raw": "synthetic-private-value"}
        request = make_request([event, {**event, "stepId": "unrecognized-control"}])
        self.assertEqual(request["steps"], [{"stepId": "query", "role": "query", "observed": True}])
        for private in ("private-session", "orderCount", "synthetic-private-value", "unrecognized-control"):
            self.assertNotIn(private, json.dumps(request))

    def test_correct_process_response_is_a_preview_requiring_confirmation(self):
        result = preview(REQUEST, command=fake_process(json.dumps({
            "schemaVersion": 1, "requestId": "report-demo", "event": "draftSuggested",
            "provider": "deepseek", "model": "deepseek-flash", "proposal": PROPOSAL,
        })))
        self.assertEqual(result["source"], "deepseek")
        self.assertTrue(result["requiresConfirmation"])
        self.assertEqual(result["proposal"], PROPOSAL)

    def test_client_falls_back_on_malformed_output_wrong_id_and_forged_references(self):
        base = {"schemaVersion": 1, "requestId": "report-demo", "event": "draftSuggested",
                "provider": "deepseek", "model": "deepseek-flash", "proposal": PROPOSAL}
        for output in ("{bad", json.dumps({**base, "requestId": "different"}),
                       json.dumps({**base, "proposal": {"steps": [{"stepId": "fabricated", "label": "测试"}]}})):
            with self.subTest(output=output):
                result = preview(REQUEST, command=fake_process(output))
                self.assertEqual(result["source"], "rules")
                self.assertEqual(result["reason"], "invalidProposal")
                self.assertTrue(result["requiresConfirmation"])
                self.assertTrue(result["proposal"]["steps"])

    def test_client_stops_a_timed_out_adapter_and_keeps_rule_preview(self):
        result = preview(REQUEST, command=[sys.executable, "-c", "import time; time.sleep(8)"], timeout=0.2)
        self.assertEqual((result["source"], result["reason"]), ("rules", "adapterTimeout"))

    def test_no_key_produces_no_network_call(self):
        with patch.dict(os.environ, {"DEEPSEEK_API_KEY": ""}), patch("ai.suggest_draft.urlopen") as network:
            result = respond(json.dumps(REQUEST).encode())
        self.assertEqual(result["code"], "apiKeyMissing")
        self.assertEqual(result["requestId"], "report-demo")
        network.assert_not_called()

    def test_malformed_key_is_rejected_without_a_network_call(self):
        with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "test-token\r\nInjected: synthetic"}), \
                patch("ai.suggest_draft.urlopen") as network:
            result = respond(json.dumps(REQUEST).encode())
        self.assertEqual(result["code"], "apiKeyInvalid")
        network.assert_not_called()

    def test_incomplete_json_line_is_rejected_before_accessing_the_api(self):
        result = subprocess.run(
            [sys.executable, "-m", "ai.suggest_draft"], input=json.dumps(REQUEST).encode(),
            env={**os.environ, "DEEPSEEK_API_KEY": ""}, capture_output=True, timeout=5, check=True,
        )
        self.assertEqual(json.loads(result.stdout)["code"], "invalidRequest")

    def test_deepseek_sends_only_the_approved_summary_and_auth_header(self):
        with patch("ai.suggest_draft.urlopen") as network:
            network.return_value.__enter__.return_value.read.return_value = json.dumps({
                "choices": [{"finish_reason": "stop", "message": {"content": json.dumps(PROPOSAL)}}],
            }).encode()
            self.assertEqual(query_deepseek(parse_request(REQUEST), "test-token"), PROPOSAL)
            outbound = network.call_args.args[0]
        self.assertEqual(outbound.full_url, "https://api.deepseek.com/chat/completions")
        self.assertEqual(outbound.get_header("Authorization"), "Bearer test-token")
        self.assertNotIn(b"test-token", outbound.data)
        payload = json.loads(outbound.data)
        self.assertEqual(payload["response_format"], {"type": "json_object"})
        self.assertEqual(json.loads(payload["messages"][1]["content"]), {"steps": REQUEST["steps"]})


if __name__ == "__main__":
    unittest.main()
