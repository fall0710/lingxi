"""Suggest changes to a parameter preview using quoted evidence from a selected attachment."""

from dataclasses import dataclass
import json
import logging
import os
from pathlib import Path
import math
import re
import sys

from ai.contract import MAX_MESSAGE_BYTES, MODEL, SCHEMA_VERSION, ContractError, decode_json, fields, has_envelope, valid_id
from lingxi_skill.boundary import external_match, normalized, public_name

if __package__:
    from tools.read_attachment import read_source
else:
    from read_attachment import read_source

MAX_SOURCES = 120
MAX_SOURCE_TEXT = 24000
MAX_LINE = 450
CONTACT = re.compile(
    r"(?P<EMAIL>(?<![\w.+-])[A-Z0-9][A-Z0-9._%+-]{0,63}@[A-Z0-9.-]+\.[A-Z]{2,24}\b)"
    r"|(?P<ID>(?<![0-9])[0-9]{17}[0-9X](?![0-9]))"
    r"|(?P<PHONE>(?<![\w-])(?:\+[0-9][0-9 ()-]{6,25}[0-9]|1[3-9][0-9]{9}|"
    r"\(?[0-9]{3}\)?[ -][0-9]{3}[ -][0-9]{4})(?![0-9]))",
    re.IGNORECASE,
)
SECRET = re.compile(
    r"\b(?:password|passcode|api[\s_-]*key|authorization|(?:access|refresh|session|auth)[\s_-]*token|"
    r"(?:client|api)[\s_-]*secret|secret[\s_-]*key|"
    r"bearer\s+[A-Za-z0-9._~+/-]{12,}|sk-[A-Za-z0-9_-]{16,})\b"
    r"|密码|口令|验证码|密钥|私钥|访问令牌|\b(?:BEGIN|END)[ A-Z]+PRIVATE KEY\b",
    re.IGNORECASE,
)
RESERVED_TOKEN = re.compile(r"\[(?:EMAIL|PHONE|ID)_[0-9]+\]")
CONTROL_CHAR = re.compile(r"[\x00-\x1f\x7f-\x9f]")
EMAIL_SLOT = re.compile(r"\be[- ]?mail\b|邮箱|电子邮件", re.IGNORECASE)
PHONE_SLOT = re.compile(r"\b(?:phone|telephone|mobile number)\b|电话|手机号", re.IGNORECASE)
WHOLE_NUMBER = re.compile(r"(?<![A-Za-z0-9.,+\-])[0-9]+(?![A-Za-z0-9.,+\-])")

CONTACT_LABELS = {"联系渠道邮箱": "email", "联系电话": "phone", "电子邮件": "email", "手机号": "phone"}


def local_source_values(sources):
    result = []
    for source in sources:
        pair = re.match(r"^([^:：]{1,120})[:：]\s*(.+)$", source.shown)
        if pair:
            label, quote = pair.groups()
            result.append({"label": label.strip(), "value": source.resolve(quote), "type": "text", "line": source.line})
        for mask in source.masks:
            placeholder = source.shown[mask.start:mask.end]
            label = "email" if placeholder.startswith("[EMAIL_") else "phone" if placeholder.startswith("[PHONE_") else ""
            if label:
                result.append({"label": label, "value": mask.original, "type": label, "line": source.line})
    return result


@dataclass(frozen=True)
class Mask:
    start: int
    end: int
    original: str


@dataclass(frozen=True)
class Source:
    id: str
    line: int
    shown: str
    masks: tuple[Mask, ...]

    def resolve(self, quote):
        start = self.shown.find(quote)
        if start < 0:
            raise ContractError("quoteNotFound")
        end = start + len(quote)
        data = quote
        for mask in reversed(self.masks):
            if mask.start >= end or mask.end <= start:
                continue
            if mask.start < start or mask.end > end:
                raise ContractError("partialPlaceholder")
            left = mask.start - start
            right = mask.end - start
            data = data[:left] + mask.original + data[right:]
        if not data or len(data) > 1000 or CONTROL_CHAR.search(data):
            raise ContractError("invalidGroundedValue")
        return data


