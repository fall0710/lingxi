import json
import re
import sqlite3
import time
import uuid
from typing import TypedDict

from langgraph.checkpoint.sqlite import SqliteSaver
from langgraph.graph import END, START, StateGraph
from langgraph.types import Command, interrupt
from langsmith import tracing_context

from .contract import require
from .inputs import resolve, value_for_kind


INCOMPLETE_RECEIPT = re.compile(
    r"\b(?:errors?|fail(?:ed|ure)?|duplicate|already exists|invalid|pending|processing|loading|queued|waiting|"
    r"denied|rejected|cancelled|canceled|not saved|not submitted)\b|"
    r"失败|错误|重复|已存在|未保存|未提交|处理中|正在处理|待处理|待审核|不通过|拒绝|取消", re.I,
)


class RunState(TypedDict, total=False):
    run_id: str
    document: dict
    instruction: str
    attachments: list[str]
    values: dict[str, str]
    issues: dict[str, str]
    notices: list[str]
    pc: int
    deferred: list[int]
    completed: dict[str, int]
    recorded: dict[str, list[int | str]]
    buffered: str | None
    mode: str
    failed: dict
    result: dict
    approval: dict
    status: str
    message: str


def dispatch(node, **updates):
    return Command(goto=node, update=updates)


class SkillEngine:
    def __init__(self, store, adapter):
        self.store = store
        self.adapter = adapter
        self.connection = sqlite3.connect(store.path, timeout=8, check_same_thread=False)
        self.connection.execute("PRAGMA synchronous=FULL")
        graph = StateGraph(RunState)
        for node in (self.plan, self.route, self.execute, self.verify, self.review, self.prepare_approval,
                     self.approval, self.submit, self.verify_submit, self.blocked):
            graph.add_node(node.__name__, node, destinations=("route", "execute", "verify", "review", "prepare_approval",
                           "approval", "submit", "verify_submit", "blocked", END))
        graph.add_edge(START, "plan")
        self.graph = graph.compile(checkpointer=SqliteSaver(self.connection))

    def close(self):
        if self.connection:
            self.connection.close()
            self.connection = None

    def config(self, run_id, step_count=500):
        return {"configurable": {"thread_id": run_id}, "recursion_limit": max(396, (step_count + 1) * 12),
                "callbacks": [], "tags": ["lingxi-local"]}

    def sync(self, run_id):
        state = self.graph.get_state(self.config(run_id))
        values = state.values
        if state.interrupts:
            public = state.interrupts[0].value
        elif not state.next and values.get("status"):
            public = {"status": values["status"], "message": values.get("message", ""), "review": {}}
        else:
            return self.store.run(run_id)
        return self.store.snapshot(run_id, **public)

    def start(self, run_id, skill, instruction, attachments):
        document = json.loads(skill["document"])
        with tracing_context(enabled=False):
            self.graph.invoke({"run_id": run_id, "document": document, "instruction": instruction,
                               "attachments": attachments}, self.config(run_id, len(document["steps"])), durability="sync")
        return self.sync(run_id)

    def recover(self, run_id):
        state = self.graph.get_state(self.config(run_id))
        if state.interrupts or not state.next:
            if not state.values:
                return self.store.snapshot(run_id, status="cancelled", message="中断发生在建立运行检查点之前，请重新发起")
            return self.sync(run_id)
        with tracing_context(enabled=False):
            self.graph.invoke(None, self.config(run_id), durability="sync")
        return self.sync(run_id)

    def resume(self, run_id, decision, values=None, token=None):
        config = self.config(run_id)
        snapshot = self.graph.get_state(config)
        require(bool(snapshot.interrupts), "当前运行没有可继续的人工确认")
        waiting = snapshot.interrupts[0].value
        status = waiting["status"]
        choices = {"review": {"fill", "cancel"}, "approval": {"submit", "cancel"},
                   "blocked": {"retry", "foreground", "cancel"}}
        require(decision in choices.get(status, ()), "当前状态不接受此决定")
        if decision == "submit":
            require(token and token == waiting["review"]["token"], "提交确认已过期，请重新核对")
        if decision == "fill":
            require(isinstance(values, dict), "补充输入无效")
            pending = {field["id"] for field in waiting["review"]["fields"]}
            require(set(values) == pending, "请集中补齐待核对项")
            definitions = {field["id"]: field for field in snapshot.values["document"]["fields"]}
            values = {key: value_for_kind(value, definitions[key].get("type", "text")) for key, value in values.items()}
            require(all(value is not None for value in values.values()), "输入数据格式不符")
        with tracing_context(enabled=False):
            self.graph.invoke(Command(resume={"decision": decision, "values": values}), config, durability="sync")
        return self.sync(run_id)

    def plan(self, state: RunState):
        values, issues, notices = resolve(state["document"], state["instruction"], state["attachments"])
        return dispatch("route", instruction="", attachments=[], values=values, issues=issues, notices=notices,
                        pc=0, deferred=[], completed={}, recorded={}, buffered=None, mode="background")

    def current(self, state):
        index = state["deferred"][0] if state["deferred"] and not state["issues"] else state["pc"]
        return state["document"]["steps"][index]

    def route(self, state: RunState):
        steps = state["document"]["steps"]
        pc = state["pc"]
        if len(state["completed"]) + sum(state["completed"].values()) > 1300:
            return dispatch(END, status="blocked", message="Skill 恢复分支超过运行步数上限，请检查循环")
        if pc >= len(steps) and not state["deferred"]:
            return dispatch(END, status="succeeded", message="已完成 Skill 中的全部步骤")
        if state["issues"] and (pc >= len(steps) or state["deferred"] and steps[pc]["action"] != "fill"):
            return dispatch("review")
        step = self.current(state)
        action = step["action"]
        dependencies = {step.get("field")} | {step[key].get("field") for key in ("verify", "when") if key in step}
        if dependencies.intersection(state["issues"]):
            if action == "fill":
                return dispatch("route", deferred=[*state["deferred"], pc], pc=pc + 1)
            return dispatch("review")
        if action == "submit" and state["issues"]:
            return dispatch("review")
        if "when" in step:
            status = self.match(state, step, step["when"])
            if status is None:
                return self.fail(step, "无法读取步骤前置条件", "route")
            if not status:
                return self.advance(state, step)
        self.store.snapshot(state["run_id"], status="running", step=step["id"], review={},
                            message=step.get("label", step["action"]))
        return dispatch("prepare_approval" if action == "submit" else "execute")

    def perform(self, state, step, action, value=None):
        target = state["document"]["targets"][step["target"]]
        try:
            result = self.adapter(target, step, action, value, state["mode"])
        except (OSError, RuntimeError, TimeoutError):
            result = {"status": "unknown" if action not in {"read", "copy", "wait"} else "blocked",
                      "reason": "执行适配器连接中断或超时"}
        if not isinstance(result, dict) or result.get("status") not in {"ok", "blocked", "unknown"}:
            return {"status": "unknown", "reason": "执行适配器响应无效"}
        return result

    def match(self, state, step, condition, *, require_success=False):
        probe = {"target": condition.get("target", step["target"]), "locator": condition["locator"]}
        result = self.perform(state | {"mode": "background"}, probe, "read")
        if result.get("status") != "ok" or not isinstance(result.get("value"), str):
            return None
        expected = state["values"].get(condition["field"]) if "field" in condition else condition["equals"]
        if expected is None:
            return None
        if condition.get("wholeValue"):
            reference = re.compile(rf"(?<![\w./-]){re.escape(expected)}(?![\w./-])")
            return bool(expected and reference.search(result["value"]) and (
                not require_success or not INCOMPLETE_RECEIPT.search(reference.sub("", result["value"]))
            ))
        if condition.get("contains"):
            return expected in result["value"]
        return expected == result["value"]

    def journal(self, state, step):
        return state["run_id"], step["id"], state["completed"].get(step["id"], 0)

    def wait_for_match(self, state, step, condition, *, require_success=False):
        deadline = time.monotonic() + step.get("timeoutMs", 1400) / 1000
        result = self.match(state, step, condition, require_success=require_success)
        while result is not True and time.monotonic() < deadline:
            time.sleep(0.08)
            result = self.match(state, step, condition, require_success=require_success)
        return result is True

    def execute(self, state: RunState):
        step = self.current(state)
        action = step["action"]
        value = state["values"].get(step["field"]) if "field" in step else state["buffered"]
        if action == "paste" and value is None:
            return self.fail(step, "本次运行没有可粘贴的数据，请检查复制步骤或字段规则", "route")
        if action in {"copy", "wait"}:
            return dispatch("verify", result=self.perform(state, step, action, value))
        key = self.journal(state, step)
        prior = self.store.dispatch(*key)
        if prior in {"pending", "sent", "verified"}:
            return dispatch("verify", result={"status": "ok" if prior == "verified" else "unknown"})
        if not self.store.transition_dispatch(*key, prior, "pending"):
            return dispatch("verify", result={"status": "unknown"})
        result = self.perform(state, step, action, value)
        self.store.transition_dispatch(*key, "pending", {"blocked": "not_sent", "ok": "sent", "unknown": "pending"}[result["status"]])
        return dispatch("verify", result=result)

    def verify(self, state: RunState):
        step = self.current(state)
        action = step["action"]
        result = state["result"]
        if result["status"] == "blocked":
            return self.with_recovery(state, step, result.get("reason", "目标状态阻止执行"), "route")
        if action == "copy" and result["status"] == "ok" and isinstance(result.get("value"), str):
            return self.advance(state, step, buffered=result["value"])
        condition = step.get("verify")
        if action in {"fill", "paste"} and condition is None:
            condition = {"locator": step["locator"], "equals": state["values"].get(step["field"]) if "field" in step else state["buffered"]}
        key = self.journal(state, step)
        journal_state = self.store.dispatch(*key)
        if journal_state == "verified" or (self.wait_for_match(state, step, condition) if condition else result["status"] == "ok"):
            if journal_state in {"pending", "sent"}:
                self.store.transition_dispatch(*key, journal_state, "verified")
            recorded = state["recorded"]
            if action in {"fill", "paste"}:
                index = state["document"]["steps"].index(step)
                field_value = state["values"].get(step["field"]) if "field" in step else state["buffered"]
                recorded = recorded | {step["id"]: [index, field_value]}
            return self.advance(state, step, recorded=recorded)
        reason = result.get("reason") or "动作可能已产生效果，当前无法读回确认"
        if journal_state not in {"pending", "sent"}:
            return self.with_recovery(state, step, reason, "route")
        return self.with_recovery(state, step, reason, "verify")

    def advance(self, state, step, **updates):
        completed = state["completed"] | {step["id"]: state["completed"].get(step["id"], 0) + 1}
        if state["deferred"] and not state["issues"]:
            return dispatch("route", completed=completed, deferred=state["deferred"][1:], mode="background", **updates)
        return dispatch("route", completed=completed, pc=state["pc"] + 1, mode="background", **updates)

    def review(self, state: RunState):
        missing = [{"id": field["id"], "label": field["label"], "value": "", "reason": state["issues"][field["id"]]}
                   for field in state["document"]["fields"] if field["id"] in state["issues"]]
        decision = interrupt({"status": "review", "review": {"fields": missing},
                              "message": "请集中补充或核对待定字段。" + " ".join(state["notices"])})
        if decision["decision"] == "cancel":
            return dispatch(END, status="cancelled", message="已取消，保留目标应用中的已填内容")
        return dispatch("route", values=state["values"] | decision["values"], issues={})

    def actual_fields(self, state):
        fields = {field["id"]: field["label"] for field in state["document"]["fields"]}
        actual = []
        entries = {}
        for index, expected in state["recorded"].values():
            item = state["document"]["steps"][index]
            loc = item.get("reviewLocator", item["locator"])
            target = item.get("reviewTarget", item["target"])
            entries[(target, json.dumps(loc, sort_keys=True))] = (item, target, loc, expected)
        for item, target, locator, expected in entries.values():
            probe = {"target": target, "locator": locator}
            view = self.perform(state | {"mode": "background"}, probe, "read")
            if view["status"] != "ok" or not isinstance(view.get("value"), str):
                return None
            if view["value"] != expected:
                # Never turn outside changes into an approval for this run's target data.
                return None
            key = item.get("field", item["id"])
            actual.append({"id": key, "label": fields.get(key, item.get("label", key)), "value": view["value"], "reason": "已从目标读回"})
        return actual

    def prepare_approval(self, state: RunState):
        step = self.current(state)
        if "when" in step and self.match(state, step, step["when"]) is not True:
            return self.fail(step, "提交前置条件已变化，请核对正确的目标和业务状态。", "prepare_approval")
        actual = self.actual_fields(state)
        if actual is None:
            return self.fail(step, "无法核对已填字段，或目标值已变化。请恢复本次填写内容后重试。", "prepare_approval")
        target = state["document"]["targets"][step["target"]]
        location = target.get("url") or " | ".join(part for part in (target.get("title"), target.get("image")) if part)
        return dispatch("approval", approval={"target": location, "fields": actual, "token": uuid.uuid4().hex})

    def approval(self, state: RunState):
        step = self.current(state)
        choice = interrupt({"status": "approval", "step": step["id"], "review": state["approval"],
                            "message": "请核对实际填写结果及提交目标，再确认提交"})
        if choice["decision"] == "cancel":
            return dispatch(END, status="cancelled", message="已取消，保留目标应用中的已填内容")
        return dispatch("submit")

    def submit(self, state: RunState):
        step = self.current(state)
        key = self.journal(state, step)
        prior = self.store.dispatch(*key)
        if prior in {"pending", "sent", "verified"}:
            return dispatch("verify_submit")
        if "when" in step and self.match(state, step, step["when"]) is not True:
            return self.fail(step, "确认后提交前置条件已变化，请恢复正确的目标再核对。", "prepare_approval")
        actual = self.actual_fields(state)
        if actual is None or actual != state["approval"]["fields"]:
            return dispatch("prepare_approval")
        already_exists = self.match(state, step, step["verify"])
        if already_exists is None:
            return self.fail(step, "目前无法检查提交前的记录状态，请恢复后重新核对", "prepare_approval")
        if already_exists:
            return self.with_recovery(state, step, "提交前已存在符合结果条件的记录，已停止提交", "prepare_approval")
        if "when" in step and self.match(state, step, step["when"]) is not True:
            return self.fail(step, "发送前无法再次确认提交前置条件。", "prepare_approval")
        if not self.store.transition_dispatch(*key, prior, "pending"):
            return dispatch("verify_submit")
        result = self.perform(state, step, "keys" if "keys" in step else "click")
        outcome = {"blocked": "not_sent", "ok": "sent", "unknown": "pending"}[result["status"]]
        self.store.transition_dispatch(*key, "pending", outcome)
        if outcome == "not_sent":
            return self.with_recovery(state, step, result.get("reason", "提交动作尚未发出"), "prepare_approval")
        return dispatch("verify_submit")

    def verify_submit(self, state: RunState):
        step = self.current(state)
        key = self.journal(state, step)
        prior = self.store.dispatch(*key)
        if prior == "verified" or self.wait_for_match(state, step, step["verify"], require_success=True):
            if prior != "verified":
                self.store.transition_dispatch(*key, prior, "verified")
            return self.advance(state, step, recorded={})
        return self.fail(step, "上次提交可能已经发出。继续时只核对系统中的记录，避免重复提交。", "verify_submit")

    def with_recovery(self, state, step, reason, resume_node):
        rule = step.get("onBlocked")
        if rule and self.match(state, step, rule["when"]) is True:
            index = next(index for index, item in enumerate(state["document"]["steps"]) if item["id"] == rule["goto"])
            if self.store.dispatch(*self.journal(state, step)) in {None, "not_sent", "verified"}:
                completed = state["completed"] | {step["id"]: state["completed"].get(step["id"], 0) + 1}
                return dispatch("route", pc=index, completed=completed, deferred=[], mode="background")
        return self.fail(step, reason, resume_node)

    def fail(self, step, reason, resume_node):
        return dispatch("blocked", failed={"step": step["id"], "reason": reason, "resume": resume_node})

    def blocked(self, state: RunState):
        issue = state["failed"]
        decision = interrupt({"status": "blocked", "step": issue["step"], "review": {}, "message": issue["reason"]})
        if decision["decision"] == "cancel":
            return dispatch(END, status="cancelled", message="已取消，保留已核对的进度与目标内容")
        mode = "foreground" if decision["decision"] == "foreground" else "background"
        return dispatch(issue["resume"], mode=mode)
