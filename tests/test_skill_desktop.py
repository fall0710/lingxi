"""Exercise the native Skill protocol with a dedicated fixture only."""

import ctypes as ct
from ctypes import wintypes as w
import json
from pathlib import Path
import queue
import subprocess
import sys
import tempfile
import threading
import time
import unittest


WORKER, FIXTURE = (Path(value).resolve() for value in sys.argv[1:3])
del sys.argv[1:3]
user = ct.WinDLL("user32", use_last_error=True)
WindowCallback = ct.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
user.EnumWindows.argtypes = WindowCallback, w.LPARAM
user.GetWindowThreadProcessId.argtypes = w.HWND, ct.POINTER(w.DWORD)
user.IsWindowVisible.argtypes = (w.HWND,)
user.GetClassNameW.argtypes = (w.HWND, w.LPWSTR, ct.c_int)
user.GetForegroundWindow.restype = w.HWND
user.GetWindow.argtypes = (w.HWND, w.UINT)
user.GetWindow.restype = w.HWND
user.SetForegroundWindow.argtypes = (w.HWND,)
user.SetWindowPos.argtypes = (w.HWND, w.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, w.UINT)
user.GetDlgItem.argtypes = (w.HWND, ct.c_int)
user.GetDlgItem.restype = w.HWND
user.GetWindowRect.argtypes = (w.HWND, ct.POINTER(w.RECT))
user.ClientToScreen.argtypes = (w.HWND, ct.POINTER(w.POINT))
user.WindowFromPoint.argtypes = (w.POINT,)
user.WindowFromPoint.restype = w.HWND
user.SendMessageTimeoutW.argtypes = (w.HWND, w.UINT, w.WPARAM, w.LPARAM, w.UINT, w.UINT,
                                    ct.POINTER(ct.c_size_t))
user.SetParent.argtypes = (w.HWND, w.HWND)
user.SetParent.restype = w.HWND
user.GetAncestor.argtypes = (w.HWND, w.UINT)
user.GetAncestor.restype = w.HWND
user.SetWindowLongW.argtypes = (w.HWND, ct.c_int, w.LONG)


class MouseInput(ct.Structure):
    _fields_ = [("x", w.LONG), ("y", w.LONG), ("data", w.DWORD), ("flags", w.DWORD),
                ("time", w.DWORD), ("extra", ct.c_size_t)]


class KeyboardInput(ct.Structure):
    _fields_ = [("virtual_key", w.WORD), ("scan_code", w.WORD), ("flags", w.DWORD),
                ("time", w.DWORD), ("extra", ct.c_size_t)]


class InputData(ct.Union):
    _fields_ = [("mouse", MouseInput), ("keyboard", KeyboardInput)]


class Input(ct.Structure):
    _fields_ = [("kind", w.DWORD), ("data", InputData)]


user.SendInput.argtypes = (w.UINT, ct.POINTER(Input), ct.c_int)


def real_click(point, target, *, flags=(0x0002, 0x0004), hold=0.05):
    previous = w.POINT()
    assert user.GetCursorPos(ct.byref(previous))
    try:
        assert user.SetCursorPos(point.x, point.y) and user.WindowFromPoint(point) == target
        events = (Input * 2)(Input(0, InputData(mouse=MouseInput(flags=flags[0]))),
                             Input(0, InputData(mouse=MouseInput(flags=flags[1]))))
        if hold:
            assert user.SendInput(1, ct.byref(events[0]), ct.sizeof(Input)) == 1
            try:
                time.sleep(hold)
            finally:
                assert user.SendInput(1, ct.byref(events[1]), ct.sizeof(Input)) == 1
        else:
            assert user.SendInput(2, events, ct.sizeof(Input)) == 2
    finally:
        time.sleep(0.05)
        current = w.POINT()
        if user.GetCursorPos(ct.byref(current)) and (current.x, current.y) == (point.x, point.y):
            user.SetCursorPos(previous.x, previous.y)


