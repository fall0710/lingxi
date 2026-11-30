import json
import re

from .contract import ACTIONS, locator, string, target_definition
from .boundary import public_name
from .recording_hints import field_suggestions, locator_key, observed_selection, step_suggestions


SUBMIT = re.compile(r"\b(submit|save|send|approve|confirm|publish|post)\b|提交|保存|发送|审批|确认|入账|过账|发布", re.I)
SECRET = re.compile(r"密码|口令|验证码|密钥|password|passcode|secret|token", re.I)
FIELD_TYPE = {"date": "date", "email": "email", "tel": "phone", "number": "decimal",
              "checkbox": "boolean", "boolean": "boolean"}


def focus_click(click, edit):
    if click.get("action") != "click" or edit.get("action") not in {"fill", "paste"}:
        return False
    if click.get("target") != edit.get("target") or click.get("submitCandidate"):
        return False
    left, right = click.get("locator"), edit.get("locator")
    if not isinstance(left, dict) or not isinstance(right, dict):
        return False
    if left.get("button", "left") != "left" or left.get("clickCount", 1) != 1:
        return False
    if left.get("kind") == "uia" and left.get("controlType") == "Edit":
        return left == right
    fingerprint = left.get("fingerprint", {})
    if fingerprint.get("tag") not in {"input", "textarea", "select"} or fingerprint.get("type") == "submit":
        return False
    ignored = {"button", "relative", "clickCount", "readMode"}
    return {key: value for key, value in left.items() if key not in ignored} == {
        key: value for key, value in right.items() if key not in ignored}


def draft(name, events):
    by_target = {}
    field_lookup = {}
    document = {"schemaVersion": 1, "name": name.strip() or "新 Skill", "targets": {}, "fields": [], "steps": []}
    warnings = []
    suggestions = []
    prior_fields = {}
    previous = None
    buffered = False
    ordered = sorted(events, key=lambda event: event.get("eventTime", 0))
    for index, event in enumerate(ordered):
        if index + 1 < len(ordered) and focus_click(event, ordered[index + 1]):
            continue
        target, action, loc = event.get("target"), event.get("action"), event.get("locator")
        if action not in ACTIONS or not locator(loc):
            continue
        try:
            target_definition(target)
        except ValueError:
            continue
        label = event.get("label") or ""
        if action in {"fill", "copy", "paste", "keys"} and SECRET.search(label):
            warnings.append("已略过凭据输入或复制")
            continue
        # Recorder storage contains only references and input intent, never typed text or clipboard values.
        target_key = by_target.setdefault(json.dumps(target, sort_keys=True), f"app{len(by_target) + 1}")
        document["targets"][target_key] = target
        signature = locator_key(target_key, loc)
        if previous and previous[0] == signature and previous[1] == action and action in {"fill", "hover", "copy"}:
            continue
        if (previous and previous[0] == signature and previous[1] == "hover" and action == "click"
                and event.get("eventTime", 0) - previous[2] < 700):
            document["steps"].pop()
        step = {"id": f"step{len(document['steps']) + 1}", "target": target_key, "action": action, "locator": loc}
        previous = (signature, action, event.get("eventTime", 0))
        if string(label, 256):
            step["label"] = label
        if action == "copy":
            buffered = True
        if action == "fill" or action == "paste" and not buffered:
            field = field_lookup.get(signature)
            if field is None:
                observed_format = FIELD_TYPE.get(event.get("fieldType"))
                field = {"id": f"input{len(field_lookup) + 1}", "label": label[:120] or f"输入 {len(field_lookup) + 1}",
                         "type": observed_format or "text", "_observedFormat": observed_format is not None}
                if public := public_name(field["label"]):
                    field["publicLabel"] = public
                document["fields"].append(field)
                field_lookup[signature] = field
            context = event.get("fieldContext")
            if string(context, 120) and not SECRET.search(context):
                field.setdefault("context", context.strip())
            observed_labels = event.get("fieldLabels")
            if isinstance(observed_labels, list):
                field.setdefault("_observedAliases", [])
                for candidate in observed_labels[:4]:
                    if string(candidate, 120) and not SECRET.search(candidate):
                        field["_observedAliases"].append(candidate.strip())
            step["field"] = field["id"]
            prior_fields[signature] = field
        if action == "keys":
            step["keys"] = event.get("keys")
        for member in ("delta", "endLocator"):
            if member in event:
                step[member] = event[member]
        selection = observed_selection(action, loc, event.get("selectionEvidence"))
        if action in {"click", "keys"} and (event.get("submitCandidate") or
                                            action == "click" and not selection and SUBMIT.search(label.strip())):
            step["action"] = "submit"
            step["submitCandidate"] = True
        if locator(event.get("verifyLocator")):
            step["suggestedVerifyLocator"] = event["verifyLocator"]
        suggestions.extend(step_suggestions(step, event.get("resultEvidence"), prior_fields, selection))
        document["steps"].append(step)
    if not document["steps"]:
        warnings.append("没有捕获到可复用步骤。请核对所选窗口或浏览器页面，以及操作是否受控件支持。")
    suggestions.extend(field_suggestions(document["fields"]))
    return {"document": json.dumps(document, ensure_ascii=False, indent=2), "stepCount": len(document["steps"]),
            "warnings": list(dict.fromkeys(warnings)), "suggestions": suggestions}
