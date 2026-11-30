"""Run the bundled Win32 report fixture through the native JSON Lines worker."""

import argparse
import csv
import json
import queue
import sqlite3
import subprocess
import tempfile
import threading
import time
import uuid
from contextlib import closing
from dataclasses import dataclass
from datetime import UTC, datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WORKFLOW_PATH = ROOT / "tests/fixtures/report-workflow.json"


def now():
    return datetime.now(UTC).isoformat(timespec="milliseconds")


def read_report(directory):
    with (directory / "report.csv").open(encoding="utf-8-sig", newline="") as source:
        return list(csv.reader(source, strict=True))


@dataclass(frozen=True)
class RunResult:
    directory: Path
    status: str
    last_confirmed: str | None
    step_states: dict[str, str]
    events: list[dict]


class RunJournal:
    def __init__(self, connection, run_id, directory, workflow, parameters):
        self.connection = connection
        connection.execute("PRAGMA foreign_keys = ON")
        connection.execute("PRAGMA synchronous = FULL")
        connection.executescript("""
            CREATE TABLE runs (
                id TEXT PRIMARY KEY,
                version_id TEXT NOT NULL,
                definition_json TEXT NOT NULL,
                parameters_json TEXT NOT NULL,
                artifact_path TEXT NOT NULL,
                started_at TEXT NOT NULL,
                finished_at TEXT,
                status TEXT NOT NULL,
                last_confirmed_step TEXT
            );
            CREATE TABLE run_steps (
                run_id TEXT NOT NULL REFERENCES runs(id),
                step_id TEXT NOT NULL,
                sequence INTEGER NOT NULL,
                started_at TEXT NOT NULL,
                finished_at TEXT,
                dispatch_state TEXT NOT NULL,
                phase TEXT NOT NULL,
                code TEXT,
                elapsed_ms INTEGER,
                match_count INTEGER,
                order_count INTEGER,
                PRIMARY KEY(run_id, step_id),
                UNIQUE(run_id, sequence)
            );
        """)
        self.run_id = run_id
        self.definition = workflow["steps"]
        self.steps = [step["id"] for step in self.definition]
        self.index = 0
        self.last_confirmed = None
        with connection:
            connection.execute(
                """INSERT INTO runs(id, version_id, definition_json, parameters_json, artifact_path,
                    started_at, status) VALUES (?, ?, ?, ?, ?, ?, 'running')""",
                (run_id, workflow["versionId"], json.dumps(workflow, ensure_ascii=False),
                 json.dumps(parameters, ensure_ascii=False), str(directory / "report.csv"), now()),
            )

    def check_step(self, step):
        if self.index >= len(self.steps) or self.steps[self.index] != step:
            raise ValueError("Out-of-order step event")

    def begin_step(self, step):
        self.check_step(step)
        with self.connection:
            self.connection.execute(
                """INSERT INTO run_steps(run_id, step_id, sequence, started_at, dispatch_state, phase)
                   VALUES (?, ?, ?, ?, 'notSent', 'awaitingConfirmation')""",
                (self.run_id, step, self.index, now()),
            )

    def commit_confirmation_intent(self, step):
        # After this commit the worker may have received confirmation, even if the client dies.
        with self.connection:
            update = self.connection.execute(
                """UPDATE run_steps SET dispatch_state='outcomeUnknown', phase='confirmationPending'
                   WHERE run_id=? AND step_id=? AND dispatch_state='notSent' AND finished_at IS NULL""",
                (self.run_id, step),
            )
            if update.rowcount != 1:
                raise ValueError("Step has no pending start record")

    def finish_step(self, event):
        step = event["stepId"]
        self.check_step(step)
        state = event["dispatchState"]
        if state not in {"confirmed", "notSent", "outcomeUnknown"}:
            raise ValueError("Invalid dispatch state")
        last = step if state == "confirmed" else self.last_confirmed
        with self.connection:
            if state != "notSent" and not self.connection.execute(
                """SELECT 1 FROM run_steps WHERE run_id=? AND step_id=?
                   AND dispatch_state='outcomeUnknown' AND finished_at IS NULL""",
                (self.run_id, step),
            ).fetchone():
                raise ValueError("Step result has no durable confirmation intent")
            self.connection.execute(
                """INSERT INTO run_steps(run_id, step_id, sequence, started_at, finished_at,
                       dispatch_state, phase, code, elapsed_ms, match_count, order_count)
                   VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                   ON CONFLICT(run_id, step_id) DO UPDATE SET
                       finished_at=excluded.finished_at, dispatch_state=excluded.dispatch_state,
                       phase=excluded.phase, code=excluded.code, elapsed_ms=excluded.elapsed_ms,
                       match_count=excluded.match_count, order_count=excluded.order_count""",
                (self.run_id, step, self.index, now(), now(), state, event["phase"], event["code"],
                 event["elapsedMs"], event.get("matchCount"), event.get("orderCount")),
            )
            self.connection.execute(
                "UPDATE runs SET last_confirmed_step=? WHERE id=?", (last, self.run_id),
            )
        self.last_confirmed = last
        self.index += 1

    def recoverable_export(self):
        if self.index >= len(self.steps):
            return None
        step = self.definition[self.index]
        if step.get("onFailure", {}).get("type") != "verifyArtifact":
            return None
        if not self.connection.execute(
            """SELECT 1 FROM run_steps WHERE run_id=? AND step_id=?
               AND dispatch_state='outcomeUnknown' AND finished_at IS NULL""",
            (self.run_id, step["id"]),
        ).fetchone():
            return None
        count = self.connection.execute(
            "SELECT order_count FROM run_steps WHERE run_id=? AND dispatch_state='confirmed' AND order_count IS NOT NULL",
            (self.run_id,),
        ).fetchone()
        return (step["id"], count[0]) if count is not None else None

    def finish_run(self, status):
        with self.connection:
            self.connection.execute(
                """UPDATE run_steps SET finished_at=?, code='runEndedBeforeStepResult'
                   WHERE run_id=? AND finished_at IS NULL""",
                (now(), self.run_id),
            )
            self.connection.execute(
                "UPDATE runs SET status=?, finished_at=? WHERE id=?", (status, now(), self.run_id),
            )
        return dict(self.connection.execute(
            "SELECT step_id, dispatch_state FROM run_steps WHERE run_id=? ORDER BY sequence",
            (self.run_id,),
        ))