def document_text(text, kind):
    if kind != ".json":
        return text
    document = decode_json(text)
    if not isinstance(document, dict):
        raise ContractError("invalidJsonAttachment")
    output = []
    for key, value in document.items():
        if not key or SECRET.search(key) or CONTROL_CHAR.search(key) or type(value) not in (str, int, float):
            continue
        if isinstance(value, float) and not math.isfinite(value):
            continue
        scalar = str(value)
        if scalar and not CONTROL_CHAR.search(scalar) and not SECRET.search(scalar):
            output.append(f"{key}: {scalar}")
    return "\n".join(output)


def build_sources(document):
    result = []
    token_id = 0
    total = 0
    in_private_key = False
    skip_next_value = False
    for line_no, raw in enumerate(document.splitlines(), 1):
        line = raw.strip().replace("\t", " ")
        marker = line.upper()
        if "-----BEGIN " in marker and "PRIVATE KEY-----" in marker:
            in_private_key = True
        if in_private_key:
            if "-----END " in marker and "PRIVATE KEY-----" in marker:
                in_private_key = False
            continue
        if not line:
            continue
        if skip_next_value:
            skip_next_value = False
            continue
        if match := SECRET.search(line):
            skip_next_value = re.fullmatch(r'[\s":=：|]*', line[match.end():]) is not None
            continue
        if RESERVED_TOKEN.search(line) or CONTROL_CHAR.search(line):
            continue
        cursor = 0
        shown = ""
        masks = []
        for match in CONTACT.finditer(line):
            shown += line[cursor:match.start()]
            token_id += 1
            token = f"[{match.lastgroup}_{token_id}]"
            masks.append(Mask(len(shown), len(shown) + len(token), match[0]))
            shown += token
            cursor = match.end()
        shown += line[cursor:]
        if len(shown) > MAX_LINE:
            cutoff = next((mask.start for mask in masks if mask.start < MAX_LINE < mask.end), MAX_LINE)
            shown = shown[:cutoff]
            masks = [mask for mask in masks if mask.end <= cutoff]
        if total + len(shown) > MAX_SOURCE_TEXT or len(result) == MAX_SOURCES:
            break
        result.append(Source(f"s{line_no}", line_no, shown, tuple(masks)))
        total += len(shown)
    return result


def parse_request(line):
    request = decode_json(line)
    fields(request, ("schemaVersion", "requestId", "command", "slots"))
    if not valid_id(request["requestId"]) or not has_envelope(request, request["requestId"]) or request["command"] != "planAttachment":
        raise ContractError("invalidEnvelope")
    slots = request["slots"]
    if not isinstance(slots, list) or not 1 <= len(slots) <= 60:
        raise ContractError("invalidSlots")
    identifiers = set()
    for slot in slots:
        fields(slot, ("id", "label", "kind"))
        if not valid_id(slot["id"]) or slot["id"] in identifiers or slot["kind"] not in ("text", "choice", "integer"):
            raise ContractError("invalidSlot")
        label = slot["label"]
        if not isinstance(label, str) or not label.strip() or len(label) > 80 or SECRET.search(label) or CONTACT.search(label):
            raise ContractError("invalidLabel")
        identifiers.add(slot["id"])
    return request


def verify_contact_type(value, slot):
    if slot["kind"] != "text":
        return
    allowed = {kind for pattern, kind in ((EMAIL_SLOT, "EMAIL"), (PHONE_SLOT, "PHONE"))
               if pattern.search(slot["label"])}
    if allowed:
        contact = CONTACT.fullmatch(value)
        if not contact or contact.lastgroup not in allowed:
            raise ContractError("incompatibleContactValue")


def fit_control(value, slot):
    if slot["kind"] != "integer":
        verify_contact_type(value, slot)
        return value
    matches = WHOLE_NUMBER.findall(value)
    if len(matches) != 1:
        raise ContractError("incompatibleIntegerValue")
    return matches[0]


