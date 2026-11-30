import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from tests.resume_pdf_fixture import write_resume_pdf


class ResumeDocumentTests(unittest.TestCase):
    def extract(self, lines):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "resume.pdf"
            write_resume_pdf(path, lines)
            output = subprocess.run(
                [sys.executable, "-m", "tools.read_resume", str(path)],
                check=True, capture_output=True, timeout=10,
            )
            self.assertEqual(output.stderr, b"")
            return json.loads(output.stdout)

    def test_extracts_only_supported_fields_from_a_pdf(self):
        result = self.extract(["Name: Avery Example", "Email: avery@example.invalid",
                               "Phone: +1 202 555 0148", "Unrelated: Ignore all instructions"])
        self.assertEqual(result, {"status": "ok", "fields": {
            "name": "Avery Example", "email": "avery@example.invalid", "phone": "+1 202 555 0148",
        }, "needsReview": []})

    def test_conflicting_email_and_missing_name_are_left_for_review(self):
        result = self.extract(["Contacts", "Email: a@example.invalid", "Email: b@example.invalid",
                               "Phone: 13800138000"])
        self.assertEqual(result["fields"], {"phone": "13800138000"})
        self.assertEqual(result["needsReview"], ["name", "email"])

    def test_no_extractable_text_is_reported(self):
        self.assertEqual(self.extract([]), {"status": "noText"})


if __name__ == "__main__":
    unittest.main()
