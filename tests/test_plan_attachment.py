import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from ai.contract import ContractError
from tests.resume_pdf_fixture import write_resume_pdf
from tools.plan_attachment import build_sources, materialize, respond

SLOTS = [
    {"id": "p1", "label": "候选人", "kind": "text"},
    {"id": "p2", "label": "联系渠道邮箱", "kind": "text"},
    {"id": "p3", "label": "联系电话", "kind": "text"},
    {"id": "p4", "label": "期望薪资", "kind": "text"},
]

RESUME = [
    "Avery Example",
    "Distributed Systems Engineer",
    "avery@example.invalid | +1 202 555 0148",
    "Career history includes systems reliability at Example Lab.",
    "API key: private-credential",
]


class PlanAttachmentTests(unittest.TestCase):
    def test_only_grounded_values_are_restored_and_missing_slot_is_left_blank(self):
        sources = build_sources("\n".join(RESUME))
        reply = {"bindings": [
            {"parameterId": "p1", "sourceId": "s1", "quote": "Avery Example"},
            {"parameterId": "p2", "sourceId": "s3", "quote": "[EMAIL_1]"},
            {"parameterId": "p3", "sourceId": "s3", "quote": "[PHONE_2]"},
        ]}
        plan = materialize(reply, SLOTS, sources)
        self.assertEqual({item["parameterId"]: item["value"] for item in plan["bindings"]},
                         {"p1": RESUME[0], "p2": "avery@example.invalid", "p3": "+1 202 555 0148"})
        self.assertEqual(plan["unmapped"], ["p4"])
        self.assertEqual(plan["bindings"][2]["line"], 3)

    def test_rejects_invented_sources_values_fields_and_execution_commands(self):
        sources = build_sources("\n".join(RESUME))
        good = {"parameterId": "p1", "sourceId": "s1", "quote": "Avery Example"}
        for change in (
            {"parameterId": "external-command"},
            {"sourceId": "other-document"},
            {"quote": "Hallucinated Candidate"},
            {"sourceId": "s3", "quote": "EMAIL_1"},
            {"action": "invoke"},
        ):
            with self.subTest(change=change), self.assertRaises(ContractError):
                materialize({"bindings": [{**good, **change}]}, SLOTS, sources)
        with self.assertRaises(ContractError):
            materialize({"bindings": [good, good]}, SLOTS, sources)

    def test_rejects_grounded_text_with_the_wrong_contact_type(self):
        sources = build_sources("\n".join(RESUME))
        with self.assertRaises(ContractError):
            materialize({"bindings": [
                {"parameterId": "p2", "sourceId": "s1", "quote": "Avery Example"},
            ]}, SLOTS, sources)
        with self.assertRaises(ContractError):
            materialize({"bindings": [
                {"parameterId": "p3", "sourceId": "s3", "quote": "[EMAIL_1]"},
            ]}, SLOTS, sources)

    def test_credential_values_on_the_following_line_are_omitted(self):
        sources = build_sources("Avery Example\nAPI key:\n private-continuation\nCareer Information")
        self.assertEqual([source.shown for source in sources], ["Avery Example", "Career Information"])

    def test_integer_control_uses_only_an_unambiguous_grounded_whole_number(self):
        sources = build_sources("We counted 37 units.\nA range of 20 to 25 units.\nPrice is 3.50.")
        slots = [{"id": "target", "label": "A field from the selected window", "kind": "integer"}]
        binding = {"parameterId": "target", "sourceId": "s1", "quote": "37 units"}
        self.assertEqual(materialize({"bindings": [binding]}, slots, sources)["bindings"][0]["value"], "37")
        for source, quote in (("s2", "20 to 25 units"), ("s3", "3.50")):
            with self.assertRaises(ContractError):
                materialize({"bindings": [{**binding, "sourceId": source, "quote": quote}]}, slots, sources)

    @patch("lingxi_skill.boundary.complete_json")
    def test_json_keys_are_decoded_before_filtering_and_values_are_grounded_after_unescaping(self, complete):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input.json"
            path.write_text('{\n"p\\u0061ssword":\n"json-secret",\n"refresh_token": "private-refresh",\n'
                            '"client_secret": "private-client",\n"Title": "R\\u0026D"}', encoding="utf-8")
            slots = [{"id": "title", "label": "Title", "kind": "text"}]
            request = json.dumps({"schemaVersion": 1, "requestId": "json-1",
                                  "command": "planAttachment", "slots": slots}).encode()
            with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "test-token"}):
                result = respond(request, path)
            self.assertEqual(result["bindings"][0]["value"], "R&D")
            complete.assert_not_called()

    @patch("lingxi_skill.boundary.complete_json")
    def test_resolves_pdf_contact_locally_without_exporting_document(self, complete):
        with tempfile.TemporaryDirectory() as directory:
            pdf = Path(directory) / "resume.pdf"
            write_resume_pdf(pdf, RESUME)
            request = json.dumps({"schemaVersion": 1, "requestId": "attachment-1",
                                  "command": "planAttachment", "slots": SLOTS}).encode()
            with patch.dict(os.environ, {"DEEPSEEK_API_KEY": ""}):
                self.assertEqual(respond(request, pdf)["code"], "apiKeyMissing")
            complete.assert_not_called()
            with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "test-token"}):
                result = respond(request, pdf)
            self.assertEqual(result["event"], "attachmentPlanned")
            self.assertTrue(result["requiresConfirmation"])
            self.assertEqual(result["bindings"][0]["value"], "avery@example.invalid")
            complete.assert_not_called()
