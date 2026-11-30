"""Plan one batch of desktop actions against the currently observed controls."""

import json
import os
import sys
import uuid

from ai.contract import MAX_MESSAGE_BYTES, MODEL, SCHEMA_VERSION, ContractError, decode_json, fields, has_envelope, valid_id
from ai.suggest_draft import ProviderError, complete_json

if __package__:
    from tools.plan_attachment import build_sources
else:
    from plan_attachment import build_sources

ROLES = {"select": "list", "toggle": "toggle", "read": "text", "invoke": "button"}
PUBLIC_OPERATIONS = {"refresh", "reload", "search", "open", "close", "next", "back", "filter", "取消", "返回", "查询", "刷新"}


def projected(task, controls):
    ids, output = {}, []

    def item(control, named_button=False):
        ref = "C_" + uuid.uuid4().hex[:12]
        ids[ref] = control["id"]
        label = control["label"].strip().casefold()
        public = label if named_button and label in PUBLIC_OPERATIONS else None
        return {"id": ref, "label": public or "", "referenced": bool(label and label in task.casefold())}

    for control in controls:
        row = item(control, control["role"] == "button") | {"role": control["role"]}
        if "options" in control:
            row["options"] = [item(option) for option in control["options"]]
        output.append(row)
    return {"controls": output}, ids


def restore_plan(proposal, ids, controls):
    fields(proposal, ("steps", "after"))
    if not isinstance(proposal["steps"], list) or len(proposal["steps"]) > 8:
        raise ContractError("invalidPlan")
    known = {control["id"]: control for control in controls}
    restored = []
    for proposed in proposal["steps"]:
        fields(proposed, ("action", "controlId"), ("optionId", "observeId", "checked"))
        step = dict(proposed)
        for key in ("controlId", "optionId", "observeId"):
            if key in step:
                if not isinstance(step[key], str) or step[key] not in ids:
                    raise ContractError("unknownReference")
                step[key] = ids[step[key]]
        if step.get("action") == "invoke" and step.get("observeId") in known:
            step["contains"] = known[step["observeId"]]["label"]
        if step.get("action") == "read" and step["controlId"] in known:
            step["contains"] = known[step["controlId"]]["label"]
        restored.append(step)
    return validate_actions({"steps": restored, "after": proposal["after"]}, controls)


def clean_text(value, maximum):
    if not isinstance(value, str) or not value.strip() or len(value) > maximum:
        raise ContractError("invalidText")
    return " ".join(source.shown for source in build_sources(value))


def catalog(controls):
    if not isinstance(controls, list) or not 1 <= len(controls) <= 32:
        raise ContractError("invalidControls")
    result = []
    known = set()
    for item in controls:
        fields(item, ("id", "role", "label"), ("options", "checked", "selectedId"))
        role = item["role"]
        if not isinstance(role, str) or role not in ROLES.values() or not valid_id(item["id"]) or item["id"] in known:
            raise ContractError("invalidControl")
        known.add(item["id"])
        extra = {"list": ("options",), "toggle": ("checked",)}.get(role, ())
        fields(item, ("id", "role", "label", *extra), ("selectedId",) if role == "list" else ())
        filtered = {"id": item["id"], "role": role, "label": clean_text(item["label"], 450)}
        if role == "list":
            if not isinstance(item["options"], list) or not 1 <= len(item["options"]) <= 14:
                raise ContractError("invalidOptions")
            options = {}
            for option in item["options"]:
                fields(option, ("id", "label"))
                if not valid_id(option["id"]) or option["id"] in options:
                    raise ContractError("invalidOption")
                options[option["id"]] = clean_text(option["label"], 256)
            filtered["options"] = [{"id": key, "label": label} for key, label in options.items() if label]
            if "selectedId" in item:
                selected = item["selectedId"]
                if not valid_id(selected) or selected not in options:
                    raise ContractError("invalidSelection")
                if options[selected]:
                    filtered["selectedId"] = selected
            if not filtered["options"]:
                continue
        if role == "toggle":
            if type(item["checked"]) is not bool:
                raise ContractError("invalidToggle")
            filtered["checked"] = item["checked"]
        if filtered["label"]:
            result.append(filtered)
    return result


