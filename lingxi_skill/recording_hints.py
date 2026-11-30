import json
import re
from collections import Counter

from .boundary import normalized
from .contract import locator


# These groups describe equivalent labels, not merely related business concepts.
LABEL_GROUPS = (
    ("email", ("电子邮箱", "电子邮件", "邮箱", "邮箱地址", "Email", "Email address", "E-mail")),
    ("phone", ("手机号", "手机号码", "Mobile number", "Mobile phone number")),
    ("phone", ("电话", "联系电话", "Phone", "Phone number", "Telephone")),
    ("date", ("报到日期", "报到日", "Arrival date")),
    ("date", ("入职日期", "入职日", "Joining date")),
    ("date", ("合同生效日", "合同生效日期", "Contract effective date")),
    ("date", ("开始日期", "起始日期", "Start date")),
    ("date", ("结束日期", "End date")),
    ("date", ("截止日期", "截止日", "Deadline date")),
    ("date", ("日期", "Date")),
    ("text", ("报表月份", "报表月", "Report month")),
    ("text", ("币种", "货币种类", "Currency")),
    ("decimal", ("金额", "Amount")),
    ("decimal", ("总金额", "合计金额", "Total amount")),
    ("decimal", ("数量", "Quantity", "Qty")),
    ("text", ("工号", "员工编号", "Employee ID", "Employee number")),
    ("text", ("姓名", "全名", "Full name")),
    ("text", ("部门", "所属部门", "Department")),
    ("text", ("批次号", "批次编号", "Batch number", "Batch reference")),
    ("text", ("单据编号", "单据号", "Document number")),
    ("text", ("参考编号", "参考号", "Reference number")),
    ("text", ("备注", "备注说明", "Notes", "Remarks")),
)
BY_LABEL = {normalized(name): (kind, aliases) for kind, aliases in LABEL_GROUPS for name in aliases}
TYPE_LABEL = {"text": "文字", "date": "日期", "integer": "整数", "decimal": "数字或金额",
              "email": "邮箱", "phone": "电话", "boolean": "是或否"}
GENERIC_INPUT_NAME = re.compile(r"^(?:edit\s*#|输入\s*\d|input\s*\d)", re.I)

PUBLIC_RESULT_STATES = frozenset(map(normalized, (
    "已保存", "保存成功", "已提交", "提交成功", "已登记", "登记成功", "已完成", "操作成功", "执行成功",
    "已发送", "发送成功", "已创建", "创建成功", "已导出", "导出成功", "已更新", "更新成功",
    "查询成功", "已审批", "审批通过", "Saved", "Submitted", "Completed", "Success", "Record saved",
    "Saved successfully", "Submitted successfully", "Operation successful", "Registration complete", "Submission successful",
)))


def locator_key(target, control):
    return target, json.dumps(control, sort_keys=True)


def field_suggestions(fields):
    learned_names = [list(dict.fromkeys(field.pop("_observedAliases", []))) for field in fields]
    for field, names in zip(fields, learned_names):
        if names and GENERIC_INPUT_NAME.match(field["label"]):
            field["label"] = names[0]
    primary_names = [normalized(field["label"]) for field in fields]
    primary_counts = Counter(primary_names)
    scope_counts = Counter((normalized(field.get("context", "")), name) for field, name in zip(fields, primary_names))
    observed_counts = Counter(name for aliases in learned_names for name in {normalized(alias) for alias in aliases})
    groups = Counter(BY_LABEL[name] for name in primary_names if name in BY_LABEL)
    suggestions = []
    for field, name, observed in zip(fields, primary_names, learned_names):
        group = BY_LABEL.get(name)
        category = "fieldReview"
        context = field.get("context", "")
        if primary_counts[name] > 1:
            if context and scope_counts[(normalized(context), name)] == 1:
                category = "field"
                detail = f"演示里这个资料项属于「{context}」。同名的 Excel 资料可以按这个工作表区分。"
            else:
                detail = "演示里有同名资料项。请核对它们各自的名称或来源，每次使用本次提供的值。"
        elif GENERIC_INPUT_NAME.match(field["label"]):
            detail = "这个输入框没有可读的资料名称。可以按业务含义改名，供下次按名称匹配。"
        else:
            category = "field"
            alternatives = [label for label in observed if normalized(label) not in primary_counts
                            and observed_counts[normalized(label)] == 1]
            extras = []
            if group:
                kind, aliases = group
                if field["type"] == "text" and not field.get("_observedFormat"):
                    field["type"] = kind
                if groups[group] == 1 and field["type"] == kind:
                    extras = [alias for alias in aliases if normalized(alias) not in primary_counts
                              and normalized(alias) not in observed_counts]
            if alternatives or extras:
                field["aliases"] = list({normalized(alias): alias for alias in [*alternatives, *extras]}.values())[:20]
            detail = f"按演示中的「{field['label']}」匹配。"
            if alternatives:
                examples = "、".join(f"「{alias}」" for alias in alternatives[:3])
                detail += f"控件也标为{examples}，这些名称可用于匹配资料。"
            elif extras:
                examples = "、".join(f"「{alias}」" for alias in extras[:3])
                detail += f"也识别{examples}。"
            detail += f"格式为{TYPE_LABEL[field['type']]}，每次使用本次资料。"
        field.pop("_observedFormat", None)
        suggestions.append({"kind": category, "id": field["id"], "title": field["label"], "detail": detail})
    return suggestions


