"""Project local data onto the small vocabulary approved for an external model."""

import os
import unicodedata
import uuid
from itertools import islice

from ai.contract import ContractError
from ai.suggest_draft import ProviderError, complete_json


PUBLIC_NAMES = frozenset({
    "日期", "报到日期", "入职日期", "合同生效日", "开始日期", "截止日期", "结束日期", "起始日期",
    "报表月份", "月份", "币种", "金额", "总金额", "数量", "地区", "姓名", "电话", "邮箱", "名称",
    "地址", "类别", "部门", "标题", "组织", "城市", "国家", "编号", "备注", "状态",
    "date", "start date", "end date", "effective date", "joining date", "arrival date", "report month",
    "month", "currency", "amount", "total amount", "quantity", "region", "name", "email", "phone",
    "address", "category", "department", "title", "organization", "city", "country", "reference number",
    "notes", "status", "integer", "text", "choice",
})

INSTRUCTION = (
    "Match input fields using only the generic labels and compatible types. Prefer equal meaning. "
    "When labels are unclear or multiple choices are plausible, omit that field. "
    'Return JSON only: {"bindings":[{"fieldRef":"provided reference","sourceRef":"provided reference"}]}. '
    "Only use the references in the request."
)


def normalized(label):
    return " ".join(unicodedata.normalize("NFKC", label).casefold().strip().split())


def public_name(label):
    name = normalized(label)
    return name if name in PUBLIC_NAMES else None


def external_match(fields, sources, *, require_confirmed_label=False):
    token = os.environ.get("DEEPSEEK_API_KEY", "").strip()
    if not token or not fields or not sources:
        return {}
    outgoing_fields = {}
    outgoing_sources = {}
    grouped = {}
    reply = {}
    for field in fields:
        label = public_name(field.get("publicLabel", ""))
        if label:
            accepted_labels = {label} | {normalized(alias) for alias in field.get("aliases", ())}
            outgoing_fields[f"F_{uuid.uuid4().hex[:12]}"] = (field["id"], label, field.get("type", "text"), accepted_labels)
    for source in sources:
        label = public_name(source["label"])
        if label:
            grouped.setdefault((label, source["type"]), set()).add(source["value"])
    ambiguous_types = {kind for (_, kind), values in grouped.items() if len(values) > 1}
    unambiguous = (((label, kind), values) for (label, kind), values in grouped.items() if kind not in ambiguous_types)
    for (label, kind), values in islice(unambiguous, 120):
        outgoing_sources[f"S_{uuid.uuid4().hex[:12]}"] = (next(iter(values)), label, kind)
    if not outgoing_fields or not outgoing_sources:
        return {}
    payload = {
        "fields": [{"ref": key, "label": label, "type": kind} for key, (_, label, kind, _) in outgoing_fields.items()],
        "sources": [{"ref": key, "label": label, "type": kind} for key, (_, label, kind) in outgoing_sources.items()],
    }
    try:
        output = complete_json(INSTRUCTION, payload, token)
        if not isinstance(output, dict) or set(output) != {"bindings"} or not isinstance(output["bindings"], list):
            return {}
        seen_fields = set()
        for binding in output["bindings"]:
            if not isinstance(binding, dict) or set(binding) != {"fieldRef", "sourceRef"}:
                return {}
            field = outgoing_fields.get(binding["fieldRef"])
            source = outgoing_sources.get(binding["sourceRef"])
            if not field or not source or field[0] in seen_fields or (field[2] != "text" and field[2] != source[2]):
                return {}
            seen_fields.add(field[0])
            if not require_confirmed_label or source[1] in field[3]:
                reply[field[0]] = source[0]
    except (ProviderError, ContractError, TypeError):
        return {}
    return reply