def validate_actions(reply, controls):
    fields(reply, ("steps", "after"))
    steps, after = reply["steps"], reply["after"]
    if not isinstance(steps, list) or len(steps) > 8 or after not in ("finish", "observeAgain", "needsInput"):
        raise ContractError("invalidPlan")
    if bool(steps) == (after == "needsInput"):
        raise ContractError("invalidPlanLength")
    observed = {control["id"]: control for control in controls}
    changed_ui = False
    for step in steps:
        fields(step, ("action", "controlId"), ("optionId", "checked", "observeId", "contains"))
        action, control_id = step["action"], step["controlId"]
        if not isinstance(action, str) or action not in ROLES or not valid_id(control_id):
            raise ContractError("invalidAction")
        target = observed.get(control_id)
        if target is None or target["role"] != ROLES[action]:
            raise ContractError("invalidTarget")
        extra = {"select": ("optionId",), "toggle": ("checked",), "invoke": ("observeId", "contains")}.get(action, ())
        fields(step, ("action", "controlId", *extra), ("contains",) if action == "read" else ())
        if action == "select" and not any(step["optionId"] == option["id"] for option in target["options"]):
            raise ContractError("invalidOption")
        if action == "toggle" and type(step["checked"]) is not bool:
            raise ContractError("invalidToggle")
        if "contains" in step and clean_text(step["contains"], 128) != step["contains"]:
            raise ContractError("invalidCondition")
        if action == "invoke":
            observe_id = step["observeId"]
            if not valid_id(observe_id) or observed.get(observe_id, {}).get("role") != "text":
                raise ContractError("invalidObservation")
        if action == "read" and changed_ui and "contains" not in step:
            raise ContractError("missingReadCondition")
        changed_ui |= action != "read"
    return reply


def respond(line):
    response = {"schemaVersion": SCHEMA_VERSION, "requestId": "", "event": "desktopPlanError"}
    try:
        request = decode_json(line)
        if isinstance(request, dict) and valid_id(request.get("requestId")):
            response["requestId"] = request["requestId"]
        fields(request, ("schemaVersion", "requestId", "command", "task", "controls"), ("progress",))
        if (not response["requestId"] or not has_envelope(request, response["requestId"]) or
                request["command"] != "planDesktop"):
            raise ContractError("invalidRequest")
        task = clean_text(request["task"], 1000)
        controls = catalog(request["controls"])
        if "progress" in request:
            clean_text(request["progress"], 2000)
    except ContractError:
        return {**response, "code": "invalidRequest"}
    if not task or not controls:
        return {**response, "code": "noUsableContext"}
    token = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not token:
        return {**response, "code": "apiKeyMissing"}
    try:
        data, ids = projected(task, controls)
        prompt = ('Use only observed references and generic control types. referenced=true means the current instruction '
                  'mentioned that control locally. When the requested outcome is unclear return {"steps":[],"after":"needsInput"}. '
                  'Return steps with action and controlId, plus optionId for select, checked for toggle, or observeId '
                  'for invoke. Actions: select, toggle, read, invoke. Never include actual values or contains. '
                  'Return JSON with steps and after (finish, observeAgain, or needsInput).')
        plan = restore_plan(complete_json(prompt, data, token, max_tokens=1100), ids, controls)
    except ContractError:
        return {**response, "code": "invalidProposal"}
    except ProviderError as error:
        return {**response, "code": error.code}
    return {**response, "event": "desktopPlanned", "model": MODEL, "requiresConfirmation": True, "plan": plan}


def main():
    line = sys.stdin.buffer.readline(MAX_MESSAGE_BYTES + 1)
    response = respond(line if line.endswith(b"\n") else b"")
    sys.stdout.buffer.write(json.dumps(response, ensure_ascii=False).encode("utf-8") + b"\n")


if __name__ == "__main__":
    main()
