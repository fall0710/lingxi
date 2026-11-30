"""Local fake for observing the Qt-to-bridge contract without desktop dispatch."""

import argparse
import json
import sys


parser = argparse.ArgumentParser()
parser.add_argument("--db", required=True)
parser.add_argument("--worker", required=True)
args = parser.parse_args()
snapshot = None
skills = []
document = json.dumps(
    {
        "name": "合成流程",
        "targets": {"browser1": {"kind": "browser", "url": "http://127.0.0.1:8765/fixture"}},
        "fields": [{"id": "currency", "label": "币种", "type": "text", "publicLabel": "币种"}],
        "steps": [
            {"id": "s1", "target": "browser1", "action": "fill", "field": "currency", "label": "填写币种",
             "locator": {"css": "#currency"}, "when": {"locator": {"selector": "#currency"}, "equals": ""},
             "verify": {"locator": {"selector": "#receipt"}, "field": "currency", "contains": True, "wholeValue": True}},
            {"id": "s2", "target": "browser1", "action": "submit", "keys": "Enter", "submitCandidate": True, "label": "核对月度报表",
             "locator": {"css": "#keyword"}},
        ],
    },
    ensure_ascii=False,
    indent=2,
)

for line in sys.stdin.buffer:
    request = json.loads(line)
    with open(args.db, "a", encoding="utf-8") as log:
        log.write(json.dumps(request, ensure_ascii=False) + "\n")
    method = request["method"]
    result = {}
    if method == "listSkills":
        result["skills"] = skills
    elif method == "listRuns":
        result["runs"] = [snapshot] if snapshot else []
    elif method == "saveSkill":
        row = {"id": "test-skill", "name": "合成流程", "version": 1, "document": request["document"]}
        skills = [row]
        result = row
    elif method == "recordStart":
        result = {"recording": True, "warnings": ["合成权限提示：有选定窗口的权限高于灵犀"]}
    elif method == "recordStop":
        result = {
            "document": document,
            "warnings": [],
            "suggestions": [
                {"kind": "field", "id": "currency", "title": "每次填写币种", "detail": "推荐从本次指令或附件读取。"},
                {"kind": "verification", "id": "s1", "title": "验证填写币种的结果", "detail": "读取完整资料值。"},
                {"kind": "needsReview", "id": "s2", "title": "核对月度报表缺少结果证据", "detail": "请设置提交后的验证条件。"},
                {"kind": "submit", "id": "s2", "title": "核对月度报表需要确认", "detail": "该步骤可能写入记录。"},
            ],
        }
    elif method == "startRun":
        snapshot = {
            "id": "test-run",
            "skillName": "合成流程",
            "version": 1,
            "status": "review",
            "step": "fields",
            "review": {"fields": [{"id": "amount", "label": "金额", "type": "integer", "reason": "缺失"}]},
        }
        result["run"] = snapshot
    elif method == "continueRun":
        result["run"] = snapshot.copy()
        result["busy"] = True
        if request["decision"] == "fill":
            snapshot.update(status="approval", step="submit", review={
                "target": "合成系统 / 账簿",
                "token": "test-approval-token",
                "fields": [{"id": "amount", "label": "金额", "value": request["values"]["amount"], "type": "integer"}],
            })
        elif request["decision"] == "submit" and request.get("token") == "test-approval-token":
            snapshot.update(status="succeeded", message="已读回合成系统结果", review={})
    elif method == "getRun":
        result["run"] = snapshot
        result["busy"] = False
    reply = {"id": request["id"], "ok": True, "result": result}
    sys.stdout.buffer.write((json.dumps(reply, ensure_ascii=False) + "\n").encode("utf-8"))
    sys.stdout.buffer.flush()