def observed_selection(action, clicked, evidence):
    if action == "click" and isinstance(evidence, dict):
        control, state = evidence.get("locator"), evidence.get("state")
        if (isinstance(control, dict) and locator(control) and control.get("readMode") == "selectionState"
                and {key: value for key, value in control.items() if key != "readMode"} == clicked
                and state in ("selected", "unselected")):
            return control, state
    return None


def step_suggestions(step, evidence, prior_fields, selection):
    title = step.get("label", "录制步骤")
    reviewed = step["action"] == "submit"
    suggestions = []
    if reviewed:
        suggestions.append({"kind": "submit", "id": step["id"], "title": title,
                            "detail": "这一步可能写入业务系统，建议核对实际填写结果后再提交。"})
    # Submission verifies absence before dispatch. Ordinary step checks do not
    # have that protection against a success message left by an earlier run.
    if not reviewed:
        if selection:
            control, state = selection
            opposite = "unselected" if state == "selected" else "selected"
            step["when"] = {"locator": control, "equals": opposite}
            step["verify"] = {"locator": control, "equals": state}
            wording = "选中" if state == "selected" else "取消选中"
            suggestions.append({"kind": "selection", "id": step["id"], "title": title,
                                "detail": f"演示中这次点击{wording}了这个项目。下次按实际状态执行这一步。"})
        if (not suggestions and isinstance(evidence, dict) and evidence.get("kind") in ("changed", "status", "field")
                and locator(evidence.get("locator"))):
            step["suggestedVerifyLocator"] = evidence["locator"]
            suggestions.append({"kind": "observedResult", "id": step["id"], "title": title,
                                "detail": "演示中这一步改变了一个可读的结果位置。需要检查结果时，可以在步骤中选用它。"})
        return suggestions
    if isinstance(evidence, dict) and locator(evidence.get("locator")):
        verify = {"locator": evidence["locator"]}
        if evidence.get("kind") == "status":
            value = evidence.get("text")
            if isinstance(value, str) and value == value.strip() and len(value) <= 64 and normalized(value) in PUBLIC_RESULT_STATES:
                verify["equals"] = value
                step["verify"] = verify
                suggestions.append({"kind": "verification", "id": step["id"], "title": title,
                                    "detail": f"演示中观察到结果变为「{value}」。建议用这个位置核对执行结果。"})
        elif evidence.get("kind") == "field" and locator(evidence.get("fieldLocator")) and type(evidence.get("contains", False)) is bool:
            field = prior_fields.get(locator_key(step["target"], evidence["fieldLocator"]))
            if field is not None:
                verify["field"] = field["id"]
                if evidence.get("contains") is True:
                    verify.update(contains=True, wholeValue=True)
                step["verify"] = verify
                suggestions.append({"kind": "verification", "id": step["id"], "title": title,
                                    "detail": f"演示中在结果位置读到了「{field['label']}」。建议核对本次提供的资料值。"})
        elif evidence.get("kind") == "changed":
            step["suggestedVerifyLocator"] = evidence["locator"]
            suggestions.append({"kind": "needsReview", "id": step["id"], "title": title,
                                "detail": "演示后这个结果位置发生了变化。请确认其中哪项信息能用来查重和判断执行成功。"})
            return suggestions
    if reviewed and "verify" not in step:
        suggestions.append({"kind": "needsReview", "id": step["id"], "title": title,
                            "detail": "演示中没读到明确回执。请在步骤中选择能用于查重和确认结果的位置，例如保存状态或本次记录编号。"})
    return suggestions
