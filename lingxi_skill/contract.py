import json
import ntpath
import re
from urllib.parse import urlsplit


ACTIONS = {"fill", "click", "hover", "keys", "copy", "paste", "wait", "submit", "scroll", "drag"}
TYPES = {"text", "date", "integer", "decimal", "email", "phone", "boolean"}
IDENTIFIER = re.compile(r"[A-Za-z][A-Za-z0-9_-]{0,63}\Z")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def mapping(item, required, optional, label):
    require(isinstance(item, dict) and required <= item.keys() <= required | optional, f"{label}结构无效")


def string(value, maximum=1000):
    return isinstance(value, str) and 0 < len(value.strip()) <= maximum and "\0" not in value


def identifier(value):
    return isinstance(value, str) and IDENTIFIER.fullmatch(value)


def locator(value):
    return string(value, 512) or isinstance(value, dict) and bool(value) and len(json.dumps(value)) < 12000


def target_definition(target):
    require(isinstance(target, dict), "执行目标无效")
    if target.get("kind") == "browser":
        mapping(target, {"kind", "url"}, set(), "网页目标")
        require(string(target["url"], 2048), "网页地址无效")
        address = urlsplit(target["url"])
        require(address.scheme in {"http", "https"} and address.hostname and not address.username
                and not address.password, "仅支持无内嵌凭据的 HTTP(S) 网页目标")
    else:
        mapping(target, {"kind", "image", "className"}, {"title", "ownerClassName"}, "Windows 目标")
        require(target["kind"] == "desktop" and string(target["image"]) and ntpath.isabs(target["image"])
                and string(target["className"], 255), "Windows 目标需要绝对程序路径和窗口类名")
        require("title" not in target or string(target["title"], 512), "窗口标题无效")
        require("ownerClassName" not in target or string(target["ownerClassName"], 256), "所属窗口类名无效")
    return target


def condition(predicate, targets, fields):
    mapping(predicate, {"locator"}, {"equals", "field", "contains", "target", "wholeValue"}, "读回条件")
    require(locator(predicate["locator"]) and (("equals" in predicate) != ("field" in predicate)), "读回条件需要一个匹配值")
    require("equals" not in predicate or isinstance(predicate["equals"], str) and len(predicate["equals"]) <= 4000,
            "读回文本无效")
    require("field" not in predicate or identifier(predicate["field"]) and predicate["field"] in fields, "读回字段无效")
    require("contains" not in predicate or type(predicate["contains"]) is bool, "读回匹配类型无效")
    require("wholeValue" not in predicate or predicate["wholeValue"] is True and predicate.get("contains") is True
            and "field" in predicate, "完整资料值匹配需要指定资料字段")
    require("target" not in predicate or identifier(predicate["target"]) and predicate["target"] in targets, "读回目标无效")


