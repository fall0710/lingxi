import csv
import ctypes as ct
from ctypes import wintypes as w
from contextlib import contextmanager
import json
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import uuid

WORKER, REPORT, RESUME = (Path(value).resolve() for value in sys.argv[1:4])
sys.argv[1:4] = []
INTAKE = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 and sys.argv[1].lower().endswith(".exe") else None
LIBRARY = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 and sys.argv[1].lower().endswith(".exe") else None
CANVAS = Path(sys.argv.pop(1)).resolve() if len(sys.argv) > 1 and sys.argv[1].lower().endswith(".exe") else None
user = ct.WinDLL("user32", use_last_error=True)
callback = ct.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
user.EnumWindows.argtypes = callback, w.LPARAM
user.GetWindowThreadProcessId.argtypes = w.HWND, ct.POINTER(w.DWORD)
user.IsWindowVisible.argtypes = (w.HWND,)
user.GetForegroundWindow.restype = w.HWND
user.SetForegroundWindow.argtypes = (w.HWND,)
user.SetWindowPos.argtypes = (w.HWND, w.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, w.UINT)
user.GetDlgItem.argtypes = w.HWND, ct.c_int
user.GetDlgItem.restype = w.HWND
user.GetWindowRect.argtypes = w.HWND, ct.POINTER(w.RECT)
user.GetClientRect.argtypes = w.HWND, ct.POINTER(w.RECT)
user.ClientToScreen.argtypes = w.HWND, ct.POINTER(w.POINT)
user.GetWindowTextW.argtypes = w.HWND, w.LPWSTR, ct.c_int
user.WindowFromPoint.argtypes = (w.POINT,)
user.WindowFromPoint.restype = w.HWND
user.GetCursorPos.argtypes = (ct.POINTER(w.POINT),)
user.SendMessageTimeoutW.argtypes = (w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT,
                                     ct.POINTER(ct.c_size_t))

class MouseInput(ct.Structure):
    _fields_ = [("x", w.LONG), ("y", w.LONG), ("data", w.DWORD), ("flags", w.DWORD),
                ("time", w.DWORD), ("extra", ct.c_size_t)]


class Input(ct.Structure):
    _fields_ = [("kind", w.DWORD), ("mouse", MouseInput)]


user.SendInput.argtypes = (w.UINT, ct.POINTER(Input), ct.c_int)


def canvas_point(hwnd):
    rect = w.RECT()
    assert user.GetClientRect(hwnd, ct.byref(rect))
    point = w.POINT(rect.right // 2, rect.bottom * 2 // 3)
    assert user.ClientToScreen(hwnd, ct.byref(point))
    return point


def canvas_title(hwnd):
    text = ct.create_unicode_buffer(128)
    user.GetWindowTextW(hwnd, text, len(text))
    return text.value


def quick_click(point, expected_window=None):
    previous = w.POINT()
    user.GetCursorPos(ct.byref(previous))
    try:
        assert user.SetCursorPos(point.x, point.y)
        if expected_window is not None:
            assert user.WindowFromPoint(point) == expected_window
        events = (Input * 2)(Input(0, MouseInput(flags=0x0002)), Input(0, MouseInput(flags=0x0004)))
        assert user.SendInput(len(events), events, ct.sizeof(Input)) == len(events)
    finally:
        time.sleep(0.05)
        user.SetCursorPos(previous.x, previous.y)


def activate_fixture(hwnd):
    keep_geometry = 0x0001 | 0x0002 | 0x0010
    if not user.SetWindowPos(hwnd, -1, 0, 0, 0, 0, keep_geometry):
        return
    try:
        point = w.POINT(4, 4)
        if user.ClientToScreen(hwnd, ct.byref(point)) and user.WindowFromPoint(point) == hwnd:
            quick_click(point, expected_window=hwnd)
    finally:
        user.SetWindowPos(hwnd, -2, 0, 0, 0, 0, keep_geometry)


def own_window(pid):
    found = []

    @callback
    def inspect(hwnd, _):
        process = w.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(process))
        if process.value == pid and user.IsWindowVisible(hwnd):
            found.append(hwnd)
            return False
        return True

    deadline = time.monotonic() + 4
    while not found and time.monotonic() < deadline:
        user.EnumWindows(inspect, 0)
        time.sleep(0.03)
    if not found:
        raise AssertionError("Self-built fixture did not show its window")
    hwnd = found[0]
    activation = time.monotonic() + 3
    while time.monotonic() < activation:
        if user.GetForegroundWindow() == hwnd:
            return hwnd
        user.SetForegroundWindow(hwnd)
        time.sleep(0.06)
    activate_fixture(hwnd)
    if user.GetForegroundWindow() == hwnd:
        return hwnd
    raise AssertionError("Self-built fixture is not foreground")