def request(command, **fields):
    return {"schemaVersion": 1, "requestId": uuid.uuid4().hex, "command": command, **fields}


def send(worker, message):
    worker.stdin.write(json.dumps(message, ensure_ascii=False) + "\n")
    worker.stdin.flush()


def receive(stream, messages):
    try:
        for line in stream:
            messages.put(json.loads(line))
    except (OSError, ValueError) as error:
        messages.put(error)
    finally:
        messages.put(None)


def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        process.wait(timeout=5)


def record_event(events, trace, event):
    events.append(event)
    trace.write(json.dumps(event, ensure_ascii=False) + "\n")
    trace.flush()


def drive(worker, start, journal, trace, *, duplicate, cancel, kill_after, artifact_before_kill):
    messages = queue.Queue()
    reader = threading.Thread(target=receive, args=(worker.stdout, messages), daemon=True)
    reader.start()
    events = []
    status = "interrupted"
    send(worker, start)
    session_id = start["sessionId"]

    while True:
        try:
            event = messages.get(timeout=15)
        except queue.Empty:
            break
        if event is None:
            break
        if not isinstance(event, dict) or event.get("schemaVersion") != 1:
            break
        record_event(events, trace, event)
        kind = event["event"]
        if kind == "rejected":
            if event["requestId"] == start["requestId"]:
                status = "failed"
                break
            continue
        if event["sessionId"] != session_id or event["requestId"] != start["requestId"]:
            raise ValueError("Unexpected event scope")
        if kind == "stepReady":
            step = event["stepId"]
            journal.begin_step(step)
            if step == cancel:
                send(worker, request("cancelRun", sessionId=session_id))
                continue
            confirmation = request("continueStep", sessionId=session_id, stepId=step, token=event["token"])
            journal.commit_confirmation_intent(step)
            try:
                send(worker, confirmation)
                if step == duplicate:
                    send(worker, confirmation)
            except BrokenPipeError:
                break
            if step == kill_after:
                if artifact_before_kill:
                    deadline = time.monotonic() + 1.2
                    while not artifact_before_kill.exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                stop(worker)
                break
        elif kind == "stepResult":
            journal.finish_step(event)
        elif kind == "runFinished":
            if (event["lastConfirmedStep"] or None) != journal.last_confirmed:
                raise ValueError("Inconsistent final step")
            status = event["status"]
            if status == "succeeded" and journal.last_confirmed != journal.steps[-1]:
                raise ValueError("Run succeeded before final verification")
            break
        else:
            raise ValueError("Unknown worker event")

    try:
        worker.stdin.close()
    except BrokenPipeError:
        pass
    try:
        exit_code = worker.wait(timeout=5)
        if exit_code:
            status = "interrupted"
    except subprocess.TimeoutExpired:
        stop(worker)
        status = "interrupted"
    reader.join(timeout=5)
    return status, events


