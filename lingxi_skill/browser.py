"""Playwright-based actions scoped to Lingxi's dedicated Chromium profile."""

from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
from queue import Empty, Queue
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit, urlunsplit
from urllib.request import ProxyHandler, build_opener


MAX_EVENTS = 4000
GENERIC_RESULTS = frozenset((
    "已保存", "保存成功", "已提交", "提交成功", "已登记", "登记成功", "已完成", "操作成功",
    "Saved", "Submitted", "Completed", "Success", "Record saved",
))
LOCAL_CDP = re.compile(r"/devtools/browser/[0-9a-f-]+")
SUPPORTED_ACTIONS = frozenset(("click", "hover", "keys", "fill", "paste", "copy", "read", "wait", "scroll", "drag"))
NAMED_KEYS = frozenset((
    "Enter", "Tab", "Escape", "Backspace", "Delete", "Insert", "Home", "End",
    "PageUp", "PageDown", "ArrowLeft", "ArrowRight", "ArrowDown", "ArrowUp", "Space",
))
PASSWORD_TYPES = ("password", "file", "hidden")
REDACTED_AUTOCOMPLETE = ("current-password", "new-password", "one-time-code")
RUNTIME_ENV = frozenset((
    "APPDATA", "COMSPEC", "DISPLAY", "HOME", "HOMEDRIVE", "HOMEPATH", "LANG",
    "LOCALAPPDATA", "PATH", "PATHEXT", "PLAYWRIGHT_BROWSERS_PATH", "PROGRAMDATA",
    "PROGRAMFILES", "PROGRAMFILES(X86)", "PUBLIC", "SYSTEMDRIVE", "SYSTEMROOT", "TEMP",
    "TMP", "TMPDIR", "USERNAME", "USERPROFILE", "WAYLAND_DISPLAY", "WINDIR",
    "XDG_RUNTIME_DIR", "LINGXI_BROWSER_EXECUTABLE",
))


def _route(url, include_query=False):
    if not isinstance(url, str):
        raise ValueError("浏览器目标需要 HTTP 或 HTTPS 地址")
    parts = urlsplit(url)
    if parts.scheme not in ("http", "https") or not parts.hostname or parts.username is not None:
        raise ValueError("浏览器目标需要不含登录凭据的 HTTP 或 HTTPS 地址")
    host = parts.hostname.lower()
    if ":" in host:
        host = "[" + host + "]"
    if parts.port and (parts.scheme, parts.port) not in (("http", 80), ("https", 443)):
        host += f":{parts.port}"
    fragment = parts.fragment.partition("?")[0] if parts.fragment.startswith(("/", "!/")) else ""
    return urlunsplit((parts.scheme, host, parts.path or "/", parts.query if include_query else "", fragment))


def _profile_endpoint(profile):
    try:
        lines = (profile / "DevToolsActivePort").read_text(encoding="utf-8").splitlines()
        port_text, endpoint = lines[:2]
        port = int(port_text)
        if not 1 <= port <= 65535 or not LOCAL_CDP.fullmatch(endpoint):
            return None
        url = f"http://127.0.0.1:{port}/json/version"
        with build_opener(ProxyHandler({})).open(url, timeout=0.35) as response:
            details = json.load(response)
        socket = urlsplit(details["webSocketDebuggerUrl"])
        if socket.hostname not in ("127.0.0.1", "localhost") or socket.port != port or socket.path != endpoint:
            return None
        return f"ws://127.0.0.1:{port}{endpoint}"
    except (OSError, ValueError, KeyError, TypeError):
        return None


def _chromium_executable(playwright):
    configured = os.environ.get("LINGXI_BROWSER_EXECUTABLE")
    if configured:
        path = Path(configured)
        if not path.is_file():
            raise BrowserUnavailable("LINGXI_BROWSER_EXECUTABLE 指向的文件不存在")
        return str(path)
    candidates = [playwright.chromium.executable_path]
    if os.name == "nt":
        for variable in ("ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"):
            directory = os.environ.get(variable)
            if directory:
                candidates.extend(str(Path(directory) / name) for name in (
                    "Microsoft/Edge/Application/msedge.exe",
                    "Google/Chrome/Application/chrome.exe",
                ))
    candidates.extend(shutil.which(name) for name in ("chromium", "google-chrome", "microsoft-edge"))
    for candidate in candidates:
        if candidate and Path(candidate).is_file():
            return candidate
    raise BrowserUnavailable("未找到 Chromium、Edge 或 Chrome")


def _reply(status, reason=None, **data):
    return {"status": status, **({"reason": reason} if reason else {}), **data}


def _browser_environment():
    environment = {name: value for name, value in os.environ.items() if name.upper() in RUNTIME_ENV}
    environment.update(PYTHONUTF8="1", PYTHONIOENCODING="utf-8", PYTHONUNBUFFERED="1")
    return environment


def _locator_selectors(spec):
    if not isinstance(spec, dict):
        raise ValueError("浏览器步骤缺少定位器")
    selectors = spec.get("selectors", [spec["selector"]] if "selector" in spec else [])
    if not isinstance(selectors, list) or not 1 <= len(selectors) <= 8:
        raise ValueError("浏览器 CSS 定位器无效")
    if any(not isinstance(css, str) or not css.strip() or len(css) > 1536 or ">>" in css for css in selectors):
        raise ValueError("浏览器 CSS 定位器无效")
    return selectors


def _locator_object(locator):
    return {"selector": locator} if isinstance(locator, str) else locator


def _key_sequence(keys):
    if not isinstance(keys, str) or not keys or len(keys) > 64:
        raise ValueError("浏览器键盘步骤缺少有效按键")
    parts = keys.split("+")
    modifiers = ("Alt", "Control", "Meta", "Shift")
    if len(set(parts)) != len(parts) or any(part not in modifiers for part in parts[:-1]):
        raise ValueError("浏览器键盘修饰键无效")
    last = parts[-1]
    if last in NAMED_KEYS or re.fullmatch(r"F(?:[1-9]|1[0-2])", last):
        return keys
    if not parts[:-1] or not re.fullmatch(r"[a-zA-Z0-9]", last):
        raise ValueError("文本输入应通过 Skill 字段提供")
    if ("Control" in parts or "Meta" in parts) and last.lower() in ("c", "v", "x"):
        raise ValueError("跨应用复制和粘贴需要使用 Skill 传递值")
    return keys


_ELEMENT_METADATA = r"""element => {
    const clean = value => (value || "").trim().replace(/\s+/g, " ").slice(0, 100);
    const labelled = (element.getAttribute("aria-labelledby") || "").split(/\s+/)
        .map(id => element.getRootNode().getElementById(id)?.textContent || "").filter(Boolean);
    const labels = Array.from(element.labels || [], label => label.textContent);
    const tag = element.localName;
    const type = clean(element.getAttribute("type"));
    const role = clean(element.getAttribute("role"));
    const intrinsic = tag === "button" || tag === "a" ||
        /^(?:button|menuitem|option|tab|treeitem|radio|checkbox|switch|menuitemradio|menuitemcheckbox)$/.test(role);
    const label = clean(element.getAttribute("aria-label") || labelled.join(" ") || labels.join(" ") ||
        element.getAttribute("placeholder") || element.getAttribute("title") ||
        (intrinsic ? element.textContent : "") || element.getAttribute("name") || element.id || "");
    const hasSelection = (SELECTION_STATE)(element) !== null;
    const namedWrite = !hasSelection &&
        (tag === "button" || role === "button" || role === "menuitem" || tag === "a") &&
        (/\b(?:submit|save|send|approve|confirm|publish|post|delete)\b/i.test(label) || /提交|保存|发送|审批|确认|过账|入账|发布|删除/.test(label));
    return {tag, type, role, label, namedWrite, hasSelection, name: clean(element.getAttribute("name")), id: clean(element.id),
        inputType: tag === "input" ? element.type : "",
        autocomplete: element.getAttribute("autocomplete") || "",
        contentEditable: element.isContentEditable === true,
        formSubmit: !!element.form && element.type === "submit",
        implicitSubmit: tag === "input" && !!element.form};
}"""