def message(hwnd, control, code, wparam=0, lparam=0):
    item = user.GetDlgItem(hwnd, control)
    assert item and user.SendMessageTimeoutW(item, code, wparam, lparam, 2, 1000, ct.byref(ct.c_size_t()))


def edit(hwnd, control, value):
    data = ct.create_unicode_buffer(value)
    message(hwnd, control, 0x000C, lparam=ct.addressof(data))
    time.sleep(0.30)


def value_of(hwnd, control):
    buffer = ct.create_unicode_buffer(256)
    message(hwnd, control, 0x000D, wparam=len(buffer), lparam=ct.addressof(buffer))
    return buffer.value


def click(hwnd, control):
    button = user.GetDlgItem(hwnd, control)
    box, previous = w.RECT(), w.POINT()
    assert button and user.GetWindowRect(button, ct.byref(box))
    point = w.POINT((box.left + box.right) // 2, (box.top + box.bottom) // 2)
    assert user.GetForegroundWindow() == hwnd and user.WindowFromPoint(point) == button
    user.GetCursorPos(ct.byref(previous))
    try:
        user.SetCursorPos(point.x, point.y)
        time.sleep(0.06)
        assert user.GetForegroundWindow() == hwnd and user.WindowFromPoint(point) == button
        user.mouse_event(0x0002, 0, 0, 0, 0)
        time.sleep(0.40)
        user.mouse_event(0x0004, 0, 0, 0, 0)
        time.sleep(0.56)
    finally:
        user.SetCursorPos(previous.x, previous.y)


@contextmanager
def process(arguments, **kwargs):
    instance = subprocess.Popen(arguments, **kwargs)
    try:
        yield instance
    finally:
        if instance.poll() is None:
            instance.terminate()
            instance.wait(timeout=6)
        for stream in (instance.stdin, instance.stdout, instance.stderr):
            if stream:
                stream.close()


class Worker:
    def __init__(self, instance):
        self.process = instance
        self.events = queue.Queue()
        self.session = uuid.uuid4().hex
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.process.stdout:
            self.events.put(json.loads(line))

    def send(self, command, **data):
        self.process.stdin.write(json.dumps({"schemaVersion": 1, "requestId": uuid.uuid4().hex,
            "command": command, "sessionId": self.session, **data}, ensure_ascii=False) + "\n")
        self.process.stdin.flush()

    def event(self):
        return self.events.get(timeout=12)


@contextmanager
def worker():
    with process([WORKER], stdin=subprocess.PIPE, stdout=subprocess.PIPE, encoding="utf-8",
                 creationflags=subprocess.CREATE_NO_WINDOW) as child:
        yield Worker(child)


def capture(exe, arguments, kind, demonstrate, mode="Desktop"):
    application = {"image": str(exe), "className": kind}
    with process([exe, *arguments]) as fixture, worker() as agent:
        target = own_window(fixture.pid)
        agent.send(f"capture{mode}", processId=fixture.pid, windowHandle=str(target), application=application)
        ready = agent.event()
        assert ready["event"] == f"{mode.lower()}CaptureReady", ready
        demonstrate(target)
        agent.send("stopCapture")
        result = agent.event()
        assert result["event"] == f"{mode.lower()}Captured" and result["code"] == "ok", result
        return application, result["steps"]


def build(application, captured, data, checks):
    definition = {"schemaVersion": 1, "versionId": "generic-demo", "window": "desktop-window",
                  "application": application, "steps": []}
    parameters = {}
    for index, observed in enumerate(captured):
        control = observed["target"]["automationId"]
        item = {"id": f"step-{index}", "action": observed["action"], "target": observed["target"]}
        if item["action"] == "invoke":
            status_id, text = checks[control]
            matching = [value for value in observed["observations"] if value["automationId"] == status_id]
            assert len(matching) == 1, observed
            item |= {"observation": matching[0], "contains": text}
        elif item["action"] == "toggle":
            item["checked"] = observed["checked"]
        else:
            item["parameter"] = f"p{index}"
            parameters[item["parameter"]] = data[control]
        definition["steps"].append(item)
    return definition, parameters


def replay(exe, arguments, definition, parameters, setup=None, verify=None):
    events = []
    with process([exe, *arguments]) as fixture, worker() as agent:
        hwnd = own_window(fixture.pid)
        if setup:
            setup(hwnd)
        agent.send("startRun", processId=fixture.pid, windowHandle=str(hwnd),
                   workflow=definition, parameters=parameters)
        while True:
            event = agent.event()
            events.append(event)
            if event["event"] == "stepReady":
                agent.send("continueStep", stepId=event["stepId"], token=event["token"])
            elif event["event"] in ("runFinished", "rejected"):
                if verify:
                    verify(hwnd)
                return events


def inspect_target(agent, process, hwnd, application):
    agent.send("inspectDesktop", processId=process.pid, windowHandle=str(hwnd), application=application)
    return agent.event()


def fill_detected(agent, process, hwnd, application, detected, values):
    definition = {"schemaVersion": 1, "versionId": "discovered-intake", "window": "desktop-window",
                  "application": application, "steps": []}
    for slot, field in detected.items():
        if slot in values:
            step = {"id": slot, "action": field["action"], "target": field["target"], "parameter": slot}
            if field.get("kind") == "integer":
                step["kind"] = "integer"
            definition["steps"].append(step)
    agent.send("startRun", processId=process.pid, windowHandle=str(hwnd), workflow=definition, parameters=values)
    while True:
        event = agent.event()
        if event["event"] == "stepReady":
            agent.send("continueStep", stepId=event["stepId"], token=event["token"])
        if event["event"] in ("runFinished", "rejected"):
            return event


class DesktopReplay(unittest.TestCase):
    @unittest.skipUnless(CANVAS, "self-drawn canvas fixture not supplied")
    def test_visual_capture_records_a_batched_fast_click(self):
        def demonstrate(hwnd):
            point = canvas_point(hwnd)
            self.assertEqual(user.GetForegroundWindow(), hwnd)
            self.assertEqual(user.WindowFromPoint(point), hwnd)
            time.sleep(0.55)
            quick_click(point)
            time.sleep(0.85)
            self.assertTrue(canvas_title(hwnd).endswith("Workbench"))

        _, captured = capture(CANVAS, [], "Lingxi.CanvasFixture.v1", demonstrate, mode="Visual")
        self.assertEqual([step["action"] for step in captured], ["visualClick"])

    @unittest.skipUnless(CANVAS, "self-drawn canvas fixture not supplied")
    def test_visual_capture_records_a_child_renderer_in_a_different_process(self):
        application = {"image": str(CANVAS), "className": "Lingxi.CanvasFixture.v1"}

        @contextmanager
        def hosted_canvas():
            with process([CANVAS]) as root, worker() as agent:
                hwnd = own_window(root.pid)
                point = canvas_point(hwnd)
                with process([CANVAS, f"render-in={hwnd}"]) as renderer:
                    deadline = time.monotonic() + 3
                    target_pid = w.DWORD()
                    while target_pid.value != renderer.pid and time.monotonic() < deadline:
                        user.GetWindowThreadProcessId(user.WindowFromPoint(point), ct.byref(target_pid))
                        time.sleep(0.03)
                    self.assertEqual(target_pid.value, renderer.pid)
                    self.assertNotEqual(target_pid.value, root.pid)
                    self.assertEqual(user.GetForegroundWindow(), hwnd)
                    yield (agent, hwnd, point, {"processId": root.pid, "windowHandle": str(hwnd)})

        with hosted_canvas() as (agent, hwnd, point, target):
            agent.send("captureVisual", **target, application=application)
            self.assertEqual(agent.event()["event"], "visualCaptureReady")
            time.sleep(0.30)
            quick_click(point)
            time.sleep(0.85)
            self.assertTrue(canvas_title(hwnd).endswith("Workbench"))
            agent.send("stopCapture")
            result = agent.event()
            self.assertEqual(result["code"], "ok", result)
            self.assertEqual([step["action"] for step in result["steps"]], ["visualClick"])

        definition = {"schemaVersion": 1, "versionId": "hosted-canvas", "window": "desktop-window",
                      "application": application, "steps": [{"id": "open-view", **result["steps"][0]}]}
        with hosted_canvas() as (agent, hwnd, _, target):
            events = []
            agent.send("startRun", **target, workflow=definition, parameters={})
            while True:
                event = agent.event()
                events.append(event)
                if event["event"] == "stepReady":
                    agent.send("continueStep", stepId=event["stepId"], token=event["token"])
                elif event["event"] in ("runFinished", "rejected"):
                    self.assertEqual(event.get("status"), "succeeded", events)
                    self.assertTrue(canvas_title(hwnd).endswith("Workbench"))
                    break

    @unittest.skipUnless(CANVAS, "self-drawn canvas fixture not supplied")
    def test_visual_capture_replays_canvas_and_refuses_the_wrong_page(self):
        def title(hwnd):
            text = ct.create_unicode_buffer(128)
            user.GetWindowTextW(hwnd, text, len(text))
            return text.value

        def demonstrate(hwnd):
            window = w.RECT()
            self.assertTrue(user.GetClientRect(hwnd, ct.byref(window)))
            point = w.POINT(window.right // 2, window.bottom * 2 // 3)
            self.assertTrue(user.ClientToScreen(hwnd, ct.byref(point)))
            previous = w.POINT()
            user.GetCursorPos(ct.byref(previous))
            try:
                time.sleep(0.55)
                user.SetCursorPos(point.x, point.y)
                for page in ("Workbench", "Archive"):
                    self.assertEqual(user.GetForegroundWindow(), hwnd)
                    self.assertEqual(user.WindowFromPoint(point), hwnd)
                    user.mouse_event(0x0002, 0, 0, 0, 0)
                    time.sleep(0.17)
                    user.mouse_event(0x0004, 0, 0, 0, 0)
                    time.sleep(0.75)
                    self.assertTrue(title(hwnd).endswith(page))
            finally:
                user.SetCursorPos(previous.x, previous.y)

        application, captured = capture(CANVAS, [], "Lingxi.CanvasFixture.v1", demonstrate, mode="Visual")
        self.assertEqual([step["action"] for step in captured], ["visualClick", "visualClick"])
        definition = {"schemaVersion": 1, "versionId": "canvas-demo", "window": "desktop-window",
                      "application": application, "steps": [
                          {"id": f"canvas-{index}", **step} for index, step in enumerate(captured, 1)]}
        events = replay(CANVAS, [], definition, {},
                        verify=lambda hwnd: self.assertTrue(title(hwnd).endswith("Archive")))
        self.assertEqual(events[-1]["status"], "succeeded", events)
        self.assertEqual([event["stepId"] for event in events if event.get("dispatchState") == "confirmed"],
                         ["focus-window", "canvas-1", "canvas-2"])
        refused = replay(CANVAS, ["wrong-page"], definition, {},
                         verify=lambda hwnd: self.assertTrue(title(hwnd).endswith("Archive")))
        self.assertEqual(refused[-2]["code"], "visualStartingPageMismatch", refused)
        self.assertEqual(refused[-2]["dispatchState"], "notSent", refused)

        def move_outside_card(hwnd):
            cursor = w.POINT(20, 20)
            self.assertTrue(user.ClientToScreen(hwnd, ct.byref(cursor)))
            self.assertTrue(user.SetCursorPos(cursor.x, cursor.y))
            time.sleep(0.35)

        hovered = replay(CANVAS, ["hover-panel"], definition, {}, setup=move_outside_card,
                         verify=lambda hwnd: self.assertTrue(title(hwnd).endswith("Overview")))
        self.assertEqual(hovered[-2]["code"], "visualStartingPageMismatch", hovered)
        self.assertEqual(hovered[-2]["dispatchState"], "notSent", hovered)
        print("Visual canvas: recorded two page changes, replayed both, and blocked clicks on a wrong page or hover overlay.")

    @unittest.skipUnless(LIBRARY, "independent library fixture path not supplied")
    def test_records_and_replays_a_checkbox_only_demonstration(self):
        def demonstrate(hwnd):
            click(hwnd, 5102)
            self.assertIn("Changes only", value_of(hwnd, 5103))

        application, captured = capture(LIBRARY, [], "Lingxi.LibraryFixture.v1", demonstrate)
        self.assertEqual([(item["action"], item["checked"]) for item in captured], [("toggle", True)])
        definition, params = build(application, captured, {}, {})
        definition["steps"].append({
            "id": "verify-view", "action": "readText",
            "target": {"type": "text", "automationId": "5103"}, "contains": "Changes only",
        })
        events = replay(LIBRARY, [], definition, params)
        self.assertEqual(events[-1]["status"], "succeeded", events)
        self.assertEqual(events[-2]["observedText"], "Maintenance | Changes only | No updates")

    @unittest.skipUnless(INTAKE, "independent intake fixture path not supplied")
    def test_inspects_and_fills_previously_unconfigured_warehouse_form(self):
        with process([INTAKE]) as fixture, worker() as agent:
            hwnd = own_window(fixture.pid)
            application = {"image": str(INTAKE), "className": "Lingxi.IntakeFixture.v1"}
            agent.send("observeDesktop", processId=fixture.pid, windowHandle=str(hwnd), application=application)
            protected = agent.event()
            self.assertEqual(protected["code"], "protectedContentVisible")
            self.assertNotIn("controls", protected)
            response = inspect_target(agent, fixture, hwnd, application)
            self.assertEqual(response["event"], "desktopInspected", response)
            detected = {f"field-{index}": field for index, field in enumerate(response["fields"], 1)}
            self.assertEqual({field["label"] for field in detected.values()},
                {"Supplier reference", "Received quantity (whole number)", "Delivery location"})
            self.assertEqual({field["label"] for field in detected.values() if field.get("kind") == "integer"},
                {"Received quantity (whole number)"})
            self.assertNotIn("synthetic-protected-value", json.dumps(response))
            expected = {"Supplier reference": "Northwind Components", "Received quantity (whole number)": "37"}
            values = {slot: expected[field["label"]] for slot, field in detected.items() if field["label"] in expected}
            self.assertEqual(fill_detected(agent, fixture, hwnd, application, detected, values)["status"], "succeeded")
            self.assertEqual(value_of(hwnd, 4301), "Northwind Components")
            self.assertEqual(value_of(hwnd, 4302), "37")
            self.assertEqual(value_of(hwnd, 4303), "")

    def test_proactive_inspection_discovers_report_inputs_without_a_workflow(self):
        with tempfile.TemporaryDirectory() as tmp, process([REPORT, tmp, "normal"]) as fixture, worker() as agent:
            hwnd = own_window(fixture.pid)
            app = {"image": str(REPORT), "className": "Lingxi.ReportFixture.v1"}
            agent.send("inspectDesktop", processId=fixture.pid, windowHandle=str(hwnd), application=app)
            response = agent.event()
            self.assertEqual(response["event"], "desktopInspected", response)
            detected = {item["target"]["automationId"]: item["label"] for item in response["fields"]}
            self.assertEqual(set(detected), {"1001", "1002"}, detected)
            self.assertIn("date", detected["1001"].lower())
            self.assertIn("region", detected["1002"].lower())
            self.assertEqual(value_of(hwnd, 1001), "")

    def test_same_recorder_and_executor_handle_two_applications(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a, b = root / "record-report", root / "replay-report"
            a.mkdir()
            b.mkdir()

            def demonstrate_report(hwnd):
                edit(hwnd, 1001, "2026-11-24")
                message(hwnd, 1002, 0x0186, wparam=0)
                time.sleep(0.3)
                click(hwnd, 1003)
                click(hwnd, 1005)
                self.assertTrue((a / "report.csv").is_file(), (value_of(hwnd, 1004), value_of(hwnd, 1006)))

            application, actions = capture(REPORT, [a, "normal"], "Lingxi.ReportFixture.v1", demonstrate_report)
            self.assertEqual([step["action"] for step in actions], ["setValue", "selectItem", "invoke", "invoke"], actions)
            self.assertNotIn("2026-11-24", json.dumps(actions))
            definition, params = build(application, actions, {"1001": "2026-11-25", "1002": "华南"},
                {"1003": ("1004", "|华南|7"), "1005": ("1006", "exported|")})
            events = replay(REPORT, [b, "normal"], definition, params)
            self.assertEqual(events[-1]["status"], "succeeded", events)
            with (b / "report.csv").open(encoding="utf-8", newline="") as file:
                self.assertEqual(list(csv.reader(file))[1], ["2026-11-25", "华南", "7"])
            stale = root / "stale"
            stale.mkdir()
            export_only = {**definition, "steps": definition["steps"][-1:]}
            events = replay(REPORT, [stale, "normal"], export_only, {},
                            setup=lambda hwnd: edit(hwnd, 1006, "exported|previous"))
            self.assertEqual(events[-2]["code"], "successConditionAlreadyTrue", events)
            self.assertEqual(events[-2]["dispatchState"], "notSent", events)
            self.assertFalse((stale / "report.csv").exists())

            def demonstrate_resume(hwnd):
                edit(hwnd, 2101, "Demo Example")
                edit(hwnd, 2102, "demo@example.invalid")
                edit(hwnd, 2103, "13800138000")
                click(hwnd, 2104)
                self.assertTrue((root / "demo.json").is_file(),
                    (value_of(hwnd, 2105), value_of(hwnd, 2101), value_of(hwnd, 2102), value_of(hwnd, 2103)))

            application, actions = capture(RESUME, ["--record", root / "demo.json"],
                "Lingxi.ResumeFixture.v1", demonstrate_resume)
            self.assertEqual([step["action"] for step in actions], ["setValue", "setValue", "setValue", "invoke"], actions)
            self.assertNotIn("demo@example.invalid", json.dumps(actions))
            fields = {"2101": "Avery Example", "2102": "avery@example.invalid", "2103": "+1 202 555 0148"}
            definition, params = build(application, actions, fields, {"2104": ("2105", "|saved")})
            output = root / "candidate.json"
            events = replay(RESUME, ["--record", output], definition, params)
            self.assertEqual(events[-1]["status"], "succeeded", events)
            self.assertEqual(json.loads(output.read_text(encoding="utf-8")),
                {"name": fields["2101"], "email": fields["2102"], "phone": fields["2103"]})
            rejected = root / "wrong.json"
            events = replay(RESUME, ["--record", rejected],
                {**definition, "application": {"image": str(REPORT), "className": "Lingxi.ReportFixture.v1"}}, params)
            self.assertEqual(events[-1]["status"], "failed", events)
            self.assertFalse(rejected.exists())
            print("Generic report capture and replay verified the CSV row for 2026-11-25, South, 7.")
            print("Generic resume capture and replay verified a different candidate's saved JSON.")
            print("The wrong application and the pre-existing success indication prevented dispatch.")


if __name__ == "__main__":
    unittest.main()
