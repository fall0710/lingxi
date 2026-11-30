"""Versioned contract for report draft previews shared by the adapter and native client."""

import json
import re
from dataclasses import dataclass

SCHEMA_VERSION = 1
MAX_MESSAGE_BYTES = 64 * 1024
MODEL = "deepseek-flash"
REQUEST_ID = re.compile(r"[a-zA-Z0-9_-]{1,80}")
LABEL = re.compile(r"[\w \-()（）·，、]{1,48}")


@dataclass(frozen=True)
class StepRole:
    name: str
    label: str
    check: str
    parameter_type: str | None = None


REPORT_STEPS = {
    "focus-report": StepRole("window", "聚焦报表窗口", "windowFocused"),
    "set-report-date": StepRole("reportDate", "填写报表日期", "valueEquals", "date"),
    "select-region": StepRole("region", "选择报表地区", "itemSelected", "enum"),
    "query": StepRole("query", "查询并确认结果刷新", "freshResult"),
    "wait-for-result": StepRole("result", "核对当前报表结果", "freshResult"),
    "export-csv": StepRole("export", "导出结果到本次运行目录", "exportCompleted"),
    "verify-csv": StepRole("artifact", "校验 CSV 表头和数据", "artifactMatches"),
}

ERROR_CODES = frozenset({
    "invalidRequest", "invalidProposal", "apiKeyMissing", "apiKeyInvalid", "providerTimeout", "providerUnavailable",
    "providerAuthFailed", "providerBalanceRequired", "providerRateLimited", "providerRejected",
})


class ContractError(ValueError):
    pass


def unique_members(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ContractError("duplicateMember")
        result[key] = value
    return result


def decode_json(message):
    if len(message) > MAX_MESSAGE_BYTES:
        raise ContractError("messageTooLarge")
    try:
        if isinstance(message, bytes):
            message = message.decode("utf-8", errors="strict")
        return json.loads(message, object_pairs_hook=unique_members)
    except (UnicodeError, ValueError, RecursionError) as error:
        raise ContractError("invalidJson") from error


def fields(value, required, optional=()):
    if not isinstance(value, dict) or not set(required) <= value.keys() or value.keys() - set(required) - set(optional):
        raise ContractError("unexpectedFields")


def valid_id(value):
    return isinstance(value, str) and REQUEST_ID.fullmatch(value) is not None


def has_envelope(value, request_id):
    return (isinstance(value, dict) and type(value.get("schemaVersion")) is int and
            value["schemaVersion"] == SCHEMA_VERSION and value.get("requestId") == request_id)


def parse_request(value):
    fields(value, ("schemaVersion", "requestId", "command", "steps"))
    if (not valid_id(value["requestId"]) or not has_envelope(value, value["requestId"]) or
            value["command"] != "suggestDraft"):
        raise ContractError("invalidEnvelope")
    steps = value["steps"]
    if not isinstance(steps, list) or not 1 <= len(steps) <= len(REPORT_STEPS):
        raise ContractError("invalidSteps")
    used = set()
    for step in steps:
        fields(step, ("stepId", "role", "observed"))
        step_id = step["stepId"]
        if (not isinstance(step_id, str) or step_id not in REPORT_STEPS or step_id in used or
                step["role"] != REPORT_STEPS[step_id].name or type(step["observed"]) is not bool):
            raise ContractError("invalidStepReference")
        used.add(step_id)
    return value


def validate_proposal(proposal, request):
    fields(proposal, ("steps",))
    allowed = {step["stepId"] for step in request["steps"]}
    steps = proposal["steps"]
    if not isinstance(steps, list) or not 1 <= len(steps) <= len(allowed):
        raise ContractError("invalidProposalSteps")
    used = set()
    for step in steps:
        fields(step, ("stepId", "label"), ("parameter", "check"))
        step_id, label = step["stepId"], step["label"]
        if not isinstance(step_id, str) or step_id not in allowed or step_id in used:
            raise ContractError("invalidStepReference")
        used.add(step_id)
        if not isinstance(label, str) or not label.strip() or not LABEL.fullmatch(label):
            raise ContractError("invalidLabel")
        role = REPORT_STEPS[step_id]
        if "check" in step and step["check"] != role.check:
            raise ContractError("invalidCheck")
        if "parameter" in step:
            binding = step["parameter"]
            fields(binding, ("type", "source"))
            if not role.parameter_type or binding != {"type": role.parameter_type, "source": "runtime"}:
                raise ContractError("invalidBinding")
    return proposal


def rule_proposal(request):
    steps = []
    for observed in request["steps"]:
        step_id = observed["stepId"]
        role = REPORT_STEPS[step_id]
        step = {"stepId": step_id, "label": role.label, "check": role.check}
        if role.parameter_type:
            step["parameter"] = {"type": role.parameter_type, "source": "runtime"}
        steps.append(step)
    return {"steps": steps}
