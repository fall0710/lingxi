"""Opt-in native Skill read against an isolated Excel process and a generated workbook."""

import csv
import ctypes as ct
from ctypes import wintypes as w
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

user = ct.WinDLL("user32", use_last_error=True)
user.GetWindowThreadProcessId.argtypes = w.HWND, ct.POINTER(w.DWORD)
user.GetForegroundWindow.restype = w.HWND
user.SetForegroundWindow.argtypes = (w.HWND,)
user.IsIconic.argtypes = (w.HWND,)
user.IsWindowEnabled.argtypes = (w.HWND,)
user.IsWindowVisible.argtypes = (w.HWND,)
user.GetLastActivePopup.argtypes = (w.HWND,)
user.GetLastActivePopup.restype = w.HWND


def excel_processes():
    output = subprocess.check_output(["tasklist", "/FI", "IMAGENAME eq EXCEL.EXE", "/FO", "CSV", "/NH"])
    return {int(row[1]) for row in csv.reader(io.StringIO(output.decode("ascii", errors="ignore")))
            if len(row) >= 2 and row[0].casefold() == "excel.exe"}


def protocol_read(worker, target, locator, mode):
    request = {
        "schemaVersion": 1, "requestId": "synthetic-excel-read", "command": "skillAction", "target": target,
        "action": "copy", "locator": locator, "mode": mode,
    }
    result = subprocess.run([worker], input=json.dumps(request) + "\n", capture_output=True, encoding="utf-8",
                            timeout=7, check=True, creationflags=subprocess.CREATE_NO_WINDOW)
    return json.loads(result.stdout)


def verify(worker, excel_exe):
    from openpyxl import Workbook
    from win32com.client import DispatchEx

    original_processes = excel_processes()
    workbook = None
    owned = False
    with tempfile.TemporaryDirectory(prefix="lingxi-synthetic-excel-") as temp:
        path = Path(temp) / "Synthetic.xlsx"
        sample = "LINGXI-TEST-CELL-742"
        source = Workbook()
        source.active["A1"] = sample
        source.save(path)
        source.close()

        app = DispatchEx("Excel.Application")
        try:
            hwnd = int(app.Hwnd)
            process = w.DWORD()
            if not user.GetWindowThreadProcessId(hwnd, ct.byref(process)) or process.value in original_processes:
                raise RuntimeError("Excel did not open a distinct process; existing workbooks were untouched")
            owned = True
            app.AutomationSecurity = 3
            app.DisplayAlerts = False
            app.AskToUpdateLinks = False
            workbook = app.Workbooks.Open(str(path), 0, True)
            if Path(workbook.FullName).resolve() != path.resolve():
                raise RuntimeError("Excel did not open the generated workbook")
            workbook.Worksheets(1).Range("A1").Select()
            app.Visible = True
            hwnd = int(app.Hwnd)
            current = w.DWORD()
            if not user.GetWindowThreadProcessId(hwnd, ct.byref(current)) or current.value != process.value:
                raise RuntimeError("Excel workbook did not retain the isolated process")
            target = {"kind": "desktop", "image": str(excel_exe), "className": "XLMAIN", "hwnd": str(hwnd)}

            user.SetForegroundWindow(hwnd)
            end = time.monotonic() + 2
            while time.monotonic() < end and user.GetForegroundWindow() != hwnd:
                time.sleep(0.025)
            locators = [
                ({"kind": "uia", "controlType": "DataItem", "automationId": "A1"}, "background"),
                ({"kind": "uia", "controlType": "DataItem", "name": "A1"}, "background"),
                ({"kind": "focusedCell"}, "foreground"),
            ]
            reasons = []
            for locator, mode in locators:
                outcome = protocol_read(worker, target, locator, mode)
                if outcome.get("status") == "ok" and outcome.get("value") == sample:
                    selector = next((name for name in ("automationId", "name") if name in locator), locator["kind"])
                    print(f"Isolated Excel synthetic A1 verified through {selector} ({mode})")
                    return
                reasons.append(str(outcome.get("reason", "differentValue")))
            popup = user.GetLastActivePopup(hwnd)
            state = {"enabled": bool(user.IsWindowEnabled(hwnd)), "minimized": bool(user.IsIconic(hwnd)),
                     "ownedPopup": bool(popup and popup != hwnd and user.IsWindowVisible(popup))}
            raise AssertionError(f"Excel did not expose synthetic A1 through these UIA routes: {reasons}. Window state: {state}")
        finally:
            if owned:
                if workbook is not None:
                    workbook.Close(False)
                app.Quit()


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: test_skill_excel.py <worker-exe> <excel-exe>")
    verify(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
