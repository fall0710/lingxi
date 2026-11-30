"""Preview a draft from the bundled report fixture's local run history."""

import argparse
import json
import subprocess
import sys
import uuid
from pathlib import Path

from ai.contract import (
    ERROR_CODES, MODEL, REPORT_STEPS, SCHEMA_VERSION, ContractError, decode_json, fields,
    has_envelope, parse_request, rule_proposal, validate_proposal,
)

ROOT = Path(__file__).resolve().parents[1]


def make_request(events):
    known = {}
    for event in events:
        step_id = event.get("stepId")
        if event.get("event") == "stepResult" and isinstance(step_id, str) and step_id in REPORT_STEPS:
            known[step_id] = event.get("dispatchState") == "confirmed"
    return parse_request({
        "schemaVersion": SCHEMA_VERSION, "requestId": uuid.uuid4().hex, "command": "suggestDraft",
        "steps": [{"stepId": step_id, "role": role.name, "observed": known[step_id]}
                  for step_id, role in REPORT_STEPS.items() if step_id in known],
    })


def preview(request, *, command=None, timeout=25):
    request = parse_request(request)
    result = {"schemaVersion": SCHEMA_VERSION, "requestId": request["requestId"], "requiresConfirmation": True}

    def fallback(reason, **extra):
        return {**result, "source": "rules", "reason": reason, "proposal": rule_proposal(request), **extra}

    command = command or [sys.executable, "-m", "ai.suggest_draft"]
    try:
        process = subprocess.run(
            command, cwd=ROOT, input=json.dumps(request, ensure_ascii=False).encode("utf-8") + b"\n",
            capture_output=True, timeout=timeout, check=True,
        )
        response = decode_json(process.stdout)
        if not has_envelope(response, request["requestId"]):
            raise ContractError("invalidEnvelope")
        if response.get("event") == "suggestDraftError":
            fields(response, ("schemaVersion", "requestId", "event", "code"), ("httpStatus",))
            code = response["code"]
            if not isinstance(code, str) or code not in ERROR_CODES:
                raise ContractError("unknownError")
            status = response.get("httpStatus")
            if "httpStatus" in response and (type(status) is not int or not 300 <= status <= 599):
                raise ContractError("invalidHttpStatus")
            return fallback(code, **({"httpStatus": status} if status is not None else {}))
        fields(response, ("schemaVersion", "requestId", "event", "provider", "model", "proposal"))
        if (response["event"], response["provider"], response["model"]) != ("draftSuggested", "deepseek", MODEL):
            raise ContractError("unexpectedAdapter")
        return {**result, "source": "deepseek", "model": MODEL,
                "proposal": validate_proposal(response["proposal"], request)}
    except subprocess.TimeoutExpired:
        return fallback("adapterTimeout")
    except (OSError, subprocess.CalledProcessError):
        return fallback("adapterUnavailable")
    except ContractError:
        return fallback("invalidProposal")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("events", type=Path, help="events.jsonl from the bundled report fixture")
    arguments = parser.parse_args()
    try:
        with arguments.events.open("rb") as source:
            events = [decode_json(line) for line in source]
        request = make_request(event for event in events if isinstance(event, dict))
    except (ContractError, OSError):
        parser.exit(2, "No usable report steps were found in the supplied run log.\n")
    sys.stdout.buffer.write(json.dumps(preview(request), ensure_ascii=False, indent=2).encode("utf-8") + b"\n")


if __name__ == "__main__":
    main()
