import tempfile
import unittest
from pathlib import Path

from tests.resume_pdf_fixture import write_resume_pdf
from tools.read_attachment import read


class AttachmentTests(unittest.TestCase):
    def test_extracts_arbitrary_fields_from_pdf_and_text(self):
        with tempfile.TemporaryDirectory() as tmp:
            pdf = Path(tmp) / "document.pdf"
            write_resume_pdf(pdf, ["Report Date: 2026-11-25", "Region: East"])
            self.assertEqual(read(pdf)["fields"], {"report date": "2026-11-25", "region": "East"})
            text = Path(tmp) / "document.txt"
            text.write_text("交付地址：示例街道\n订单号= A-103\n订单号= A-104", encoding="utf-8")
            self.assertEqual(read(text)["fields"], {"交付地址": "示例街道"})

    def test_omits_conflicting_normalized_json_keys_and_nested_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "document.json"
            path.write_text('{"Label": "x", "ＬＡＢＥＬ": "y", "quantity": 3, "ignored": {"x": "y"}}',
                            encoding="utf-8")
            self.assertEqual(read(path)["fields"], {"quantity": "3"})