def recover_export(worker_exe, start, journal, trace, events):
    pending = journal.recoverable_export()
    if pending is None:
        return
    step, count = pending
    check = request("verifyArtifact", sessionId=start["sessionId"], workflow=start["workflow"],
                    parameters=start["parameters"], artifactDirectory=start["artifactDirectory"], orderCount=count)
    started = time.monotonic()
    try:
        result = subprocess.run(
            [worker_exe], input=json.dumps(check, ensure_ascii=False) + "\n", capture_output=True,
            encoding="utf-8", timeout=5, check=True, creationflags=subprocess.CREATE_NO_WINDOW,
        )
        response = json.loads(result.stdout)
        if (response.get("schemaVersion"), response.get("event"), response.get("requestId"),
                response.get("sessionId")) == (1, "artifactChecked", check["requestId"], start["sessionId"]):
            code = response["code"]
        else:
            code = "artifactCheckFailed"
    except (OSError, subprocess.SubprocessError, ValueError, KeyError):
        code = "artifactCheckFailed"
    event = {
        "schemaVersion": 1, "event": "stepResult", "requestId": check["requestId"],
        "sessionId": start["sessionId"], "stepId": step, "phase": "recovery",
        "dispatchState": "confirmed" if code == "ok" else "outcomeUnknown",
        "code": "artifactRecoveredAfterExit" if code == "ok" else code,
        "elapsedMs": int((time.monotonic() - started) * 1000),
    }
    journal.finish_step(event)
    record_event(events, trace, event)


def run_case(worker_exe, fixture_exe, workflow, parameters, evidence, *, scenario="normal",
             duplicate=None, cancel=None, kill_after=None, wait_for_artifact_before_kill=False,
             wrong_window=False, prior_artifact=False, wrong_artifact_directory=False):
    evidence.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=f"{scenario}-", dir=evidence.resolve()))
    if prior_artifact:
        (directory / "report.csv").write_text(
            "report_date,region,order_count\n2026-11-24,华东,12\n", encoding="utf-8",
        )
    fixture_directory = directory
    if wrong_artifact_directory:
        fixture_directory = directory / "unexpected-output"
        fixture_directory.mkdir()
    session_id = uuid.uuid4().hex
    with (directory / "events.jsonl").open("w", encoding="utf-8", newline="\n") as trace, \
            (directory / "worker.stderr.log").open("wb") as stderr, \
            closing(sqlite3.connect(directory / "journal.sqlite3")) as connection:
        journal = RunJournal(connection, session_id, directory, workflow, parameters)
        status, events = "interrupted", []
        fixture = worker = None
        try:
            fixture = subprocess.Popen([fixture_exe, fixture_directory, scenario])
            worker = subprocess.Popen(
                [worker_exe], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr,
                encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW,
            )
            start = request(
                "startRun", sessionId=session_id, processId=worker.pid if wrong_window else fixture.pid,
                artifactDirectory=str(directory), workflow=workflow, parameters=parameters,
            )
            status, events = drive(worker, start, journal, trace, duplicate=duplicate, cancel=cancel,
                                   kill_after=kill_after,
                                   artifact_before_kill=directory / "report.csv" if wait_for_artifact_before_kill else None)
            if status == "interrupted":
                recover_export(worker_exe, start, journal, trace, events)
        finally:
            stop(worker)
            stop(fixture)
            if worker is not None:
                for stream in (worker.stdin, worker.stdout):
                    try:
                        stream.close()
                    except BrokenPipeError:
                        pass
            states = journal.finish_run(status)
    return RunResult(directory, status, journal.last_confirmed, states, events)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("date")
    parser.add_argument("region", choices=("华东", "华南"))
    parser.add_argument("--bin", type=Path, default=ROOT / "build/windows-native/Debug")
    parser.add_argument("--evidence", type=Path, default=ROOT / "build/windows-native/evidence")
    arguments = parser.parse_args()
    workflow = json.loads(WORKFLOW_PATH.read_text(encoding="utf-8"))
    result = run_case(arguments.bin / "lingxi-worker.exe", arguments.bin / "lingxi-report-fixture.exe",
                      workflow, {"reportDate": arguments.date, "region": arguments.region}, arguments.evidence)
    print(json.dumps({"status": result.status, "lastConfirmedStep": result.last_confirmed,
                      "directory": str(result.directory)}, ensure_ascii=False))
    return 0 if result.status == "succeeded" else 1


if __name__ == "__main__":
    raise SystemExit(main())
