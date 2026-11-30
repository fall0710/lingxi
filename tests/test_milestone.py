import copy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))

from run_report import read_report, run_case  # noqa: E402

MODE = sys.argv[1]
WORKER = Path(sys.argv[2])
FIXTURE = Path(sys.argv[3]) if MODE == "replay" else None
EVIDENCE = Path(sys.argv[4]) if MODE == "replay" else None
WORKFLOW = json.loads(
    (Path(__file__).parent / "fixtures/report-workflow.json").read_text(encoding="utf-8")
)
FIRST = {"reportDate": "2026-11-24", "region": "华东"}
SECOND = {"reportDate": "2026-11-25", "region": "华南"}


class WorkflowContract(unittest.TestCase):
    def submit(self, *lines):
        result = subprocess.run(
            [WORKER], input="\n".join(lines) + "\n", check=True,
            capture_output=True, encoding="utf-8", timeout=10,
        )
        return [json.loads(line) for line in result.stdout.splitlines()]

    def validate(self, workflow, parameters):
        request = {
            "schemaVersion": 1,
            "requestId": "validate",
            "command": "validateWorkflow",
            "workflow": workflow,
            "parameters": parameters,
        }
        response, = self.submit(json.dumps(request))
        self.assertEqual(response["schemaVersion"], 1)
        self.assertEqual(response["requestId"], "validate")
        return response

    def test_valid_workflow_accepts_both_parameter_sets(self):
        for parameters in (FIRST, SECOND):
            with self.subTest(parameters=parameters):
                result = self.validate(WORKFLOW, parameters)
                self.assertEqual(result["event"], "workflowValidated")
                self.assertEqual(result["versionId"], "report-fixture-v1")

    def test_rejects_duplicate_json_members_before_schema_validation(self):
        request = json.dumps({
            "schemaVersion": 1, "requestId": "validate", "command": "validateWorkflow",
            "workflow": WORKFLOW, "parameters": FIRST,
        })
        duplicates = [
            request.replace('"schemaVersion": 1', '"schemaVersion": 9, "schemaVersion": 1', 1),
            request.replace('"action": "focusWindow"', '"action": "sendKeys", "actio\\u006e": "focusWindow"', 1),
        ]
        for line in duplicates:
            with self.subTest(line=line[:90]):
                result, = self.submit(line)
                self.assertEqual(result["event"], "rejected")
                self.assertEqual(result["code"], "duplicateJsonMember")

    def test_session_identifier_cannot_be_replayed_in_the_same_worker(self):
        command = {
            "schemaVersion": 1, "requestId": "first", "command": "startRun", "sessionId": "same",
            "processId": os.getpid(), "artifactDirectory": str(Path.cwd().resolve()),
            "workflow": WORKFLOW, "parameters": FIRST,
        }
        result = self.submit(json.dumps(command), json.dumps({**command, "requestId": "second"}))
        self.assertEqual([event["event"] for event in result], ["stepResult", "runFinished", "rejected"])
        self.assertEqual(result[-1]["code"], "sessionAlreadyUsed")

    def test_invalid_utf8_is_rejected_instead_of_replaced(self):
        request = json.dumps({
            "schemaVersion": 1, "requestId": "validate", "command": "validateWorkflow",
            "workflow": WORKFLOW, "parameters": FIRST,
        }).encode("utf-8").replace(b'"1001"', b'"\xff"', 1)
        result = subprocess.run([WORKER], input=request + b"\n", check=True, capture_output=True, timeout=10)
        self.assertEqual(json.loads(result.stdout)["code"], "invalidUtf8")

    def test_rejects_invalid_parameter_values_and_keys(self):
        invalid = [
            {"reportDate": "2026-02-29"},
            {"reportDate": "2026-02-29", "region": "华东"},
            {"reportDate": "2026-11-24", "region": "北区"},
            {**FIRST, "extra": "value"},
            {**FIRST, "reportDate": 20261124},
        ]
        for parameters in invalid:
            with self.subTest(parameters=parameters):
                self.assertEqual(self.validate(WORKFLOW, parameters)["event"], "rejected")

    def test_rejects_unsafe_actions_and_invalid_references(self):
        for index, field, value in [
            (1, "action", "sendKeys"),
            (1, "value", {"parameter": "region"}),
            (1, "timeoutMs", 0),
            (1, "id", "focus-report"),
            (1, "target", {"automationId": "1001", "controlType": "Edit", "window": "outside"}),
            (1, "expect", {"type": "artifactMatches"}),
            (3, "id", "verify-csv"),
        ]:
            with self.subTest(field=field, value=value):
                other = copy.deepcopy(WORKFLOW)
                other["steps"][index][field] = value
                self.assertEqual(self.validate(other, FIRST)["event"], "rejected")

    def test_query_and_export_locators_cannot_be_swapped(self):
        other = copy.deepcopy(WORKFLOW)
        query, export = other["steps"][3], other["steps"][5]
        query["target"], export["target"] = export["target"], query["target"]
        self.assertEqual(self.validate(other, FIRST)["event"], "rejected")

    def test_artifact_verification_checks_header_and_every_value(self):
        with tempfile.TemporaryDirectory() as directory:
            request = json.dumps({
                "schemaVersion": 1, "requestId": "verify", "command": "verifyArtifact", "sessionId": "check",
                "artifactDirectory": directory, "workflow": WORKFLOW, "parameters": FIRST, "orderCount": 12,
            })
            report = Path(directory) / "report.csv"
            header = "report_date,region,order_count\n"
            for data, expected in [
                ("", "invalidCsvHeader"),
                (header + "2026-11-25,华东,12\n", "invalidCsvRow"),
                (header + "2026-11-24,华南,12\n", "invalidCsvRow"),
                (header + "2026-11-24,华东,7\n", "invalidCsvRow"),
                (header + "2026-11-24,华东,12\n", "ok"),
            ]:
                with self.subTest(data=data):
                    report.write_text(data, encoding="utf-8")
                    response, = self.submit(request)
                    self.assertEqual(response["code"], expected)