_READ_ELEMENT = r"""(element, readMode) => {
    if (element.localName === "input" && element.type === "checkbox") return element.checked ? "true" : "false";
    if (element.localName === "select" && readMode === "label") return element.selectedOptions[0]?.label.trim() || "";
    if ("value" in element) return String(element.value);
    return element.innerText ?? element.textContent ?? "";
}"""

_READ_SELECTION = r"""element => {
    if (element === element.getRootNode().activeElement && Number.isInteger(element.selectionStart) &&
        element.selectionEnd > element.selectionStart)
        return element.value.slice(element.selectionStart, element.selectionEnd);
    const selection = element.ownerDocument.getSelection();
    if (selection?.rangeCount && !selection.isCollapsed && element.contains(selection.anchorNode) &&
        element.contains(selection.focusNode)) return selection.toString();
    return null;
}"""

_SELECTION_STATE = r"""element => {
    if (element.localName === "input" && ["checkbox", "radio"].includes(element.type)) {
        if (element.indeterminate) return null;
        return element.checked ? "selected" : "unselected";
    }
    const role = (element.getAttribute("role") || "").trim().split(/\s+/)[0].toLowerCase();
    const selected = /^(?:option|tab|treeitem|row|gridcell)$/.test(role);
    const checked = /^(?:option|treeitem|radio|checkbox|switch|menuitemradio|menuitemcheckbox)$/.test(role);
    const states = [selected ? element.getAttribute("aria-selected") : null,
        checked ? element.getAttribute("aria-checked") : null].filter(value => value !== null);
    if (!states.length || states.some(value => value !== states[0]) || !["true", "false"].includes(states[0])) return null;
    return states[0] === "true" ? "selected" : "unselected";
}"""

_ELEMENT_METADATA = _ELEMENT_METADATA.replace("SELECTION_STATE", _SELECTION_STATE)

_RECORD_SELECTION = r"""const selectionRecorder = (() => {
    let pointer, pending;
    const read = SELECTION_STATE;
    const route = () => [window.top.location.href, location.href].join("\n");
    const nonce = Array.from(crypto.getRandomValues(new Uint32Array(3))).join("-");
    let counter = 0;
    function finish() {
        if (!pending) return;
        clearTimeout(pending.sample);
        clearTimeout(pending.timer);
        pending.done();
        pending = null;
    }
    function press(element) {
        const before = read(element);
        pointer = before === null ? null : {element, before, route: route(), time: performance.now()};
    }
    function observe(element, event) {
        if (event.action !== "hover") finish();
        if (event.action !== "click" || event.submitCandidate || event.locator.button || event.locator.clickCount) return;
        const origin = pointer;
        pointer = null;
        if (origin?.element !== element || origin.route !== route() || performance.now() - origin.time > 1000) return;
        const observationId = nonce + "-" + (++counter);
        event.observationId = observationId;
        let done;
        const wait = new Promise(resolve => { done = resolve; });
        let sampled;
        const sample = setTimeout(() => { sampled = read(element); }, 105);
        const timer = setTimeout(() => {
            try {
                const state = read(element);
                const bounds = element.getBoundingClientRect();
                if (element.isConnected && bounds.width > 0 && bounds.height > 0 && origin.route === route() &&
                    (!element.checkVisibility || element.checkVisibility({checkOpacity: true, checkVisibilityCSS: true})) &&
                    state && state === sampled && state !== origin.before) {
                    const locator = {...event.locator, readMode: "selectionState"};
                    deliver({observationId, selectionEvidence: {locator, state}});
                }
            } finally {
                finish();
            }
        }, 240);
        pending = {sample, timer, wait, done};
    }
    addEventListener("pagehide", finish);
    window.navigation?.addEventListener("navigate", finish);
    return {press, observe, wait: () => pending?.wait};
})();"""