def materialize(reply, slots, sources):
    fields(reply, ("bindings",))
    identifiers = {slot["id"]: slot for slot in slots}
    available = {source.id: source for source in sources}
    bindings = reply["bindings"]
    if not isinstance(bindings, list) or len(bindings) > len(identifiers):
        raise ContractError("invalidBindings")
    used = set()
    verified = []
    for binding in bindings:
        fields(binding, ("parameterId", "sourceId", "quote"))
        parameter, source, quote = binding["parameterId"], binding["sourceId"], binding["quote"]
        if not valid_id(parameter) or parameter not in identifiers or parameter in used or not valid_id(source) or source not in available:
            raise ContractError("unknownReference")
        if not isinstance(quote, str) or not quote.strip() or len(quote) > MAX_LINE or CONTROL_CHAR.search(quote):
            raise ContractError("invalidQuote")
        evidence = available[source]
        value = fit_control(evidence.resolve(quote), identifiers[parameter])
        verified.append({"parameterId": parameter, "value": value, "line": evidence.line})
        used.add(parameter)
    return {"bindings": verified, "unmapped": [slot["id"] for slot in slots if slot["id"] not in used]}


def respond(line, path):
    response = {"schemaVersion": SCHEMA_VERSION, "requestId": "", "event": "attachmentPlanError"}
    try:
        envelope = decode_json(line)
        if isinstance(envelope, dict) and valid_id(envelope.get("requestId")):
            response["requestId"] = envelope["requestId"]
        request = parse_request(line)
    except ContractError:
        return {**response, "code": "invalidRequest"}
    token = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not token:
        return {**response, "code": "apiKeyMissing"}
    status, text = read_source(path)
    if status != "ok":
        return {**response, "code": status}
    try:
        sources = build_sources(document_text(text, path.suffix.lower()))
    except ContractError:
        return {**response, "code": "invalidAttachment"}
    if not sources:
        return {**response, "code": "noUsableText"}
    try:
        evidence = local_source_values(sources)
        pending, bindings = [], []
        for slot in request["slots"]:
            label = normalized(slot["label"])
            label = CONTACT_LABELS.get(label, label)
            matches = [item for item in evidence if normalized(item["label"]) == label]
            if len({item["value"] for item in matches}) == 1:
                item = matches[0]
                try:
                    value = fit_control(item["value"], slot)
                except ContractError:
                    continue
                else:
                    bindings.append({"parameterId": slot["id"], "value": value, "line": item["line"]})
                continue
            pending.append({"id": slot["id"], "publicLabel": public_name(label) or "", "type": label if label in {"email", "phone"} else "text"})
        suggestions = external_match(pending, evidence)
        for slot in request["slots"]:
            if slot["id"] in suggestions:
                value = suggestions[slot["id"]]
                try:
                    converted = fit_control(value, slot)
                except ContractError:
                    continue
                line_no = next(item["line"] for item in evidence if item["value"] == value)
                bindings.append({"parameterId": slot["id"], "value": converted, "line": line_no})
        matched = {item["parameterId"] for item in bindings}
        preview = {"bindings": bindings, "unmapped": [slot["id"] for slot in request["slots"] if slot["id"] not in matched]}
    except ContractError:
        return {**response, "code": "invalidProposal"}
    return {**response, "event": "attachmentPlanned", "model": MODEL, "requiresConfirmation": True, **preview}


def main():
    logging.getLogger("pypdf").setLevel(logging.CRITICAL)
    line = sys.stdin.buffer.readline(MAX_MESSAGE_BYTES + 1)
    if len(sys.argv) == 2 and len(line) <= MAX_MESSAGE_BYTES and line.endswith(b"\n"):
        response = respond(line, Path(sys.argv[1]))
    else:
        response = {"schemaVersion": SCHEMA_VERSION, "requestId": "", "event": "attachmentPlanError", "code": "invalidRequest"}
    sys.stdout.buffer.write(json.dumps(response, ensure_ascii=False).encode("utf-8") + b"\n")


if __name__ == "__main__":
    main()