class FixtureReplay(unittest.TestCase):
    def run_fixture(self, parameters=FIRST, **options):
        return run_case(WORKER, FIXTURE, WORKFLOW, parameters, EVIDENCE, **options)

    def test_both_parameter_sets_generate_the_expected_utf8_csv(self):
        for parameters, count in ((FIRST, "12"), (SECOND, "7")):
            with self.subTest(parameters=parameters):
                result = self.run_fixture(parameters)
                self.assertEqual(result.status, "succeeded", result.events)
                self.assertEqual(read_report(result.directory), [
                    ["report_date", "region", "order_count"],
                    [parameters["reportDate"], parameters["region"], count],
                ])
                self.assertEqual(result.last_confirmed, "verify-csv")

    def test_duplicate_confirmation_is_rejected(self):
        result = self.run_fixture(duplicate="query")
        self.assertEqual(result.status, "succeeded", result.events)
        self.assertTrue(any(event.get("code") == "unexpectedConfirmation" for event in result.events))
        self.assertEqual(result.step_states["query"], "confirmed")
        query = next(event for event in result.events
                     if event.get("event") == "stepResult" and event.get("stepId") == "query")
        self.assertEqual(query["resultRevision"], 1)

    def test_ambiguous_control_is_never_invoked(self):
        result = self.run_fixture(scenario="ambiguous-query")
        self.assertEqual(result.status, "failed", result.events)
        self.assertEqual(result.step_states["query"], "notSent")
        self.assertEqual(result.events[-2]["code"], "ambiguousControl")
        self.assertFalse((result.directory / "report.csv").exists())

    def test_stale_result_with_matching_filters_stops_before_export(self):
        result = self.run_fixture(scenario="stale-query")
        self.assertEqual(result.status, "needsReview", result.events)
        self.assertEqual(result.step_states["query"], "outcomeUnknown")
        self.assertEqual(result.last_confirmed, "select-region")
        self.assertFalse((result.directory / "report.csv").exists())

    def test_export_notification_timeout_recovers_read_only(self):
        result = self.run_fixture(scenario="silent-export")
        self.assertEqual(result.status, "succeeded", result.events)
        self.assertTrue(any(event.get("code") == "artifactRecovered" for event in result.events))
        self.assertEqual(read_report(result.directory)[1], ["2026-11-24", "华东", "12"])

    def test_wrong_window_and_preexisting_artifact_are_rejected(self):
        for options, code in [
            ({"wrong_window": True}, "wrongWindow"),
            ({"prior_artifact": True}, "artifactAlreadyExists"),
            ({"wrong_artifact_directory": True}, "artifactDirectoryMismatch"),
        ]:
            with self.subTest(options=options):
                result = self.run_fixture(**options)
                self.assertEqual(result.status, "failed", result.events)
                self.assertEqual(result.step_states["focus-report"], "notSent")
                self.assertEqual(result.events[-2]["code"], code)

    def test_bad_csv_and_export_without_file_are_unknown(self):
        for scenario in ("bad-export", "no-export"):
            with self.subTest(scenario=scenario):
                result = self.run_fixture(scenario=scenario)
                self.assertEqual(result.status, "needsReview", result.events)
                self.assertEqual(result.step_states["export-csv"], "outcomeUnknown")
                self.assertEqual(result.last_confirmed, "wait-for-result")

    def test_cancel_before_confirmation_preserves_last_success(self):
        result = self.run_fixture(cancel="query")
        self.assertEqual(result.status, "cancelled", result.events)
        self.assertEqual(result.step_states["query"], "notSent")
        self.assertEqual(result.last_confirmed, "select-region")

    def test_worker_exit_after_confirmation_leaves_action_unknown(self):
        result = self.run_fixture(scenario="stale-query", kill_after="query")
        self.assertEqual(result.status, "interrupted", result.events)
        self.assertEqual(result.step_states["query"], "outcomeUnknown")
        self.assertEqual(result.last_confirmed, "select-region")

    def test_worker_exit_during_export_can_confirm_an_existing_csv_read_only(self):
        result = self.run_fixture(scenario="silent-export", kill_after="export-csv",
                                  wait_for_artifact_before_kill=True)
        self.assertEqual(result.status, "interrupted", result.events)
        self.assertEqual(result.step_states["export-csv"], "confirmed")
        self.assertEqual(result.last_confirmed, "export-csv")
        self.assertTrue(any(event.get("code") == "artifactRecoveredAfterExit" for event in result.events))
        self.assertEqual(read_report(result.directory)[1], ["2026-11-24", "华东", "12"])

    def test_worker_exit_during_export_leaves_missing_csv_for_review(self):
        result = self.run_fixture(scenario="no-export", kill_after="export-csv")
        self.assertEqual(result.status, "interrupted", result.events)
        self.assertEqual(result.step_states["export-csv"], "outcomeUnknown")
        self.assertEqual(result.last_confirmed, "wait-for-result")
        self.assertTrue(any(event.get("code") == "artifactMissing" for event in result.events))


if __name__ == "__main__":
    suite = WorkflowContract if MODE == "contract" else FixtureReplay
    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(suite))
    sys.exit(not result.wasSuccessful())