_RECORD_RESULT = r"""const resultRecorder = (() => {
    const generic = new Set(genericResults);
    const resultControls = 'output,[role="status"],[role="alert"],[role="log"],[aria-live="polite"],[aria-live="assertive"],[data-result],[data-receipt]';
    const sensitive = /\b(?:name|e-?mail|phone|mobile|telephone|bank|account|card|passport|password|citizen|security|verification|access|salary|address)\b|姓名|邮箱|电话|地址|薪资|身份证|手机号|银行卡|账号|帐户|证件|口令|密码|验证码/i;
    const sensitiveType = /^(?:email|tel|password|hidden|file)$/i;
    const sensitiveCompletion = /\b(?:username|name|email|tel|address-line[123]|street-address|cc-[\w-]+|one-time-code|new-password|current-password)\b/i;
    const sensitiveValue = /^(?:sk-[a-z0-9_-]{12,}|[\w.+-]+@[\w.-]+\.[a-z]{2,}|\+[\d ()-]{8,})$/i;
    const incomplete = /\b(?:errors?|fail(?:ed|ure)?|duplicate|already exists|invalid|pending|processing|loading|queued|waiting|denied|rejected|cancelled|canceled|not saved|not submitted)\b|失败|错误|重复|已存在|未保存|未提交|正在处理|处理中|待处理|待审核|不通过|拒绝|取消/i;
    const opaque = value => /^[\p{L}\p{N}][\p{L}\p{N}_./-]{2,79}$/u.test(value) && /[\p{N}_./-]/u.test(value);
    const continuation = /[\p{L}\p{N}_./-]/u;
    const nonce = Array.from(crypto.getRandomValues(new Uint32Array(3))).join("-");
    const read = READ_ELEMENT;
    let operation, sequence = 0;
    const inputs = new Map();
    const address = () => [window.top.location.href, location.href].join("\n");

    function visible(element) {
        if (element.closest('[aria-hidden="true"]') || !element.isConnected) return false;
        if (element.checkVisibility && !element.checkVisibility({checkOpacity: true, checkVisibilityCSS: true}))
            return false;
        const bounds = element.getBoundingClientRect();
        return bounds.width > 0 && bounds.height > 0;
    }

    function readResults(root, frames) {
        const found = root.querySelectorAll(resultControls);
        if (found.length > 48) return null;
        const snapshot = new Map();
        for (const element of found) {
            if (!visible(element)) continue;
            const value = read(element);
            const locator = locatorFor(element, true);
            if (!locator || typeof value !== "string" || value.length > 4096) return null;
            if (frames.length) locator.frames = frames;
            const {tag, role} = metadata(element);
            locator.fingerprint = {tag, ...(["status", "alert", "log"].includes(role) && {role})};
            const segments = locator.selectors || [locator.selector];
            segments[segments.length - 1] += `:is(${resultControls})`;
            if (locator.selector) locator.selector = segments[0];
            const reference = JSON.stringify(locator);
            if (snapshot.has(reference)) return null;
            snapshot.set(reference, {element, locator, value});
        }
        return snapshot;
    }

    function matchesToken(text, value) {
        let offset = text.indexOf(value);
        while (offset !== -1) {
            const left = [...text.slice(0, offset)].at(-1) || "";
            const right = String.fromCodePoint(text.codePointAt(offset + value.length) ?? 0);
            if (!continuation.test(left) && !continuation.test(right)) return true;
            offset = text.indexOf(value, offset + 1);
        }
        return false;
    }

    function evidence(pending) {
        if (address() !== pending.route) return null;
        const after = readResults(pending.root, pending.frames);
        if (!after || after.size !== pending.before.size ||
            [...after].some(([key, result]) => pending.before.get(key)?.element !== result.element)) return null;
        const changes = [...after].filter(([key, result]) => pending.before.get(key).value !== result.value);
        if (changes.length !== 1) return null;
        const [key, {locator, value}] = changes[0];
        if (incomplete.test(value)) return null;
        if (pending.hintOnly) return {kind: "changed", locator};
        const previously = pending.before.get(key).value;
        const echoes = (text, input) => text === input || opaque(input) && matchesToken(text, input);
        const fields = pending.fields.filter(({value: input}) => echoes(value, input));
        if (fields.some(({value: input}) => echoes(previously, input))) return null;
        if (fields.length === 1 && !generic.has(value)) {
            const field = fields[0];
            return {kind: "field", locator, fieldLocator: field.locator, contains: value !== field.value};
        }
        if (!fields.length && generic.has(value)) return {kind: "status", locator, text: value};
        return {kind: "changed", locator};
    }

    function finish(collect) {
        if (!operation) return;
        const pending = operation;
        operation = null;
        clearTimeout(pending.timer);
        try {
            const resultEvidence = collect && evidence(pending);
            if (resultEvidence) deliver({observationId: pending.id, resultEvidence});
        } catch (_) {
            // A result probe is optional, and cannot interrupt the recording.
        } finally {
            pending.done();
        }
    }

    function observe(element, info, event, frames) {
        if (event.action !== "hover") finish(false);
        if (event.action === "fill" && (inputs.has(element) || inputs.size < 200) &&
            !sensitiveType.test(info.inputType) && !sensitive.test(info.label) && !sensitiveCompletion.test(info.autocomplete)) {
            inputs.set(element, {locator: event.locator, route: address()});
        } else if (event.action === "paste") {
            inputs.delete(element);
        }
        const hintOnly = !event.submitCandidate && event.action === "click" && !info.hasSelection &&
            (info.tag === "button" || info.role === "button" || info.inputType === "button");
        if ((!event.submitCandidate && !hintOnly) || event.locator.button || event.locator.clickCount) return;
        const route = address();
        const root = element.getRootNode();
        const before = readResults(root, frames);
        if (!before?.size) return;
        const fields = [];
        if (!hintOnly) {
            for (const [input, prior] of inputs) {
                if (prior.route !== route || !input.isConnected || input.getRootNode() !== root ||
                    input.form && element.form && input.form !== element.form) continue;
                const value = read(input, prior.locator.readMode).trim();
                if (value.length >= 3 && value.length <= 160 && !sensitiveValue.test(value)) {
                    fields.push({locator: prior.locator, value});
                }
            }
        }
        const id = nonce + "-" + (++sequence);
        let done;
        const wait = new Promise(resolve => { done = resolve; });
        operation = {id, route, root, frames, before, fields, hintOnly, wait, done,
            timer: setTimeout(() => finish(true), 650)};
        event.observationId = id;
    }

    addEventListener("pagehide", () => finish(false));
    window.navigation?.addEventListener("navigate", () => finish(false));
    return {observe, wait: () => operation?.wait};
})();"""

