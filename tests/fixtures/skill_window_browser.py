"""Drive an isolated loopback page while Qt tests the production Skill bridge."""

import http.server
import json
from pathlib import Path
import sys
import threading

from playwright.sync_api import sync_playwright


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tests.test_skill_browser import APPLICATION, Fixture


class UnfamiliarFixture(Fixture):
    def do_GET(self):
        content = APPLICATION.decode().replace('Batch reference', '资料锚记')
        content = content.replace('id="batch"', 'id="batch" aria-label="纹序针"')
        content = content.replace('Packaging notes', '弧面索').replace('File handoff', '合拢')
        content = content.replace('<form id="handoff">', '''<form id="handoff"><fieldset><legend>回纹门</legend>
            <div role="listbox"><button id="pick-plane" type="button" role="option" aria-selected="false"
            onclick="this.dataset.picks=String(Number(this.dataset.picks || 0)+1);
            this.setAttribute('aria-selected', String(this.getAttribute('aria-selected') !== 'true'));">照片层</button></div>''')
        content = content.replace('</form><a', '</fieldset></form><a')
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.end_headers()
        self.wfile.write(content.encode())


def reply(value):
    sys.stdout.write(json.dumps(value) + "\n")
    sys.stdout.flush()


def browser_for(profile, api):
    port, endpoint = (profile / "DevToolsActivePort").read_text(encoding="ascii").splitlines()[:2]
    return api.chromium.connect_over_cdp(f"ws://127.0.0.1:{int(port)}{endpoint}", timeout=4000)


def run(profile):
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), UnfamiliarFixture) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        url = f"http://127.0.0.1:{server.server_port}/handoff"
        reply({"url": url})
        with sync_playwright() as api:
            try:
                for command in sys.stdin:
                    try:
                        browser = browser_for(profile, api)
                        pages = [page for context in browser.contexts for page in context.pages if page.url == url]
                        if len(pages) != 1:
                            raise RuntimeError("Expected exactly one synthetic test page")
                        page = pages[0]
                        option = page.locator("#pick-plane")
                        if command.strip() == "demonstrate":
                            option.click(timeout=3000)
                            page.wait_for_timeout(500)
                            page.locator("#batch").fill("DEMONSTRATION-BATCH", timeout=3000)
                            page.locator("#notes").fill("DEMONSTRATION notes", timeout=3000)
                            page.locator("#commit").click(timeout=3000)
                        elif command.strip() in ("reset", "resetSelected"):
                            page.reload(wait_until="domcontentloaded", timeout=3000)
                            if command.strip() == "resetSelected":
                                option.evaluate("element => element.setAttribute('aria-selected', 'true')")
                        result = {
                            "batch": page.locator("#batch").input_value(timeout=3000),
                            "notes": page.locator("#notes").input_value(timeout=3000),
                            "outcome": page.locator("#outcome").text_content(timeout=3000),
                            "selected": option.get_attribute("aria-selected") == "true",
                            "picks": int(option.get_attribute("data-picks") or "0"),
                        }
                        browser.close()
                        reply(result)
                    except Exception as error:
                        reply({"error": str(error)})
            finally:
                if (profile / "DevToolsActivePort").is_file():
                    try:
                        browser = browser_for(profile, api)
                        browser.new_browser_cdp_session().send("Browser.close")
                    except Exception:
                        pass
                server.shutdown()
                thread.join()


if __name__ == "__main__":
    run(Path(sys.argv[1]))