def validate(document):
    mapping(document, {"name", "targets", "fields", "steps"}, {"schemaVersion", "description"}, "Skill")
    require(document.get("schemaVersion", 1) == 1 and string(document["name"], 120), "Skill 版本或名称无效")
    require("description" not in document or string(document["description"], 500), "Skill 描述无效")
    targets = document["targets"]
    require(isinstance(targets, dict) and 1 <= len(targets) <= 64, "需要至少一个执行目标")
    for key, target in targets.items():
        require(identifier(key), "执行目标 ID 无效")
        target_definition(target)
    require(isinstance(document["fields"], list) and len(document["fields"]) <= 200, "字段列表无效")
    field_ids = set()
    for field in document["fields"]:
        mapping(field, {"id", "label"}, {"type", "aliases", "default", "publicLabel", "source", "context"}, "字段")
        require(identifier(field["id"]) and field["id"] not in field_ids and string(field["label"], 120), "字段 ID 或名称无效")
        require(isinstance(field.get("type", "text"), str) and field.get("type", "text") in TYPES, "字段类型无效")
        aliases = field.get("aliases", [])
        require(isinstance(aliases, list) and len(aliases) <= 20 and all(string(value, 120) for value in aliases), "字段别名无效")
        require("default" not in field or string(field["default"], 4000), "默认值无效")
        require("publicLabel" not in field or string(field["publicLabel"], 64), "公共字段名无效")
        require("source" not in field or string(field["source"], 120), "来源规则无效")
        require("context" not in field or string(field["context"], 120), "资料字段的演示分组无效")
        field_ids.add(field["id"])
    steps = document["steps"]
    require(isinstance(steps, list) and 1 <= len(steps) <= 500, "需要至少一个可执行步骤")
    seen = set()
    for step in steps:
        mapping(step, {"id", "target", "action", "locator"},
                {"field", "keys", "label", "verify", "when", "onBlocked", "reviewLocator", "reviewTarget", "submitCandidate", "delta",
                 "endLocator", "timeoutMs", "suggestedVerifyLocator"}, "步骤")
        require(identifier(step["id"]) and step["id"] not in seen, "步骤 ID 无效或重复")
        require(identifier(step["target"]) and step["target"] in targets and locator(step["locator"]), "步骤目标或定位无效")
        action = step["action"]
        require(isinstance(action, str) and action in ACTIONS, "步骤动作不受支持")
        require("label" not in step or string(step["label"], 256), "步骤说明无效")
        require("submitCandidate" not in step or type(step["submitCandidate"]) is bool, "提交标记无效")
        require(not step.get("submitCandidate") or action == "submit", "请先明确分类可能写入系统的步骤")
        require(action != "fill" or "field" in step, "填写步骤缺少输入字段")
        require("field" not in step or identifier(step["field"]) and step["field"] in field_ids, "步骤引用未知字段")
        require("reviewLocator" not in step or locator(step["reviewLocator"]), "核对定位无效")
        require("reviewTarget" not in step or identifier(step["reviewTarget"]) and step["reviewTarget"] in targets and
                "reviewLocator" in step, "跨页面核对需要有效的目标与定位")
        require("suggestedVerifyLocator" not in step or locator(step["suggestedVerifyLocator"]), "候选读回定位无效")
        require("endLocator" not in step or locator(step["endLocator"]), "拖拽终点定位无效")
        require("timeoutMs" not in step or type(step["timeoutMs"]) is int and 0 <= step["timeoutMs"] <= 15000, "验证超时无效")
        require("delta" not in step or isinstance(step["delta"], dict)
                and step["delta"].keys() <= {"dx", "dy"}
                and all(type(item) is int and abs(item) <= 10000 for item in step["delta"].values()), "滚动量无效")
        if action == "keys":
            keys = step.get("keys")
            require(string(keys, 100) or isinstance(keys, list) and 1 <= len(keys) <= 12 and
                    all(string(key, 45) for key in keys), "键盘快捷键无效")
        for key in ("verify", "when"):
            if key in step:
                condition(step[key], targets, field_ids)
        require(action != "submit" or "verify" in step, "提交步骤必须配置提交结果读回条件")
        if "onBlocked" in step:
            rule = step["onBlocked"]
            mapping(rule, {"when", "goto"}, set(), "恢复规则")
            condition(rule["when"], targets, field_ids)
            require(identifier(rule["goto"]) and rule["goto"] != step["id"], "恢复步骤无效")
        seen.add(step["id"])
    for step in steps:
        if "onBlocked" in step:
            require(step["onBlocked"]["goto"] in seen, "恢复规则引用未知步骤")
    return document


def parse(text):
    require(string(text, 750_000), "Skill 文档为空或超过大小限制")

    def checked_object(pairs):
        result = dict(pairs)
        require(len(result) == len(pairs), "Skill JSON 含重复键")
        return result

    try:
        return validate(json.loads(text, object_pairs_hook=checked_object))
    except (json.JSONDecodeError, RecursionError) as error:
        raise ValueError("Skill JSON 格式无效") from error