def activate_fixture(hwnd):
    def wait():
        deadline = time.monotonic() + 0.4
        while time.monotonic() < deadline:
            if user.GetForegroundWindow() == hwnd:
                return True
            time.sleep(0.02)
        return False

    if user.GetForegroundWindow() == hwnd:
        return
    user.SetForegroundWindow(hwnd)
    if wait():
        return
    keep_geometry = 0x0001 | 0x0002 | 0x0010
    assert user.SetWindowPos(hwnd, -1, 0, 0, 0, 0, keep_geometry)
    try:
        point = w.POINT(4, 4)
        if user.ClientToScreen(hwnd, ct.byref(point)) and user.WindowFromPoint(point) == hwnd:
            real_click(point, hwnd)
    finally:
        user.SetWindowPos(hwnd, -2, 0, 0, 0, 0, keep_geometry)
    assert wait(), "Dedicated fixture did not become the foreground window"


def stop(process):
    process.terminate()
    process.wait(timeout=5)
    for stream in (process.stdin, process.stdout, process.stderr):
        if stream is not None:
            stream.close()


def find_window(pid):
    found = []

    @WindowCallback
    def inspect(hwnd, _):
        process = w.DWORD()
        if user.GetWindowThreadProcessId(hwnd, ct.byref(process)) and pid == process.value and user.IsWindowVisible(hwnd):
            name = ct.create_unicode_buffer(64)
            if user.GetClassNameW(hwnd, name, len(name)) and name.value == "Lingxi.ReportFixture.v1":
                found.append(hwnd)
                return False
        return True

    deadline = time.monotonic() + 5
    while not found and time.monotonic() < deadline:
        user.EnumWindows(inspect, 0)
        if not found:
            time.sleep(0.025)
    if not found:
        raise AssertionError("Dedicated report fixture did not create its window")
    return found[0]


class SkillDesktopTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.fixture = subprocess.Popen([FIXTURE, temp.name, "normal"])
        self.addCleanup(stop, self.fixture)
        self.window = find_window(self.fixture.pid)
        self.worker = subprocess.Popen([WORKER], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                       encoding="utf-8", creationflags=subprocess.CREATE_NO_WINDOW)
        self.addCleanup(stop, self.worker)
        self.events = queue.Queue()
        threading.Thread(target=self.read, daemon=True).start()
        self.target = {"kind": "desktop", "image": str(FIXTURE), "className": "Lingxi.ReportFixture.v1"}

    def read(self):
        for line in self.worker.stdout:
            self.events.put(json.loads(line))

    def command(self, command, request_id, **body):
        request = {"schemaVersion": 1, "command": command, "requestId": request_id, **body}
        self.worker.stdin.write(json.dumps(request, ensure_ascii=False) + "\n")
        self.worker.stdin.flush()
        return self.events.get(timeout=5)

    def action(self, action, locator, **body):
        return self.command("skillAction", action, target=self.target, action=action,
                            locator=locator, mode="background", **body)

    def test_background_fill_round_trips_without_changing_the_other_foreground_window(self):
        other_directory = tempfile.TemporaryDirectory()
        self.addCleanup(other_directory.cleanup)
        other = subprocess.Popen([FIXTURE, other_directory.name, "normal"])
        self.addCleanup(stop, other)
        other_window = find_window(other.pid)
        activate_fixture(other_window)
        self.assertEqual(user.GetForegroundWindow(), other_window)

        self.target["hwnd"] = str(self.window)
        date = {"kind": "uia", "controlType": "Edit", "automationId": "1001"}
        fill = self.action("fill", date, value="2026-11-27")
        self.assertEqual((fill["event"], fill.get("status")), ("skillActionResult", "ok"), fill)
        self.assertEqual(user.GetForegroundWindow(), other_window, f"Target HWND: {self.window}")
        outcome = self.action("read", date)
        self.assertEqual(outcome.get("value"), "2026-11-27", outcome)
        self.assertEqual(self.action("copy", date).get("value"), "2026-11-27")
        self.assertEqual(self.action("paste", date, value="2026-11-28").get("value"), "2026-11-28")
        native = user.GetDlgItem(self.window, 1001)
        self.assertTrue(user.SendMessageTimeoutW(native, 0x00B1, 0, -1, 2, 500, ct.byref(ct.c_size_t())))
        after_key = self.action("keys", date, keys=["Delete"])
        self.assertEqual(after_key.get("status"), "ok", after_key)
        self.assertEqual(self.action("read", date).get("value"), "")
        self.assertEqual(user.GetForegroundWindow(), other_window, f"Target HWND: {self.window}")

    def test_background_click_is_delivered_and_unknown_targets_are_blocked(self):
        self.target["hwnd"] = str(self.window)
        button = {"kind": "uia", "controlType": "Button", "automationId": "1003"}
        before = w.POINT()
        self.assertTrue(user.GetCursorPos(ct.byref(before)))
        click = self.action("click", button)
        self.assertEqual((click["event"], click.get("status")), ("skillActionResult", "ok"), click)
        after = w.POINT()
        self.assertTrue(user.GetCursorPos(ct.byref(after)))
        self.assertEqual((after.x, after.y), (before.x, before.y))
        result = {"kind": "uia", "controlType": "Text", "automationId": "1004"}
        self.assertEqual(self.action("wait", result, value="1|").get("status"), "ok")

        self.target["className"] = "IncorrectFixtureClass"
        outcome = self.action("click", button)
        self.assertEqual((outcome["event"], outcome.get("status")), ("skillActionResult", "blocked"), outcome)

    def test_new_pointer_motion_is_preserved_during_background_click(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        receiver = subprocess.Popen([FIXTURE, folder.name, "slow-pointer"])
        self.addCleanup(stop, receiver)
        window = find_window(receiver.pid)
        self.target["hwnd"] = str(window)
        button = user.GetDlgItem(window, 1003)
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(bounds)))
        aim = ((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2)
        latest = (aim[0] + 18, aim[1] + 6)
        previous = w.POINT()
        self.assertTrue(user.GetCursorPos(ct.byref(previous)))
        moved = threading.Event()

        def simulate_later_movement():
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                point = w.POINT()
                if user.GetCursorPos(ct.byref(point)) and (point.x, point.y) == aim:
                    if user.SetCursorPos(*latest):
                        moved.set()
                    return
                time.sleep(0.004)

        mover = threading.Thread(target=simulate_later_movement, daemon=True)
        try:
            if (previous.x, previous.y) == aim:
                self.assertTrue(user.SetCursorPos(aim[0] - 4, aim[1]))
            mover.start()
            locator = {"kind": "uia", "controlType": "Button", "automationId": "1003"}
            outcome = self.action("click", locator)
            self.assertEqual(outcome.get("status"), "ok", outcome)
            self.assertTrue(moved.wait(1), "Fixture did not simulate a newer pointer position")
            after = w.POINT()
            self.assertTrue(user.GetCursorPos(ct.byref(after)))
            self.assertEqual((after.x, after.y), latest)
            status = {"kind": "uia", "controlType": "Text", "automationId": "1004"}
            self.assertEqual(self.action("wait", status, value="1|").get("status"), "ok")
        finally:
            mover.join(3)
            current = w.POINT()
            if user.GetCursorPos(ct.byref(current)) and (current.x, current.y) == latest:
                user.SetCursorPos(previous.x, previous.y)

    def test_visual_read_only_prints_the_selected_root(self):
        self.target["hwnd"] = str(self.window)
        outcome = self.action("read", {"kind": "screenshot"})
        self.assertEqual((outcome["event"], outcome.get("status")), ("skillActionResult", "ok"), outcome)
        self.assertTrue(outcome.get("value"), outcome)

    def test_possible_submissions_require_explicit_approval(self):
        self.target["hwnd"] = str(self.window)
        date = {"kind": "uia", "controlType": "Edit", "automationId": "1001"}
        enter = self.action("keys", date, keys=["Enter"])
        self.assertEqual((enter.get("status"), enter.get("reason")), ("blocked", "submitApprovalRequired"), enter)
        point = self.action("click", {"kind": "point", "x": 2, "y": 2, "width": 1, "height": 1})
        self.assertEqual((point.get("status"), point.get("reason")), ("blocked", "submitApprovalRequired"), point)

    def test_records_labeled_button_and_verified_result_selector(self):
        activate_fixture(self.window)
        self.assertEqual(user.GetForegroundWindow(), self.window)
        ready = self.command("recordSkillDesktop", "record", windows=[{
            **self.target, "hwnd": str(self.window), "title": "Lingxi Report Fixture",
        }])
        self.assertEqual(ready["event"], "skillRecordingReady", ready)
        time.sleep(0.9)
        button = user.GetDlgItem(self.window, 1003)
        rect = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(rect)))
        real_click(w.POINT((rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2), button)
        queued = self.events.get(timeout=5)
        self.assertEqual((queued["event"], queued["action"], queued["label"]), ("skillRecorded", "click", "Query"), queued)
        self.assertEqual(queued.get("verifyLocator", {}).get("automationId"), "1004", queued)
        self.assertEqual(queued.get("resultEvidence"), {"kind": "changed", "locator": queued["verifyLocator"]}, queued)
        stopped = self.command("stopSkillRecording", "stop")
        self.assertEqual((stopped["event"], stopped["requestId"]), ("skillRecordingStopped", "stop"))

    def test_records_user_selection_and_reads_exact_state_without_text_value(self):
        activate_fixture(self.window)
        region = user.GetDlgItem(self.window, 1002)
        bounds = w.RECT()
        reply = ct.c_size_t()
        self.assertTrue(user.SendMessageTimeoutW(region, 0x0198, 0, ct.addressof(bounds), 2, 300, ct.byref(reply)))
        point = w.POINT((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2)
        self.assertTrue(user.ClientToScreen(region, ct.byref(point)))

        self.begin_recording()
        time.sleep(0.9)
        real_click(point, region)
        recorded = self.events.get(timeout=5)
        captured, _ = self.recorded_clicks()
        self.assertEqual(captured, [])
        self.assertEqual(recorded.get("action"), "click", recorded)
        self.assertNotIn("submitCandidate", recorded)
        self.assertNotIn("resultEvidence", recorded)
        evidence = recorded.get("selectionEvidence")
        self.assertIsNotNone(evidence, recorded)
        verifier = recorded["locator"] | {"readMode": "selectionState"}
        self.assertEqual(verifier.get("controlType"), "ListItem")
        self.assertEqual(evidence, {"locator": verifier, "state": "selected"})
        self.assertEqual(self.action("read", verifier).get("value"), "selected")
        self.assertEqual(self.action("click", verifier).get("reason"), "invalidActionContract")

        self.assertTrue(user.SendMessageTimeoutW(region, 0x0186, 1, 0, 2, 300, ct.byref(reply)))
        self.assertEqual(self.action("read", verifier).get("value"), "unselected")
        still_unselected = self.action("wait", verifier, value="selected")
        self.assertEqual((still_unselected.get("status"), still_unselected.get("reason")),
                         ("blocked", "conditionNotObserved"))
        self.assertEqual(self.action("click", recorded["locator"]).get("status"), "ok")
        self.assertEqual(self.action("wait", verifier, value="selected").get("value"), "selected")

    def test_records_unknown_result_as_exact_echo_of_a_prior_fill_without_recording_its_value(self):
        activate_fixture(self.window)
        result_control = user.GetDlgItem(self.window, 1004)
        query = user.GetDlgItem(self.window, 1003)
        edit = user.GetDlgItem(self.window, 1001)
        reply = ct.c_size_t()

        def set_text(control, text):
            buffer = ct.create_unicode_buffer(text)
            self.assertTrue(user.SendMessageTimeoutW(control, 0x000C, 0, ct.addressof(buffer), 2, 300, ct.byref(reply)))

        def get_text(control):
            buffer = ct.create_unicode_buffer(120)
            self.assertTrue(user.SendMessageTimeoutW(control, 0x000D, len(buffer), ct.addressof(buffer), 2,
                                                     300, ct.byref(reply)))
            return buffer.value

        def take(action):
            while True:
                try:
                    item = self.events.get(timeout=5)
                except queue.Empty:
                    captured, terminal = self.recorded_clicks()
                    self.fail(f"Expected {action}: {captured}, {terminal}")
                if item.get("action") != "hover":
                    self.assertEqual(item.get("action"), action, item)
                    return item

        def process_entry(receipt):
            previous = get_text(result_control)
            self.click_fixture_button(hold=0.08)
            deadline = time.monotonic() + 0.2
            while get_text(result_control) == previous and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertNotEqual(get_text(result_control), previous, "The fixture click did not update the result control")
            set_text(result_control, receipt)
            return take("click")

        set_text(query, "Process entry")
        self.begin_recording()
        time.sleep(0.9)
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(edit, ct.byref(bounds)))
        real_click(w.POINT(bounds.left + 5, (bounds.top + bounds.bottom) // 2), edit, hold=0.08)
        take("click")
        time.sleep(0.5)
        sample = "QX71105"
        events = (Input * (len(sample) * 2))(*(Input(1, InputData(keyboard=KeyboardInput(0, ord(character), flags)))
                                              for character in sample for flags in (4, 6)))
        self.assertEqual(user.SendInput(len(events), events, ct.sizeof(Input)), len(events))
        field = take("fill")
        time.sleep(1.0)
        echo = get_text(edit)
        self.assertEqual(echo, sample)

        click = process_entry(echo)
        self.assertEqual(click.get("label"), "Process entry")
        locator = {"kind": "uia", "controlType": "Text", "automationId": "1004"}
        self.assertEqual(click.get("resultEvidence"), {"locator": locator, "kind": "field",
                                                     "fieldLocator": field["locator"], "contains": False}, click)
        time.sleep(0.9)
        prefixed = process_entry(f"Reference {echo}")
        self.assertEqual(prefixed.get("resultEvidence"), {"locator": locator, "kind": "changed"}, prefixed)
        captured, _ = self.recorded_clicks()
        self.assertEqual(captured, [])
        self.assertNotIn(echo, json.dumps([field, click, prefixed], ensure_ascii=False))

    def test_recommends_only_exact_positive_status_without_recording_other_result_text(self):
        activate_fixture(self.window)
        result_control = user.GetDlgItem(self.window, 1004)
        locator = {"kind": "uia", "controlType": "Text", "automationId": "1004"}
        synthetic_baseline = "Private baseline fixture value"

        def set_result(text):
            buffer = ct.create_unicode_buffer(text)
            self.assertTrue(user.SendMessageTimeoutW(result_control, 0x000C, 0, ct.addressof(buffer), 2, 300,
                                                     ct.byref(ct.c_size_t())))

        scenarios = (
            (synthetic_baseline, "Saved", True),
            (synthetic_baseline, "Saved confidential fixture reference", False),
            (synthetic_baseline, "已提交", True),
            ("Saved", "Saved", False),
        )
        for baseline, rendered_status, recommend in scenarios:
            with self.subTest(baseline=baseline, rendered_status=rendered_status):
                set_result(baseline)
                self.begin_recording()
                time.sleep(0.9)
                self.click_fixture_button()
                buffer = ct.create_unicode_buffer(100)
                deadline = time.monotonic() + 0.2
                while time.monotonic() < deadline:
                    self.assertTrue(user.SendMessageTimeoutW(result_control, 0x000D, len(buffer), ct.addressof(buffer), 2,
                                                             300, ct.byref(ct.c_size_t())))
                    if "|" in buffer.value:
                        break
                    time.sleep(0.01)
                self.assertIn("|", buffer.value, "The fixture click did not update the result control")
                set_result(rendered_status)
                recorded = self.events.get(timeout=5)
                captured, _ = self.recorded_clicks()
                self.assertEqual(captured, [])
                self.assertNotIn(synthetic_baseline, json.dumps(recorded, ensure_ascii=False))
                if baseline == rendered_status:
                    self.assertNotIn("verifyLocator", recorded)
                else:
                    self.assertEqual(recorded.get("verifyLocator"), locator, recorded)
                if recommend:
                    self.assertEqual(recorded.get("resultEvidence"),
                                     {"locator": locator, "kind": "status", "text": rendered_status}, recorded)
                    self.assertEqual(self.action("read", locator).get("value"), rendered_status)
                else:
                    if baseline == rendered_status:
                        self.assertNotIn("resultEvidence", recorded)
                    else:
                        self.assertEqual(recorded.get("resultEvidence"), {"locator": locator, "kind": "changed"})
                    self.assertNotIn(rendered_status, json.dumps(recorded, ensure_ascii=False))

    def recorded_clicks(self):
        self.worker.stdin.write(json.dumps({"schemaVersion": 1, "command": "stopSkillRecording", "requestId": "stop"}) + "\n")
        self.worker.stdin.flush()
        captured = []
        while True:
            event = self.events.get(timeout=6)
            if event.get("event") == "skillRecordingStopped":
                self.assertEqual(event["requestId"], "stop", event)
                return captured, event
            if event.get("action") == "click":
                captured.append(event)

    def begin_recording(self, **options):
        window = self.target | {"hwnd": str(self.window), "title": "Lingxi Report Fixture"}
        ready = self.command("recordSkillDesktop", "record", windows=[window], **options)
        self.assertEqual(ready["event"], "skillRecordingReady", ready)
        self.assertEqual(ready["higherIntegrityTargets"], 0, ready)

    def click_fixture_button(self, **options):
        button = user.GetDlgItem(self.window, 1003)
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(bounds)))
        real_click(w.POINT((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2), button, **options)

    def test_records_click_after_selected_window_changes_its_caption(self):
        activate_fixture(self.window)
        self.begin_recording()
        caption = ct.create_unicode_buffer("Lingxi Report Fixture - changed view")
        self.assertTrue(user.SendMessageTimeoutW(self.window, 0x000C, 0, ct.addressof(caption), 2, 500,
                                                ct.byref(ct.c_size_t())))
        self.click_fixture_button()
        captured, _ = self.recorded_clicks()
        self.assertEqual([row["label"] for row in captured], ["Query"], captured)

    def test_records_first_click_that_activates_the_selected_window(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        other = subprocess.Popen([FIXTURE, directory.name, "normal"])
        self.addCleanup(stop, other)
        other_window = find_window(other.pid)
        activate_fixture(other_window)
        self.begin_recording()
        keep_geometry = 0x0001 | 0x0002 | 0x0010
        self.assertTrue(user.SetWindowPos(self.window, -1, 0, 0, 0, 0, keep_geometry))
        self.addCleanup(user.SetWindowPos, self.window, -2, 0, 0, 0, 0, keep_geometry)
        self.assertEqual(user.GetForegroundWindow(), other_window)
        self.click_fixture_button()
        self.assertEqual(user.GetForegroundWindow(), self.window)
        captured, _ = self.recorded_clicks()
        self.assertEqual([row["label"] for row in captured], ["Query"], captured)

    def test_records_same_process_owned_dialog_and_its_dismissal(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        owner = subprocess.Popen([FIXTURE, directory.name, "owned-dialog"])
        self.addCleanup(stop, owner)
        self.window = find_window(owner.pid)
        activate_fixture(self.window)
        self.begin_recording()

        def find_popup():
            found = []

            @WindowCallback
            def inspect(candidate, _):
                if user.GetWindow(candidate, 4) == self.window and user.IsWindowVisible(candidate):
                    child = user.GetDlgItem(candidate, 1) or user.GetDlgItem(candidate, 2)
                    if child and user.IsWindowVisible(child):
                        found.append((candidate, child))
                        return False
                return True

            deadline = time.monotonic() + 2
            while time.monotonic() < deadline:
                user.EnumWindows(inspect, 0)
                if found:
                    return found[0]
                time.sleep(0.02)
            self.fail("No synthetic owned dialog was shown")

        self.click_fixture_button()
        popup, button = find_popup()
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(bounds)))
        real_click(w.POINT((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2), button)
        captured, terminal = self.recorded_clicks()
        self.assertEqual(len(captured), 2, captured)
        self.assertEqual(captured[1]["target"]["ownerClassName"], self.target["className"])
        self.assertEqual(captured[1]["target"]["title"], "Lingxi Fixture Dialog")
        self.assertTrue(captured[1]["submitCandidate"])
        self.assertEqual(terminal["stats"]["pointerDown"], 2)

        self.click_fixture_button()
        popup, _ = find_popup()
        locator = {"kind": "screenshot"}
        target = captured[1]["target"] | {"hwnd": str(popup)}
        confirmed = self.command("skillAction", "popup", target=target, action="read", locator=locator, mode="background")
        self.assertEqual(confirmed["status"], "ok", confirmed)
        rejected = self.command("skillAction", "wrongOwner", target=target | {"ownerClassName": "UnrelatedOwner"},
                                action="read", locator=locator, mode="background")
        self.assertEqual(rejected["status"], "blocked", rejected)

    def test_empty_stop_reports_scoped_event_counts(self):
        self.begin_recording()
        captured, terminal = self.recorded_clicks()
        self.assertEqual(captured, [])
        self.assertEqual(terminal["stats"]["events"], 0)
        self.assertEqual(terminal["stats"]["pointerDown"], 0)
        self.assertEqual(terminal["stats"]["keyboardDown"], 0)

    def test_clicks_on_embedded_separate_process_are_recorded_and_bound(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        renderer = subprocess.Popen([FIXTURE, directory.name, "normal"])
        self.addCleanup(stop, renderer)
        hosted = find_window(renderer.pid)
        user.SetWindowLongW(hosted, -16, 0x50000000)
        user.SetParent(hosted, self.window)
        self.assertEqual(user.GetAncestor(hosted, 2), self.window)
        self.assertTrue(user.SetWindowPos(hosted, 0, 40, 20, 405, 330, 0x0040))
        activate_fixture(self.window)
        self.begin_recording()
        button = user.GetDlgItem(hosted, 1003)
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(bounds)))
        real_click(w.POINT((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2), button)
        captured, terminal = self.recorded_clicks()
        self.assertEqual(len(captured), 1, (captured, terminal))
        locator = captured[0]["locator"]
        self.assertEqual(locator["kind"], "hostedPoint")
        self.assertEqual(locator["receiverClass"], "Button")
        self.assertEqual(terminal["stats"]["hostedClicks"], 1)
        self.target["hwnd"] = str(self.window)
        rejected = self.action("click", locator | {"receiverClass": "Unrelated"}, approved=True)
        self.assertEqual(rejected["status"], "blocked", rejected)
        replayed = self.action("click", locator, approved=True)
        self.assertEqual(replayed["status"], "ok", replayed)
        result_window = user.GetDlgItem(hosted, 1004)
        result = ct.create_unicode_buffer(100)
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            sent = user.SendMessageTimeoutW(result_window, 0x000D, len(result), ct.addressof(result), 2, 300,
                                            ct.byref(ct.c_size_t()))
            if sent and result.value.startswith("2|"):
                break
            time.sleep(0.025)
        self.assertTrue(result.value.startswith("2|"), result.value)

    def test_right_click_is_recorded(self):
        activate_fixture(self.window)
        self.begin_recording()
        self.click_fixture_button(flags=(0x0008, 0x0010), hold=0.05)
        captured, terminal = self.recorded_clicks()
        self.assertEqual([row["locator"].get("button") for row in captured], ["right"], terminal)

    def test_mouse_polling_can_record_when_mouse_hook_is_not_installed(self):
        activate_fixture(self.window)
        self.begin_recording(mouseMode="poll")
        self.click_fixture_button(hold=0.10)
        captured, terminal = self.recorded_clicks()
        self.assertEqual([row["label"] for row in captured], ["Query"], terminal)
        self.assertEqual(terminal["stats"]["hookPointerDown"], 0)
        self.assertEqual(terminal["stats"]["polledPointerDown"], 1)

    def test_unselected_window_only_contributes_anonymous_event_count(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        other = subprocess.Popen([FIXTURE, directory.name, "normal"])
        self.addCleanup(stop, other)
        outside = find_window(other.pid)
        activate_fixture(outside)
        self.begin_recording()
        button = user.GetDlgItem(outside, 1003)
        bounds = w.RECT()
        self.assertTrue(user.GetWindowRect(button, ct.byref(bounds)))
        real_click(w.POINT((bounds.left + bounds.right) // 2, (bounds.top + bounds.bottom) // 2), button)
        captured, terminal = self.recorded_clicks()
        self.assertEqual(captured, [])
        self.assertEqual(terminal["stats"]["hookPointerDown"], 1)
        self.assertEqual(terminal["stats"]["outsidePointerDown"], 1)


if __name__ == "__main__":
    unittest.main()