_RECORDER = r"""({binding, genericResults}) => {
    if (window.__lingxiRecording) return;
    const emit = window[binding];
    let recording = true;
    const deliver = event => emit(JSON.stringify(event));
    const metadata = ELEMENT_METADATA;
    RECORD_RESULT
    RECORD_SELECTION
    window.__lingxiRecording = async () => {
        publishPendingLabel();
        recording = false;
        await Promise.all([resultRecorder.wait(), selectionRecorder.wait()]);
    };
    const fingerprintFor = info => {
        const fingerprint = {};
        for (const name of ["tag", "type", "role", "name", "id"]) {
            if (info[name]) fingerprint[name] = info[name];
        }
        if (info.label && (info.formSubmit || ["a", "button", "input", "textarea", "select"].includes(info.tag))) {
            fingerprint.label = info.label;
        }
        return fingerprint;
    };
    const declaredLabels = element => {
        const names = [element.getAttribute("aria-label")];
        for (const label of Array.from(element.labels || [])) {
            if (label.htmlFor && label.control === element &&
                !label.querySelector('input,select,textarea,output,[aria-live],[role="status"],[contenteditable]')) {
                names.push(label.textContent);
            }
        }
        const seen = new Set();
        return names.map(value => (value || "").trim().replace(/\s+/g, " ")).filter(label => {
            const key = label.normalize("NFKC").toLowerCase();
            if (!label || label.length > 100 || seen.has(key)) return false;
            seen.add(key);
            return true;
        }).slice(0, 4);
    };
    const send = (element, action, extra = {}) => {
        const info = metadata(element);
        if (["password", "file", "hidden"].includes(info.inputType) ||
            /\b(?:current-password|new-password|one-time-code)\b/i.test(info.autocomplete)) return;
        const locator = locatorFor(element);
        if (!locator) return;
        if (!recording) return;
        let targetUrl, frames = [], resultFrames = [];
        try {
            targetUrl = window.top.location.href;
            let current = window;
            while (current !== window.top) {
                const owner = current.frameElement;
                const selector = owner && locatorFor(owner);
                if (!selector) return;
                frames.unshift({...selector, url: current.location.href});
                const resultSelector = locatorFor(owner, true);
                resultFrames.unshift(resultSelector && {...resultSelector, url: current.location.href});
                current = current.parent;
            }
        } catch (_) { return; }
        if (frames.length) locator.frames = frames;
        Object.assign(locator, extra.locator || {});
        locator.fingerprint = fingerprintFor(info);
        const event = {eventTime: extra.eventTime ?? Date.now(), targetUrl, action, locator, label: info.label,
            submitCandidate: (info.formSubmit || info.namedWrite) && action === "click"};
        if (action === "fill" || action === "paste") {
            event.fieldType = ({date:"date", number:"number", email:"email", tel:"tel", checkbox:"boolean"})[info.inputType] || "text";
            if (info.tag === "select") locator.readMode = "label";
            const labels = declaredLabels(element);
            if (labels.length > 1) event.fieldLabels = labels;
            const legend = element.closest("fieldset")?.querySelector(":scope > legend");
            if (legend && !legend.querySelector('input,select,textarea,output,[aria-live],[role="status"],[contenteditable]')) {
                const context = legend.textContent.trim().replace(/\s+/g, " ");
                if (context && context.length <= 100) event.fieldContext = context;
            }
        }
        if (extra.keys) event.keys = extra.keys;
        if (extra.submitCandidate) event.submitCandidate = true;
        if (extra.delta) event.delta = extra.delta;
        if (extra.end) {
            const end = locatorFor(extra.end);
            const endInfo = metadata(extra.end);
            if (!end || ["password", "file", "hidden"].includes(endInfo.inputType)) return;
            event.endLocator = {...end, ...extra.endPoint, fingerprint: fingerprintFor(endInfo)};
            if (frames.length) event.endLocator.frames = frames;
        }
        if (resultFrames.every(Boolean)) {
            try { resultRecorder.observe(element, info, event, resultFrames); } catch (_) {}
        }
        try { selectionRecorder.observe(element, event); } catch (_) {}
        deliver(event);
    };
    const segmentFor = (element, root, structural) => {
        const tag = element.localName;
        const candidates = [];
        if (!structural) {
            if (element.id) candidates.push("#" + CSS.escape(element.id));
            for (const attribute of ["data-testid", "data-test", "data-qa", "name", "aria-label"]) {
                const value = element.getAttribute(attribute);
                if (value) candidates.push(tag + "[" + attribute + "=" + CSS.escape(value) + "]");
            }
            for (const selector of candidates) {
                try { if (root.querySelectorAll(selector).length === 1) return selector; } catch (_) {}
            }
        }
        const path = [];
        let current = element;
        while (current && path.length < 20) {
            const siblings = Array.from(current.parentNode?.children || [])
                .filter(sibling => sibling.localName === current.localName);
            path.unshift(current.localName + ":nth-of-type(" + (siblings.indexOf(current) + 1) + ")");
            if (current.parentNode === root) return path.join(" > ");
            current = current.parentElement;
        }
        return null;
    };
    const locatorFor = (original, structural = false) => {
        const selectors = [];
        let element = original;
        while (element && selectors.length < 8) {
            const root = element.getRootNode();
            const segment = segmentFor(element, root, structural);
            if (!segment) return null;
            selectors.unshift(segment);
            if (!root.host) return selectors.length === 1 ? {selector: selectors[0]} : {selectors};
            element = root.host;
        }
        return null;
    };
    const interactive = "input, textarea, select, button, a[href], summary, canvas, [role], [contenteditable], [tabindex]";
    const rawTarget = event => event.composedPath().find(node => node?.nodeType === 1);
    const operationTarget = event => {
        const node = rawTarget(event);
        return node?.closest(interactive) || node;
    };
    const labelToggle = (event, target) => {
        if (target.matches("input,select,textarea,button,a[href],[contenteditable]")) return null;
        const control = rawTarget(event)?.closest("label")?.control;
        return control?.matches('input[type="checkbox"],input[type="radio"]') ? control : null;
    };
    const trusted = callback => event => {
        if (!event.isTrusted || !recording) return;
        callback(event);
    };
    const coordinates = (target, event) => {
        const bounds = target.getBoundingClientRect();
        if (bounds.width <= 0 || bounds.height <= 0) return {};
        const clip = number => Math.max(0, Math.min(1, number));
        return {relative: [clip((event.clientX - bounds.left) / bounds.width),
            clip((event.clientY - bounds.top) / bounds.height)]};
    };
    let hover = null, timer = null, pasteTarget = null, press = null, pendingLabel = null;
    let lastDrag = 0;
    const cancelHover = () => {
        clearTimeout(timer);
        hover = null;
    };
    addEventListener("pointerover", trusted(event => {
        const target = operationTarget(event);
        if (!target || hover === target) return;
        cancelHover();
        hover = target;
        timer = setTimeout(() => send(target, "hover"), 300);
    }), true);
    addEventListener("pointerout", trusted(event => {
        if (hover && !hover.contains(event.relatedTarget)) cancelHover();
    }), true);
    function publishPendingLabel() {
        if (!pendingLabel) return;
        const label = pendingLabel;
        pendingLabel = null;
        clearTimeout(label.timer);
        send(label.target, "click", {locator: label.locator, eventTime: label.eventTime});
    }
    function click(event) {
        const target = operationTarget(event);
        if (!target || event.timeStamp - lastDrag < 80 && lastDrag !== 0) return;
        cancelHover();
        if (pendingLabel && target === pendingLabel.control && event.button === 0 && event.detail === 0) {
            clearTimeout(pendingLabel.timer);
            pendingLabel = null;
        } else {
            publishPendingLabel();
        }
        const locator = {};
        if (event.button === 1) locator.button = "middle";
        if (event.button === 2) locator.button = "right";
        if (event.button === 0 && [2, 3].includes(event.detail)) locator.clickCount = event.detail;
        if (target.localName === "canvas") Object.assign(locator, coordinates(target, event));
        const toggle = event.button === 0 && labelToggle(event, target);
        if (toggle) {
            pendingLabel = {target, control: toggle, locator, eventTime: Date.now(),
                timer: setTimeout(publishPendingLabel, 0)};
            return;
        }
        send(target, "click", {locator});
    }
    addEventListener("click", trusted(click), true);
    addEventListener("auxclick", trusted(click), true);
    addEventListener("wheel", trusted(event => {
        if (event.ctrlKey || event.metaKey) return;
        let target = rawTarget(event);
        while (target && target !== document.documentElement) {
            const style = getComputedStyle(target);
            const scrollsDown = event.deltaY && target.scrollHeight > target.clientHeight &&
                /auto|scroll/.test(style.overflowY);
            const scrollsAcross = event.deltaX && target.scrollWidth > target.clientWidth &&
                /auto|scroll/.test(style.overflowX);
            if (scrollsDown || scrollsAcross) break;
            target = target.parentElement || target.getRootNode().host;
        }
        target = target || document.scrollingElement;
        if (!target) return;
        const vertical = event.deltaMode === 2 ? innerHeight : event.deltaMode === 1 ? 16 : 1;
        const horizontal = event.deltaMode === 2 ? innerWidth : event.deltaMode === 1 ? 16 : 1;
        const clip = number => Math.max(-10000, Math.min(10000, Math.round(number)));
        send(target, "scroll", {delta: {dx: clip(event.deltaX * horizontal), dy: clip(event.deltaY * vertical)}});
    }), {capture: true, passive: true});
    addEventListener("pointerdown", trusted(event => {
        const target = operationTarget(event);
        if (target && event.button === 0 && event.isPrimary) {
            try { selectionRecorder.press(labelToggle(event, target) || target); } catch (_) {}
        }
        if (target && event.button === 0 && event.pointerType === "mouse") {
            press = {target, event, pointer: event.pointerId, point: coordinates(target, event)};
        }
    }), true);
    addEventListener("pointercancel", trusted(() => { press = null; }), true);
    addEventListener("pointerup", trusted(event => {
        const previous = press;
        press = null;
        if (!previous || previous.pointer !== event.pointerId ||
            Math.hypot(event.clientX - previous.event.clientX, event.clientY - previous.event.clientY) < 12) return;
        let hit = document.elementFromPoint(event.clientX, event.clientY);
        while (hit?.shadowRoot && hit.shadowRoot.elementFromPoint) {
            const inner = hit.shadowRoot.elementFromPoint(event.clientX, event.clientY);
            if (!inner || inner === hit) break;
            hit = inner;
        }
        if (!hit) return;
        const end = hit.closest(interactive) || hit;
        cancelHover();
        lastDrag = event.timeStamp;
        send(previous.target, "drag", {locator: previous.point, end, endPoint: coordinates(end, event)});
    }), true);
    addEventListener("submit", trusted(event => {
        if (!event.submitter && event.target?.localName === "form")
            send(event.target, "click", {locator: {submitForm: true}, submitCandidate: true});
    }), true);
    addEventListener("input", trusted(event => {
        const target = operationTarget(event);
        if (target && target !== pasteTarget && (target.isContentEditable ||
            ["input", "textarea", "select"].includes(target.localName)) &&
            !["checkbox", "radio", "button", "submit"].includes(target.type)) {
            send(target, "fill");
        }
    }), true);
    addEventListener("copy", trusted(event => {
        let element = operationTarget(event);
        if (!element) return;
        let partial = typeof element.value === "string" && Number.isInteger(element.selectionStart) &&
            element.selectionEnd > element.selectionStart &&
            (element.selectionStart > 0 || element.selectionEnd < element.value.length);
        const selection = document.getSelection();
        if (selection?.rangeCount && !selection.isCollapsed) {
            const owner = selection.getRangeAt(0).commonAncestorContainer;
            element = owner.nodeType === 1 ? owner : owner.parentElement;
            if (!element) return;
            partial = selection.toString().length < (element.textContent || "").length;
        }
        send(element, "copy", partial ? {locator: {selectionOnly: true}} : {});
    }), true);
    addEventListener("paste", trusted(event => {
        const element = operationTarget(event);
        if (!element) return;
        pasteTarget = element;
        send(element, "paste");
        setTimeout(() => { pasteTarget = null; }, 0);
    }), true);
    const named = new Set(["Enter", "Tab", "Escape", "Backspace", "Delete", "Insert", "Home", "End",
        "PageUp", "PageDown", "ArrowLeft", "ArrowRight", "ArrowDown", "ArrowUp"]);
    addEventListener("keydown", trusted(event => {
        if (event.isComposing || event.repeat) return;
        const target = operationTarget(event);
        if (!target) return;
        const keyboardCombo = event.ctrlKey || event.metaKey || event.altKey;
        let pressed = event.key === " " ? "Space" : event.key;
        if ((event.ctrlKey || event.metaKey) && /^[cvx]$/i.test(pressed)) return;
        if (keyboardCombo && /^[a-zA-Z0-9]$/.test(pressed)) pressed = pressed.toLowerCase();
        else if (!named.has(pressed) && !/^F(?:[1-9]|1[0-2])$/.test(pressed)) return;
        const text = target.isContentEditable || target.localName === "textarea" ||
            target.localName === "input" && !["checkbox", "radio", "button", "submit"].includes(target.type);
        if (!keyboardCombo && target.localName === "select" &&
            /^(?:Arrow(?:Left|Right|Up|Down)|Home|End|PageUp|PageDown)$/.test(pressed)) return;
        if (text && !keyboardCombo && (["Backspace", "Delete"].includes(pressed) ||
            pressed === "Enter" && (target.isContentEditable || target.localName === "textarea"))) return;
        const keys = [event.ctrlKey && "Control", event.altKey && "Alt", event.metaKey && "Meta",
            event.shiftKey && "Shift", pressed].filter(Boolean).join("+");
        const info = metadata(target);
        send(target, "keys", {keys, submitCandidate: pressed === "Enter" && (info.formSubmit || info.implicitSubmit) ||
            (pressed === "Enter" || pressed === "Space") && info.namedWrite});
    }), true);
}""".replace("ELEMENT_METADATA", "(" + _ELEMENT_METADATA + ")").replace(
    "RECORD_RESULT", _RECORD_RESULT.replace("READ_ELEMENT", "(" + _READ_ELEMENT + ")")
).replace("RECORD_SELECTION", _RECORD_SELECTION.replace("SELECTION_STATE", "(" + _SELECTION_STATE + ")"))


