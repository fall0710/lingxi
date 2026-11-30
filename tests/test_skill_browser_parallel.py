from concurrent.futures import ThreadPoolExecutor
import contextlib
import http.server
import os
from pathlib import Path
import tempfile
import threading
import time
import unittest

from lingxi_skill.browser import BrowserAdapter
from test_skill_browser import Fixture


@unittest.skipUnless(os.name == "nt" and os.environ.get("LINGXI_GUI_ACCEPTANCE") == "1",
                     "requires an interactive Windows desktop")
class BrowserParallelAcceptance(unittest.TestCase):
    def test_headed_browser_preserves_another_app_focus_cursor_and_input(self):
        import tkinter as tk
        import win32api
        import win32gui

        with contextlib.ExitStack() as resources:
            server = resources.enter_context(http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture))
            threading.Thread(target=server.serve_forever, daemon=True).start()
            resources.callback(server.shutdown)
            temp = resources.enter_context(tempfile.TemporaryDirectory())
            browser = BrowserAdapter(Path(temp) / "browser")
            resources.callback(browser.close, True)
            url = f"http://127.0.0.1:{server.server_port}/handoff"
            target = {"kind": "browser", "url": url}
            browser.open(url)

            editor = tk.Tk()
            resources.callback(editor.destroy)
            editor.title("Lingxi synthetic parallel editor")
            entry = tk.Entry(editor)
            entry.pack()
            editor.update()
            entry.focus_force()
            editor.update()
            editor_window = win32gui.GetAncestor(editor.winfo_id(), 2)
            expected_foreground = win32gui.GetForegroundWindow()
            self.assertTrue(expected_foreground)
            def desktop_sample():
                return win32gui.GetForegroundWindow(), win32api.GetCursorPos(), win32api.GetLastInputInfo()

            samples = [desktop_sample()]

            def exercise():
                args = (
                    ("#batch", "fill", "PARALLEL-17", {}),
                    ("#details", "hover", None, {}),
                    ("#notes", "fill", "confirmed by test", {}),
                    ("#commit", "click", None, {"action": "submit"}),
                    ("#outcome", "read", None, {}),
                )
                return [browser.perform(target, {"locator": {"selector": selector}, **step}, action, value)
                        for selector, action, value, step in args]

            with ThreadPoolExecutor() as pool:
                job = pool.submit(exercise)
                deadline = time.monotonic() + 15
                while not job.done() and time.monotonic() < deadline:
                    samples.append(desktop_sample())
                    entry.event_generate("<KeyPress>", keysym="x", when="tail")
                    editor.update()
                    time.sleep(0.01)
                outcome = job.result(timeout=1)
            self.assertGreater(len(samples), 3)
            self.assertEqual(outcome, [{"status": "ok"}] * 4 +
                             [{"status": "ok", "value": "PARALLEL-17 | confirmed by test | 1"}])
            self.assertEqual({focus for focus, _, _ in samples}, {expected_foreground})
            cursor_changes = [(before, after) for before, after in zip(samples, samples[1:])
                              if before[1] != after[1]]
            self.assertTrue(all(before[2] != after[2] for before, after in cursor_changes), cursor_changes)
            self.assertEqual(entry.get(), "x" * (len(samples) - 1))
            print(f"Browser background evidence: {len(samples)} focus/cursor samples, "
                  f"{len(cursor_changes)} cursor changes tied to active input, "
                  f"{len(samples) - 1} synthetic keyed edits. "
                  f"Synthetic editor foreground: {editor_window == expected_foreground}. "
                  f"Readback {outcome[-1]['value']}.")


if __name__ == "__main__":
    unittest.main()
