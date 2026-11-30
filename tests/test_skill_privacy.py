import io
import http.server
import json
import os
import tempfile
import threading
import unittest
from pathlib import Path
from unittest.mock import patch

from lingxi_skill.boundary import external_match
from lingxi_skill.inputs import resolve
from tests.resume_pdf_fixture import write_resume_pdf
from tools.plan_attachment import respond as plan_attachment
from tools.plan_desktop import respond as plan_desktop


class PrivacyTest(unittest.TestCase):
    def capture(self, reply):
        def intercept(request, timeout):
            self.assertEqual(request.full_url, "https://api.deepseek.com/chat/completions")
            self.assertEqual(request.get_method(), "POST")
            self.assertGreater(timeout, 0)
            self.wire = request.data.decode("utf-8")
            envelope = json.loads(self.wire)
            payload = json.loads(envelope["messages"][1]["content"])
            return io.BytesIO(json.dumps({"choices": [{"finish_reason": "stop", "message": {
                "content": json.dumps(reply(payload)),
            }}]}).encode())
        return patch("ai.suggest_draft.urlopen", side_effect=intercept)

    def test_outgoing_skill_request_has_only_public_labels_and_temporary_references(self):
        fields = [{"id": "privateDepartment", "label": "Confidential Field Facility 5839",
                   "publicLabel": "入职日期", "type": "date", "source": "Real source rule"},
                  {"id": "budget", "label": "Budget", "publicLabel": "Internal division code", "type": "decimal"}]
        sources = [{"label": "报到日期", "value": "2030-06-12", "type": "date"},
                   {"label": "Internal division code", "value": "59903.71", "type": "decimal"}]
        def reply(payload):
            self.assertEqual(len(payload["fields"]), 1)
            self.assertEqual(len(payload["sources"]), 1)
            self.assertEqual(payload["fields"][0]["label"], "入职日期")
            self.assertEqual(payload["sources"][0]["label"], "报到日期")
            return {"bindings": [{"fieldRef": payload["fields"][0]["ref"], "sourceRef": payload["sources"][0]["ref"]}]}
        with self.capture(reply), patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
            self.assertEqual(external_match(fields, sources), {"privateDepartment": "2030-06-12"})
        for marker in ("2030-06-12", "59903.71", "Internal division", "Facility 5839", "privateDepartment", "Real source rule"):
            self.assertNotIn(marker, self.wire)

    def test_legacy_attachment_http_omits_raw_pdf_and_values(self):
        def reply(payload):
            self.assertEqual(payload["fields"][0]["label"], "total amount")
            self.assertEqual(payload["sources"][0]["label"], "amount")
            return {"bindings": [{"fieldRef": payload["fields"][0]["ref"], "sourceRef": payload["sources"][0]["ref"]}]}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "Contract-sensitive-name.pdf"
            write_resume_pdf(path, ["Person Private F1", "Amount: 89911.71", "Supplier code QZ-private", "password: never-send"])
            request = {"schemaVersion": 1, "requestId": "private-local-id", "command": "planAttachment",
                       "slots": [{"id": "privateField", "label": "total amount", "kind": "text"}]}
            with self.capture(reply), patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
                result = plan_attachment(json.dumps(request).encode(), path)
            self.assertEqual(result["bindings"][0]["value"], "89911.71")
            for marker in ("89911.71", "Person Private F1", "Supplier code QZ-private", "never-send", "privateField", path.name):
                self.assertNotIn(marker, self.wire)

    def test_legacy_desktop_http_projects_ids_and_roles_without_task_or_page(self):
        request = {"schemaVersion": 1, "requestId": "private-local-id", "command": "planDesktop",
                   "task": "Read NorthBranch payroll 50004.50 employee PRIVATE-83", "progress": "History 594423",
                   "controls": [{"id": "privateSelectorRef", "role": "text", "label": "NorthBranch payroll"},
                                {"id": "staticValue", "role": "text", "label": "status"},
                                {"id": "choices", "role": "list", "label": "address",
                                 "options": [{"id": "option", "label": "address"}]}]}
        def reply(payload):
            self.assertEqual(payload["controls"][0]["label"], "")
            self.assertTrue(payload["controls"][0]["referenced"])
            self.assertEqual(payload["controls"][1]["label"], "")
            self.assertEqual(payload["controls"][2]["options"][0]["label"], "")
            return {"steps": [{"action": "read", "controlId": payload["controls"][0]["id"]}], "after": "finish"}
        with self.capture(reply), patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
            result = plan_desktop(json.dumps(request).encode())
        self.assertEqual(result["plan"]["steps"][0]["controlId"], "privateSelectorRef")
        for marker in ("50004.50", "PRIVATE-83", "594423", "NorthBranch", "privateSelectorRef", "private-local-id"):
            self.assertNotIn(marker, self.wire)

    def test_bad_external_references_never_rehydrate(self):
        fields = [{"id": "d", "label": "日期", "publicLabel": "入职日期", "type": "date"}]
        sources = [{"label": "报到日期", "value": "2030-06-12", "type": "date"}]
        with self.capture(lambda payload: {"bindings": [{"fieldRef": payload["fields"][0]["ref"], "sourceRef": "fake"}]}), \
                patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
            self.assertEqual(external_match(fields, sources), {})

    def test_xlsx_pdf_and_instruction_are_parsed_locally(self):
        from openpyxl import Workbook

        with tempfile.TemporaryDirectory() as folder:
            xlsx = Path(folder) / "supply.xlsx"
            pdf = Path(folder) / "arrival.pdf"
            book = Workbook()
            book.active.append(["Pallet", "Quantity"])
            book.active.append(["X-572", 12])
            book.save(xlsx)
            book.close()
            write_resume_pdf(pdf, ["Dock: North Wing", "Private note only stored here."])
            document = {"fields": [{"id": "one", "label": "Pallet"}, {"id": "two", "label": "Quantity", "type": "integer"},
                                   {"id": "three", "label": "Dock"}, {"id": "four", "label": "地区"}]}
            with patch("ai.suggest_draft.urlopen") as transport:
                values, missing, notices = resolve(document, "执行交接 地区：仓库边区", [str(xlsx), str(pdf)])
                transport.assert_not_called()
            self.assertEqual(values, {"one": "X-572", "two": "12", "three": "North Wing", "four": "仓库边区"})
            self.assertEqual((missing, notices), ({}, []))

    def test_uncategorized_pdf_is_sent_only_to_an_explicit_loopback_provider(self):
        requests = []

        class LocalModel(http.server.BaseHTTPRequestHandler):
            def do_POST(self):
                requests.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
                content = json.dumps({"bindings": [{"id": "bay", "source": 1, "quote": "Harbor Bay"}]})
                response = json.dumps({"choices": [{"message": {"content": content}}]}).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)

            def log_message(self, *args):
                pass

        with tempfile.TemporaryDirectory() as folder, http.server.ThreadingHTTPServer(("127.0.0.1", 0), LocalModel) as server:
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            try:
                pdf = Path(folder) / "loopback.pdf"
                write_resume_pdf(pdf, ["The payload was dropped at Harbor Bay."])
                document = {"fields": [{"id": "bay", "label": "到达设施"}]}
                with patch("ai.suggest_draft.urlopen") as external, patch.dict(os.environ,
                        {"LINGXI_LOCAL_MODEL_PORT": str(server.server_port), "DEEPSEEK_API_KEY": "synthetic-token"}):
                    self.assertEqual(resolve(document, "运行交接", [str(pdf)])[0], {"bay": "Harbor Bay"})
                    external.assert_not_called()
                self.assertEqual(len(requests), 1)
                self.assertEqual(requests[0][0], "/v1/chat/completions")
                self.assertIn("Harbor Bay", requests[0][1]["messages"][1]["content"])
            finally:
                server.shutdown()

    def test_numeric_amount_with_grouping_is_never_truncated(self):
        document = {"fields": [{"id": "value", "label": "金额", "type": "decimal"}, {"id": "box", "label": "库位"}]}
        result, missing, _ = resolve(document, "按流程登记 金额为 12,345.67，库位 C1", [])
        self.assertEqual((result, missing), ({"value": "12345.67", "box": "C1"}, {}))

    def test_known_label_inside_an_explicit_value_does_not_create_a_second_binding(self):
        fields = {"fields": [{"id": "job", "label": "Job title"}, {"id": "city", "label": "City"}]}
        values, missing, _ = resolve(fields, "Job title: Shipping city warehouse", [])
        self.assertEqual(values, {"job": "Shipping city warehouse"})
        self.assertIn("city", missing)
        values, missing, _ = resolve(fields, "Job title: Shipping city warehouse; City: Shenzhen", [])
        self.assertEqual((values, missing), ({"job": "Shipping city warehouse", "city": "Shenzhen"}, {}))

    def test_vertical_excel_rows_are_bound_as_label_value_pairs(self):
        from openpyxl import Workbook

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "vertical.xlsx"
            book = Workbook()
            book.active.append(["Ledger", "North Site"])
            book.active.append(["Amount", 1270])
            book.save(path)
            book.close()
            document = {"fields": [{"id": "ledger", "label": "Ledger"}, {"id": "amount", "label": "Amount", "type": "decimal"}]}
            self.assertEqual(resolve(document, "", [str(path)])[0], {"ledger": "North Site", "amount": "1270"})

    def test_new_sheet_names_disambiguate_identical_observed_control_names(self):
        from openpyxl import Workbook

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "runes.xlsx"
            book = Workbook()
            west = book.active
            west.title = "西面描轨槽"
            east = book.create_sheet("东面描轨槽")
            for sheet, value in ((west, "QZ-24"), (east, "QZ-25")):
                sheet.append(["校纹", "滤面", "昼面"])
                sheet.append([value, "R-42", "青"])
            book.save(path)
            book.close()
            document = {"fields": [{"id": "west", "label": "校纹", "context": west.title},
                                   {"id": "east", "label": "校纹", "context": east.title}]}
            values, issues, _ = resolve(document, "", [str(path)])
            self.assertEqual(values, {"west": "QZ-24", "east": "QZ-25"})
            self.assertEqual(issues, {})

    def test_original_table_shape_and_control_context_are_available_only_to_local_matching(self):
        from openpyxl import Workbook

        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "runes.xlsx"
            book = Workbook()
            book.active.title = "私有账本"
            book.active.append(["推进标记", "旋向"])
            book.active.append(["MOTIF-82", "右旋"])
            book.save(path)
            book.close()
            document = {"fields": [{"id": "a", "label": "动作烙印", "context": "私有输送门", "type": "text"}]}

            def infer(fields, evidence):
                self.assertEqual(fields[0]["context"], "私有输送门")
                self.assertIn("私有账本\n推进标记\t旋向\nMOTIF-82\t右旋", "\n".join(evidence))
                return {"a": "MOTIF-82"}

            with patch.dict(os.environ, {"LINGXI_LOCAL_MODEL_PORT": "44001", "DEEPSEEK_API_KEY": "synthetic-token"}), \
                    patch("lingxi_skill.inputs.local_infer", side_effect=infer), patch("ai.suggest_draft.urlopen") as external:
                self.assertEqual(resolve(document, "", [str(path)])[0], {"a": "MOTIF-82"})
                external.assert_not_called()

    def test_ambiguous_sources_are_not_chosen_by_external_model(self):
        fields = [{"id": "d", "label": "日期", "publicLabel": "入职日期", "type": "date"}]
        sources = [{"label": "报到日期", "value": value, "type": "date"} for value in ("2030-06-12", "2030-07-03")]
        with patch("ai.suggest_draft.urlopen") as transport, patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
            self.assertEqual(external_match(fields, sources), {})
            transport.assert_not_called()

    def test_external_match_cannot_auto_fill_an_unrelated_date(self):
        document = {"fields": [{"id": "start", "label": "New staff start", "publicLabel": "joining date", "type": "date"}]}
        def reply(payload):
            return {"bindings": [{"fieldRef": payload["fields"][0]["ref"], "sourceRef": payload["sources"][0]["ref"]}]}
        with self.capture(reply), patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}):
            values, missing, _ = resolve(document, "End date: 2030-06-12", [])
        self.assertEqual(values, {})
        self.assertIn("start", missing)

    def test_late_conflicting_source_is_found_before_limiting_external_payload(self):
        document = {"fields": [{"id": "start", "label": "New staff start", "publicLabel": "joining date", "type": "date"}]}
        sources = ["Joining date: 2030-06-12", *[f"Local field {i}: value {i}" for i in range(119)],
                   "Joining date: 2030-07-03"]
        with patch.dict(os.environ, {"DEEPSEEK_API_KEY": "synthetic-token"}), patch("ai.suggest_draft.urlopen") as transport:
            values, missing, _ = resolve(document, "\n".join(sources), [])
            transport.assert_not_called()
        self.assertEqual(values, {})
        self.assertIn("start", missing)

    @unittest.skipUnless(os.environ.get("TESSDATA_PREFIX"), "requires local eng and chi_sim OCR language data")
    def test_raster_only_pdf_is_recognized_locally(self):
        import pymupdf

        with tempfile.TemporaryDirectory() as folder, pymupdf.open() as source, pymupdf.open() as scanned:
            path = Path(folder) / "scanned.pdf"
            page = source.new_page(width=320, height=100)
            page.insert_text((32, 56), "Dock: North Wing", fontsize=25)
            image = page.get_pixmap(matrix=pymupdf.Matrix(3, 3))
            raster = scanned.new_page(width=320, height=100)
            raster.insert_image(raster.rect, pixmap=image)
            scanned.save(path)
            self.assertEqual(raster.get_text(), "")
            with patch("ai.suggest_draft.urlopen") as transport:
                fields = {"fields": [{"id": "dock", "label": "Dock"}]}
                self.assertEqual(resolve(fields, "", [str(path)]), ({"dock": "North Wing"}, {}, []))
                transport.assert_not_called()