class BrowserUnavailable(RuntimeError):
    """The selected managed browser could not be opened or connected."""


class _BrowserRuntime:
    """Owns Playwright on one thread and keeps the browser process separately alive."""

    def __init__(self, profile_dir=None, *, headless=False):
        self._temporary = profile_dir is None
        self.profile_dir = Path(profile_dir or tempfile.mkdtemp(prefix="lingxi-browser-")).resolve()
        self._headless = headless
        self._lock = threading.RLock()
        self._executor = None
        self._driver = None
        self._browser = None
        self._context = None
        self._primary = None
        self._process = None
        self._recording = False
        self._events = []
        self._evidence = {}
        self.recording_warnings = []
        self._record_session = None
        self._record_script = None
        self._record_contexts = set()

    def _call(self, operation, *args):
        with self._lock:
            if self._executor is None:
                self._executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="lingxi-browser")
            return self._executor.submit(operation, *args).result()

    def _connect(self):
        if self._browser is not None and self._browser.is_connected():
            return
        if self._driver is not None:
            self._driver.stop()
            self._driver = None
        try:
            from playwright.sync_api import sync_playwright
        except ImportError as error:
            raise BrowserUnavailable("Python 环境缺少 Playwright") from error
        self._driver = sync_playwright().start()
        try:
            endpoint = _profile_endpoint(self.profile_dir)
            if not endpoint:
                self._launch()
                deadline = time.monotonic() + 12
                while time.monotonic() < deadline and not endpoint:
                    endpoint = _profile_endpoint(self.profile_dir)
                    if not endpoint:
                        time.sleep(0.05)
            if not endpoint:
                raise BrowserUnavailable("独立浏览器未开放本机连接")
            self._browser = self._driver.chromium.connect_over_cdp(endpoint, timeout=6000)
            if len(self._browser.contexts) != 1:
                raise BrowserUnavailable("独立浏览器配置目录不可用")
            self._context = self._browser.contexts[0]
            self._primary = None
        except BaseException:
            self._driver.stop()
            self._driver = self._browser = self._context = self._primary = None
            raise

    def _launch(self):
        browser = _chromium_executable(self._driver)
        self.profile_dir.mkdir(parents=True, exist_ok=True)
        arguments = [
            browser, f"--user-data-dir={self.profile_dir}", "--remote-debugging-port=0",
            "--remote-debugging-address=127.0.0.1", "--disable-sync", "--no-first-run",
            "--disable-default-apps", "--no-default-browser-check", "--disable-background-networking",
            "--disable-background-timer-throttling", "--disable-renderer-backgrounding",
            "--disable-backgrounding-occluded-windows",
            "--disable-features=EdgeFirstRunExperience",
        ]
        if self._headless:
            arguments.extend(("--headless=new", "--disable-gpu"))
        arguments.append("about:blank")
        settings = {"creationflags": subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP}
        if os.name != "nt":
            settings = {"start_new_session": True}
        self._process = subprocess.Popen(
            arguments, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env=_browser_environment(), **settings
        )

    def _open(self, url):
        _route(url)
        if self._recording:
            raise BrowserUnavailable("请先结束录制，再打开其他网页")
        self._connect()
        if self._primary is None or self._primary.is_closed():
            pages = self._context.pages
            existing = [page for page in pages if page.url == url]
            blank = [page for page in pages if page.url == "about:blank"]
            self._primary = (existing or blank or [None])[0] or self._context.new_page()
        self._primary.goto(url, wait_until="domcontentloaded", timeout=12000)
        return {"url": self._primary.url}

    def open(self, url):
        """Open an explicitly selected URL in the dedicated browser."""
        try:
            return self._call(self._open, url)
        except (ValueError, BrowserUnavailable):
            raise
        except Exception:
            raise BrowserUnavailable("无法打开目标页面，请检查地址、网络和独立浏览器") from None

    def _capture(self, context, event):
        if not self._recording or not isinstance(event, dict):
            return
        for channel in ("resultEvidence", "selectionEvidence"):
            if set(event) == {"observationId", channel}:
                self._capture_evidence(context, event, channel)
                return
        try:
            actual_url = event.pop("targetUrl")
            route = _route(actual_url)
            for loc in (event["locator"], event.get("endLocator", {})):
                self._normalize_locator_routes(loc)
        except (KeyError, TypeError, ValueError):
            return
        if urlsplit(route).netloc != self._record_origin[1] or urlsplit(route).scheme != self._record_origin[0]:
            return
        warning = "录制网页地址含查询参数，已省略其值。若参数决定业务记录，请在 Skill 中添加读回条件。"
        if urlsplit(actual_url).query and warning not in self.recording_warnings:
            self.recording_warnings.append(warning)
        if len(self._events) >= MAX_EVENTS:
            warning = "网页录制达到事件上限，请分段记录或在 Skill 中补录"
            if warning not in self.recording_warnings:
                self.recording_warnings.append(warning)
            return
        event["target"] = {"kind": "browser", "url": route}
        if event["action"] == "click" and event["locator"].get("clickCount", 1) > 1:
            count = event["locator"].pop("clickCount")
            previous = self._events[-1] if self._events else None
            if (previous and previous["action"] == "click" and previous["target"] == event["target"] and
                    previous["locator"].get("clickCount", 1) == count - 1 and
                    {key: value for key, value in previous["locator"].items() if key != "clickCount"} == event["locator"] and
                    abs(previous["eventTime"] - event["eventTime"]) < 800):
                previous["locator"]["clickCount"] = count
                return
        if self._events and event["action"] == "click" and event.get("submitCandidate"):
            previous = self._events[-1]
            if (previous["action"] == "keys" and previous.get("keys") == "Enter" and
                    previous.get("submitCandidate") and previous["target"] == event["target"] and
                    abs(previous["eventTime"] - event["eventTime"]) < 300):
                self._events.pop()
        if self._events and event["action"] == "fill":
            previous = self._events[-1]
            if (previous["action"] == "fill" and previous["target"] == event["target"] and
                    previous["locator"] == event["locator"]):
                previous["eventTime"] = event["eventTime"]
                return
        observation = event.pop("observationId", None)
        if isinstance(observation, str) and (event.get("submitCandidate") or event["action"] == "click"):
            event["_observation"] = (context, observation)
        self._events.append(event)

    @staticmethod
    def _normalize_locator_routes(locator):
        for frame in locator.get("frames", []):
            frame["url"] = _route(frame["url"])

    def _capture_evidence(self, context, event, channel):
        observation = event["observationId"]
        proof = event[channel]
        if (not isinstance(observation, str) or not 1 <= len(observation) <= 80
                or not isinstance(proof, dict) or len(self._evidence) >= MAX_EVENTS):
            return
        try:
            _locator_selectors(proof["locator"])
            self._normalize_locator_routes(proof["locator"])
            if channel == "selectionEvidence":
                if (set(proof) != {"state", "locator"} or proof["state"] not in ("selected", "unselected")
                        or proof["locator"].get("readMode") != "selectionState"):
                    return
            elif proof.get("kind") == "status":
                if set(proof) != {"kind", "locator", "text"} or proof["text"] not in GENERIC_RESULTS:
                    return
            elif proof.get("kind") == "field":
                if set(proof) != {"kind", "locator", "fieldLocator", "contains"} or type(proof["contains"]) is not bool:
                    return
                _locator_selectors(proof["fieldLocator"])
                self._normalize_locator_routes(proof["fieldLocator"])
            elif proof.get("kind") == "changed":
                if set(proof) != {"kind", "locator"}:
                    return
            else:
                return
        except (KeyError, TypeError, ValueError):
            return
        self._evidence[(context, observation)] = channel, proof

    def _record_start(self):
        self._connect()
        if self._recording:
            raise BrowserUnavailable("网页已在录制中")
        if self._primary is None or self._primary.is_closed():
            raise BrowserUnavailable("请先打开要录制的网页")
        parts = urlsplit(_route(self._primary.url))
        self._record_origin = (parts.scheme, parts.netloc)
        self._events.clear()
        self._evidence.clear()
        self.recording_warnings.clear()
        binding = "lingxiRecord"
        world = "lingxi-recorder-" + secrets.token_hex(16)
        source = "(" + _RECORDER + ")(" + json.dumps({
            "binding": binding, "genericResults": sorted(GENERIC_RESULTS),
        }) + ")"
        self._record_session = self._context.new_cdp_session(self._primary)

        def context_created(event):
            context = event["context"]
            if context["name"] == world and not context.get("auxData", {}).get("isDefault", False):
                self._record_contexts.add(context["id"])

        def binding_called(event):
            context = event["executionContextId"]
            if event["name"] != binding or context not in self._record_contexts or len(event["payload"]) > 50000:
                return
            try:
                self._capture(context, json.loads(event["payload"]))
            except (KeyError, ValueError, TypeError):
                return

        session = self._record_session
        session.on("Runtime.executionContextCreated", context_created)
        session.on("Runtime.executionContextDestroyed", lambda event: self._record_contexts.discard(event["executionContextId"]))
        session.on("Runtime.executionContextsCleared", lambda _: self._record_contexts.clear())
        session.on("Runtime.bindingCalled", binding_called)
        self._recording = True
        try:
            session.send("Page.enable")
            session.send("Runtime.enable")
            session.send("Runtime.addBinding", {"name": binding, "executionContextName": world})
            self._record_script = session.send("Page.addScriptToEvaluateOnNewDocument", {
                "source": source, "worldName": world, "runImmediately": True,
            })["identifier"]
        except Exception as error:
            self._recording = False
            self._clear_record_channel()
            raise BrowserUnavailable("无法启动网页录制，请检查独立浏览器") from error
        return {"status": "ok"}

    def record_start(self):
        """Begin collecting trusted DOM interactions from the selected page."""
        return self._call(self._record_start)

    def _clear_record_channel(self):
        session, self._record_session = self._record_session, None
        script, self._record_script = self._record_script, None
        self._record_contexts.clear()
        if session is not None:
            try:
                if script:
                    session.send("Page.removeScriptToEvaluateOnNewDocument", {"identifier": script})
            finally:
                session.detach()

    def _record_stop(self):
        if not self._recording:
            return []
        try:
            if self._primary and not self._primary.is_closed():
                for context in tuple(self._record_contexts):
                    try:
                        self._record_session.send("Runtime.evaluate", {
                            "expression": "window.__lingxiRecording?.()", "contextId": context,
                            "awaitPromise": True, "timeout": 1500,
                        })
                    except Exception:
                        continue
            self._clear_record_channel()
        except Exception:
            self.recording_warnings.append("停止网页录制时目标已关闭或重新加载，已保留捕获事件")
        finally:
            self._recording = False
        events, self._events = self._events, []
        for event in events:
            attached = self._evidence.get(event.pop("_observation", None))
            locator = event["locator"]
            if attached and "clickCount" not in locator and not locator.get("button"):
                channel, proof = attached
                if ((channel == "resultEvidence" and (event.get("submitCandidate")
                        or (event["action"] == "click" and proof.get("kind") == "changed")))
                        or (channel == "selectionEvidence" and event["action"] == "click")):
                    event[channel] = proof
        self._evidence.clear()
        return sorted(events, key=lambda event: event["eventTime"])

    def record_stop(self):
        return self._call(self._record_stop)

    def _disconnect(self, terminate):
        if self._recording:
            self._record_stop()
        if terminate and self._browser and self._browser.is_connected():
            try:
                self._browser.new_browser_cdp_session().send("Browser.close")
            except Exception:
                pass
        if self._driver:
            self._driver.stop()
        self._driver = self._browser = self._context = self._primary = None
        if terminate and self._process is not None:
            try:
                self._process.wait(timeout=4)
            except subprocess.TimeoutExpired:
                self._process.terminate()
                self._process.wait(timeout=4)
            self._process = None
        if terminate and self._temporary:
            shutil.rmtree(self.profile_dir, ignore_errors=True)

    def close(self, terminate=False):
        """Detach the controller while leaving the page available to resume."""
        with self._lock:
            if self._executor is not None:
                try:
                    self._executor.submit(self._disconnect, terminate).result()
                finally:
                    self._executor.shutdown(wait=True)
                    self._executor = None

    @staticmethod
    def _unique_element(frame, locator, timeout):
        root = frame
        for css in _locator_selectors(locator):
            root = root.locator("css=" + css)
        if root.count() == 0:
            root.wait_for(state="attached", timeout=timeout)
        if root.count() != 1:
            raise ValueError("浏览器定位器未唯一匹配")
        element = root.element_handle(timeout=timeout)
        if element is None:
            raise ValueError("浏览器目标控件已离开页面")
        return element

    def _element(self, page, locator, timeout):
        frame = page.main_frame
        frames = locator.get("frames", [])
        if not isinstance(frames, list) or len(frames) > 8:
            raise ValueError("浏览器子页面定位器无效")
        for scope in frames:
            owner = self._unique_element(frame, scope, timeout)
            frame = owner.content_frame()
            if frame is None or _route(frame.url) != _route(scope.get("url")):
                raise ValueError("浏览器子页面与录制目标不符")
        element = self._unique_element(frame, locator, timeout)
        fingerprint = locator.get("fingerprint", {})
        if not isinstance(fingerprint, dict):
            raise ValueError("浏览器控件匹配条件无效")
        info = element.evaluate(_ELEMENT_METADATA)
        if any(info.get(key) != value for key, value in fingerprint.items()):
            raise ValueError("浏览器控件与录制时不符")
        if info["inputType"] in PASSWORD_TYPES or set(info["autocomplete"].lower().split()) & set(REDACTED_AUTOCOMPLETE):
            raise ValueError("浏览器步骤不能读取或填写凭据控件")
        return frame, element, info

    @staticmethod
    def _button_and_position(element, locator):
        button = locator.get("button", "left")
        if button not in ("left", "middle", "right"):
            raise ValueError("无效的鼠标按钮")
        position = None
        if "relative" in locator:
            ratio = locator["relative"]
            if not isinstance(ratio, list) or len(ratio) != 2 or any(type(v) not in (int, float) or not 0 <= v <= 1 for v in ratio):
                raise ValueError("控件内指针位置无效")
            bounds = element.bounding_box()
            if not bounds or bounds["width"] <= 0 or bounds["height"] <= 0:
                raise ValueError("目标画布不可见")
            position = {"x": max(0.1, min(bounds["width"] - 0.1, ratio[0] * bounds["width"])),
                        "y": max(0.1, min(bounds["height"] - 0.1, ratio[1] * bounds["height"]))}
        return button, position

    @staticmethod
    def _scroll_delta(step):
        delta = step.get("delta")
        if not isinstance(delta, dict) or not delta or delta.keys() - {"dx", "dy"}:
            raise ValueError("浏览器滚动步骤需要水平或垂直滚动量")
        dx, dy = delta.get("dx", 0), delta.get("dy", 0)
        if any(type(value) is not int or abs(value) > 10000 for value in (dx, dy)) or not (dx or dy):
            raise ValueError("浏览器滚动量无效")
        return dx, dy

    def _end_position(self, page, step, timeout):
        locator = _locator_object(step.get("endLocator"))
        _locator_selectors(locator)
        _, element, _ = self._element(page, locator, timeout)
        _, offset = self._button_and_position(element, locator)
        bounds = element.bounding_box()
        if not bounds or bounds["width"] <= 0 or bounds["height"] <= 0:
            raise ValueError("拖拽终点不可见")
        if not offset:
            offset = {"x": bounds["width"] / 2, "y": bounds["height"] / 2}
        return bounds["x"] + offset["x"], bounds["y"] + offset["y"]

    @staticmethod
    def _selected_option(element, info, value, locator):
        if info["tag"] != "select":
            return None
        key = "label" if locator.get("readMode") == "label" else "value"
        matches = element.evaluate("""(element, [key, value]) => Array.from(element.options)
            .filter(option => option[key].trim() === value && !option.matches(':disabled'))
            .map(option => option[key])""", [key, value])
        if len(matches) != 1:
            raise ValueError("下拉项不存在、不可用或匹配不唯一")
        return {key: matches[0]}

    @staticmethod
    def _write(element, info, value, option, timeout):
        if info["tag"] == "select":
            element.select_option(**option, timeout=timeout)
        elif info["inputType"] in ("checkbox", "radio"):
            element.set_checked(value.casefold() in ("true", "1", "是"), timeout=timeout)
        else:
            element.fill(value, timeout=timeout)

    def _perform(self, target, step, action, value, mode):
        dispatched = False
        try:
            if target.get("kind") != "browser" or action not in SUPPORTED_ACTIONS:
                return _reply("blocked", "请求的浏览器操作无效")
            if mode not in ("background", "foreground"):
                return _reply("blocked", "请求的浏览器执行模式无效")
            url = target.get("url")
            route = _route(url)
            match_query = bool(urlsplit(url).query)
            expected_url = _route(url, include_query=match_query)
            timeout = step.get("timeoutMs", 3500)
            if type(timeout) is not int or not 100 <= timeout <= 60000:
                raise ValueError("浏览器操作超时时间无效")
            self._connect()
            def matches(url):
                try:
                    return _route(url, include_query=match_query) == expected_url
                except ValueError:
                    return False

            pages = [page for page in self._context.pages if not page.is_closed() and matches(page.url)]
            if not pages and self._primary and not self._primary.is_closed():
                current = urlsplit(self._primary.url)
                expected = urlsplit(route)
                if (current.scheme, current.netloc) == (expected.scheme, expected.netloc):
                    try:
                        self._primary.wait_for_url(matches, wait_until="domcontentloaded", timeout=min(timeout, 1250))
                    except Exception:
                        pass
                    pages = [page for page in self._context.pages if not page.is_closed() and matches(page.url)]
            if len(pages) != 1:
                return _reply("blocked", "专用浏览器中没有唯一匹配的目标页面，请打开录制时的页面")
            page = pages[0]
            if self._primary is None or self._primary.is_closed():
                self._primary = page
            locator = _locator_object(step.get("locator"))
            _locator_selectors(locator)
            frame, element, info = self._element(page, locator, timeout)
            if action in ("copy", "read", "wait"):
                element.wait_for_element_state("visible", timeout=timeout)
                if action == "wait":
                    return _reply("ok")
                if action == "read" and locator.get("readMode") == "selectionState":
                    state = element.evaluate(_SELECTION_STATE)
                    if state is None:
                        return _reply("blocked", "目标控件没有可读的选中状态")
                    return _reply("ok", value=state)
                if action == "copy" and locator.get("selectionOnly"):
                    selection = element.evaluate(_READ_SELECTION)
                    if selection is None:
                        return _reply("blocked", "未在录制的控件中读到选区，请核对复制前的选择步骤")
                    return _reply("ok", value=selection)
                return _reply("ok", value=element.evaluate(_READ_ELEMENT, locator.get("readMode")))
            if action in ("click", "hover"):
                button, position = self._button_and_position(element, locator)
                submit_form = locator.get("submitForm", False)
                click_count = locator.get("clickCount", 1)
                if type(click_count) is not int or not 1 <= click_count <= 3:
                    raise ValueError("浏览器点击次数无效")
                if submit_form and (action != "click" or step.get("action") != "submit" or info["tag"] != "form"):
                    return _reply("blocked", "表单需要独立审批步骤")
                if action == "click":
                    if (info["formSubmit"] or info["namedWrite"]) and step.get("action") != "submit":
                        return _reply("blocked", "此控件会提交表单，需要独立审批步骤")
                    if step.get("action") == "submit" and click_count != 1:
                        return _reply("blocked", "提交步骤只允许一次点击，请修改录制步骤")
                    element.wait_for_element_state("enabled", timeout=timeout)
                element.wait_for_element_state("stable", timeout=timeout)
            if action == "scroll":
                delta = self._scroll_delta(step)
                _, position = self._button_and_position(element, locator)
            if action == "drag":
                destination = self._end_position(page, step, timeout)
                _, position = self._button_and_position(element, locator)
            if action == "keys":
                keys = step.get("keys")
                keys = keys if isinstance(keys, list) else [keys]
                if not 1 <= len(keys) <= 12:
                    raise ValueError("浏览器键序列无效")
                keys = [_key_sequence(key) for key in keys]
                approved_submit = step.get("action") == "submit" and len(keys) == 1
                for key in keys:
                    can_submit = (key.endswith("Enter") and (info["formSubmit"] or info["implicitSubmit"] or info["namedWrite"]) or
                                  key in ("Space", "Shift+Space") and (info["formSubmit"] or info["namedWrite"]))
                    if can_submit and not approved_submit:
                        return _reply("blocked", "输入可能提交表单，需要独立审批步骤")
                element.wait_for_element_state("visible", timeout=timeout)
            if action in ("fill", "paste"):
                if not isinstance(value, str):
                    raise ValueError("浏览器输入缺少本地文本值")
                if info["tag"] not in ("input", "textarea", "select") and not info["contentEditable"]:
                    raise ValueError("目标控件不支持输入")
                if info["inputType"] in ("checkbox", "radio") and value.casefold() not in ("true", "false", "1", "0", "是", "否"):
                    raise ValueError("复选控件需要布尔值")
                element.wait_for_element_state("enabled", timeout=timeout)
                option = self._selected_option(element, info, value, locator)
            if not matches(page.url):
                return _reply("blocked", "执行前目标页面已切换")
            if locator.get("frames") and _route(frame.url) != _route(locator["frames"][-1]["url"]):
                return _reply("blocked", "执行前子页面已切换")
            if mode == "foreground":
                page.bring_to_front()
            dispatched = True
            if action == "click":
                if submit_form:
                    element.evaluate("form => form.requestSubmit()")
                else:
                    element.click(button=button, click_count=click_count, position=position, timeout=timeout)
            elif action == "hover":
                element.hover(position=position, timeout=timeout)
            elif action == "scroll":
                element.hover(position=position, timeout=timeout)
                page.mouse.wheel(*delta)
            elif action == "drag":
                element.hover(position=position, timeout=timeout)
                page.mouse.down()
                try:
                    page.mouse.move(*destination, steps=10)
                finally:
                    page.mouse.up()
            elif action == "keys":
                for key in keys:
                    if not matches(page.url):
                        return _reply("unknown", "键盘序列执行时目标页面已切换")
                    element.press(key, timeout=timeout)
            else:
                self._write(element, info, value, option, timeout)
            return _reply("ok")
        except (ValueError, BrowserUnavailable) as error:
            return _reply("unknown" if dispatched else "blocked", str(error))
        except Exception:
            reason = "动作可能已经发出，请先核对目标页面" if dispatched else "未能定位可操作的目标页面或控件"
            return _reply("unknown" if dispatched else "blocked", reason)

    def perform(self, target, step, action, value=None, mode="background"):
        return self._call(self._perform, target, step, action, value, mode)


def _serve_browser(profile, headless):
    browser = _BrowserRuntime(profile, headless=headless)
    methods = {
        "open": browser.open,
        "recordStart": browser.record_start,
        "recordStop": browser.record_stop,
        "perform": browser.perform,
        "close": browser.close,
    }
    try:
        for line in sys.stdin:
            try:
                request = json.loads(line)
                method = request["method"]
                result = methods[method](*request.get("arguments", []))
                response = {"ok": True, "result": result}
                if method == "recordStop":
                    response["warnings"] = browser.recording_warnings
            except (ValueError, BrowserUnavailable) as error:
                response = {"ok": False, "error": str(error)}
            except Exception:
                response = {"ok": False, "error": "独立浏览器执行进程请求失败"}
            print(json.dumps(response, ensure_ascii=False), flush=True)
            if response["ok"] and method == "close":
                break
    finally:
        browser.close()


class BrowserAdapter:
    """Talk to the local browser runtime without exposing model credentials to it."""

    def __init__(self, profile_dir=None, *, headless=False):
        self._temporary = profile_dir is None
        self.profile_dir = Path(profile_dir or tempfile.mkdtemp(prefix="lingxi-browser-")).resolve()
        self._headless = headless
        self._lock = threading.RLock()
        self._process = None
        self._replies = None
        self.recording_warnings = []

    @staticmethod
    def _read_replies(stream, replies):
        try:
            for line in stream:
                replies.put(json.loads(line))
        except (OSError, ValueError):
            pass
        finally:
            replies.put(None)

    def _start(self):
        if self._process and self._process.poll() is None:
            return
        command = [sys.executable, "-u", str(Path(__file__).resolve()), str(self.profile_dir)]
        if self._headless:
            command.append("--headless")
        self._process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            encoding="utf-8", bufsize=1, env=_browser_environment(),
            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
        )
        self._replies = Queue()
        threading.Thread(target=self._read_replies, args=(self._process.stdout, self._replies), daemon=True).start()

    def _stop(self):
        if self._process is None:
            return
        process, self._process = self._process, None
        try:
            process.stdin.close()
            process.wait(timeout=5)
        except (OSError, subprocess.TimeoutExpired):
            process.kill()
            process.wait(timeout=5)
        finally:
            process.stdout.close()

    def _request(self, method, *arguments, timeout=35):
        with self._lock:
            try:
                self._start()
                self._process.stdin.write(json.dumps({"method": method, "arguments": arguments}, ensure_ascii=False) + "\n")
                self._process.stdin.flush()
                response = self._replies.get(timeout=timeout)
            except (OSError, Empty):
                response = None
            if response is None:
                self._stop()
                raise BrowserUnavailable("独立浏览器执行进程无响应")
            if not response["ok"]:
                raise BrowserUnavailable(response["error"])
            if method == "recordStop":
                self.recording_warnings = response.get("warnings", [])
            return response["result"]

    def open(self, url):
        return self._request("open", url)

    def record_start(self):
        self.recording_warnings = []
        return self._request("recordStart")

    def record_stop(self):
        return self._request("recordStop")

    def perform(self, target, step, action, value=None, mode="background"):
        try:
            return self._request("perform", target, step, action, value, mode, timeout=80)
        except BrowserUnavailable as error:
            status = "blocked" if action in ("read", "copy", "wait") else "unknown"
            return _reply(status, str(error))

    def close(self, terminate=False):
        with self._lock:
            if self._process is not None:
                try:
                    self._request("close", terminate, timeout=12)
                finally:
                    self._stop()
            if terminate and self._temporary:
                shutil.rmtree(self.profile_dir, ignore_errors=True)


if __name__ == "__main__":
    _serve_browser(Path(sys.argv[1]), "--headless" in sys.argv[2:])
