import contextlib
import http.server
import json
from pathlib import Path
import tempfile
import threading
import unittest

from lingxi_skill.browser import BrowserAdapter, _BrowserRuntime, _browser_environment


APPLICATION = b'''<!doctype html><meta charset="utf-8"><title>Inventory handoff</title>
<form id="handoff"><label for="batch">Batch reference</label>
<input id="batch" autocomplete="off"><label for="notes">Packaging notes</label>
<textarea id="notes"></textarea>
<label for="dest">Placement</label><select id="dest"><option value="N-1">North rack</option>
<option value="S-1">South rack</option></select>
<button id="details" type="button">Packing guide</button>
<button id="commit" type="submit">File handoff</button>
<button id="spaCommit" type="button">&#25552;&#20132;&#30003;&#35831;</button>
<div id="outcome" aria-live="polite" aria-label="&#22238;&#25191;&#20869;&#23481;">No record</div>
<input id="passphrase" type="password" aria-label="Password">
<button type="button" class="duplicate">One</button>
<button type="button" class="duplicate">Two</button>
</form><a id="next" href="/catalogue">Review inventory</a>
<div id="scroller" style="height:30px; overflow:auto"><div style="height:400px">Packing rows</div></div>
<button type="button" id="parcel">Parcel</button><button type="button" id="dock">Dock</button>
<output id="placed">Unplaced</output><button type="button" id="inspection">Inspection</button><script>
let count = 0;
const details = document.querySelector('#details');
details.addEventListener('pointerenter', () => details.dataset.revealed = 'yes');
document.querySelector('#spaCommit').addEventListener('click', () => document.querySelector('#outcome').textContent = 'SPA committed');
document.querySelector('form').addEventListener('submit', event => {
  event.preventDefault();
  count += 1;
  document.querySelector('#outcome').textContent =
    `${document.querySelector('#batch').value} | ${document.querySelector('#notes').value} | ${count}`;
});
let moving = false;
document.querySelector('#parcel').addEventListener('pointerdown', () => moving = true);
document.querySelector('#dock').addEventListener('pointerup', () => {
  if (moving) document.querySelector('#placed').value = 'Placed';
  moving = false;
});
document.querySelector('#inspection').addEventListener('dblclick', event => {
  event.target.dataset.open = 'yes';
});
</script>'''


class Fixture(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.end_headers()
        self.wfile.write(APPLICATION)

    def log_message(self, *args):
        pass


class BrowserAdapterTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.resources = contextlib.ExitStack()
        cls.addClassCleanup(cls.resources.close)
        cls.server = cls.resources.enter_context(http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture))
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.resources.callback(cls.server.shutdown)
        cls.url = f"http://127.0.0.1:{cls.server.server_port}/handoff"
        cls.profile = Path(cls.resources.enter_context(tempfile.TemporaryDirectory())) / "browser"
        cls.browser = _BrowserRuntime(cls.profile, headless=True)
        cls.resources.callback(cls.browser.close, True)

    def setUp(self):
        self.browser.open(self.url)
        self.target = {"kind": "browser", "url": self.url}
        self.addCleanup(self.browser.record_stop)

    def act(self, selector, operation, value=None, **step):
        response = self.browser.perform(self.target, {"locator": {"selector": selector}, **step}, operation, value)
        self.assertEqual(response["status"], "ok", response)
        return response.get("value")

    def test_record_and_replay_new_local_values(self):
        self.browser.record_start()
        self.act("#details", "hover")
        self.act("#details[data-revealed=yes]", "wait")
        self.browser._call(lambda: self.browser._primary.wait_for_timeout(350))
        self.act("#batch", "fill", "PRIVATE-REFERENCE")
        self.act("#notes", "fill", "INTERNAL CONTENT")
        self.act("#commit", "click", action="submit")
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["hover", "fill", "fill", "click"])
        self.assertTrue(events[-1]["submitCandidate"])
        self.assertEqual({event["target"]["url"] for event in events}, {self.url})
        self.assertEqual(sorted(event["eventTime"] for event in events), [event["eventTime"] for event in events])
        evidence = events[-1]["resultEvidence"]
        self.assertEqual(evidence["kind"], "field")
        self.assertEqual(evidence["fieldLocator"], events[1]["locator"])
        self.assertTrue(evidence["contains"])
        self.assertEqual(self.browser.perform(self.target, {"locator": evidence["locator"]}, "read"),
                         {"status": "ok", "value": "PRIVATE-REFERENCE | INTERNAL CONTENT | 1"})
        recording = json.dumps(events, ensure_ascii=False)
        self.assertNotIn("PRIVATE-REFERENCE", recording)
        self.assertNotIn("INTERNAL CONTENT", recording)

        self.browser.open(self.url)
        values = {"Batch reference": "SHIP-27", "Packaging notes": "fragile"}
        for event in events:
            operation = event["action"]
            step = dict(event)
            if event.get("submitCandidate"):
                self.assertEqual(self.act("#outcome", "read"), "No record")
                step["action"] = "submit"
            result = self.browser.perform(self.target, step, operation, values.get(event["label"]))
            self.assertEqual(result["status"], "ok", result)
        self.assertEqual(self.act("#outcome", "read"), "SHIP-27 | fragile | 1")

    def record_custom_result(self, setup, *, batch=None):
        self.browser._call(lambda: self.browser._primary.evaluate(setup))
        self.browser.record_start()
        if batch:
            self.act("#batch", "fill", batch)
        self.act("#spaCommit", "click", action="submit")
        return self.browser.record_stop()[-1]

    def test_records_a_changed_generic_status_when_stopped_immediately(self):
        submit = self.record_custom_result("""() => {
            document.querySelector('#spaCommit').addEventListener('click', () => {
                setTimeout(() => document.querySelector('#outcome').textContent = 'Record saved', 120);
            });
        }""")
        evidence = submit["resultEvidence"]
        self.assertEqual((evidence["kind"], evidence["text"]), ("status", "Record saved"))
        self.assertEqual(self.browser.perform(self.target, {"locator": evidence["locator"]}, "read"),
                         {"status": "ok", "value": "Record saved"})

    def test_recording_channel_is_not_present_in_the_page_world(self):
        self.browser.record_start()
        artifacts = self.browser._call(lambda: self.browser._primary.evaluate("""() => ({
            bindings: Object.getOwnPropertyNames(window).filter(name => /lingxi/i.test(name)),
            storage: Object.keys(sessionStorage).filter(name => /lingxi/i.test(name)),
        })"""))
        self.assertEqual(artifacts, {"bindings": [], "storage": []})
        self.browser._call(lambda: self.browser._primary.evaluate("() => document.querySelector('#details').click()"))
        self.assertEqual(self.browser.record_stop(), [])

    def test_abstains_on_stale_missing_and_ambiguous_status(self):
        scenarios = {
            "stale": """
                document.querySelector('#outcome').textContent = 'Saved';
                document.querySelector('#spaCommit').addEventListener('click', () => {
                    document.querySelector('#outcome').textContent = 'Saved';
                });
            """,
            "missing before": """
                document.querySelector('#outcome').hidden = true;
                document.querySelector('#spaCommit').addEventListener('click', () => {
                    const result = document.querySelector('#outcome');
                    result.hidden = false;
                    result.textContent = 'Saved';
                });
            """,
            "ambiguous": """
                const second = document.createElement('div');
                second.id = 'receipt';
                second.setAttribute('role', 'status');
                second.textContent = 'Ready';
                document.body.append(second);
                document.querySelector('#spaCommit').addEventListener('click', () => {
                    document.querySelector('#outcome').textContent = 'Saved';
                    second.textContent = 'Completed';
                });
            """,
            "navigated": """
                document.querySelector('#spaCommit').addEventListener('click', () => {
                    history.pushState(null, '', '?result=123');
                    document.querySelector('#outcome').textContent = 'Saved';
                });
            """,
        }
        for name, body in scenarios.items():
            with self.subTest(name=name):
                self.browser.open(self.url)
                submit = self.record_custom_result("() => {" + body + "}")
                self.assertTrue(submit["submitCandidate"])
                self.assertNotIn("resultEvidence", submit)

    def test_result_identifier_must_be_fresh_and_a_whole_token(self):
        for before, after, expected in (
            ("No record", "Reference CASE-142 is complete", "changed"),
            ("CASE-14 | unchanged prior record", "CASE-14 | existing prior record", None),
            ("No record", "Error: CASE-14 already exists", None),
        ):
            with self.subTest(before=before, after=after):
                self.browser.open(self.url)
                submit = self.record_custom_result("""() => {
                    const result = document.querySelector('#outcome');
                    result.textContent = """ + json.dumps(before) + """;
                    document.querySelector('#spaCommit').addEventListener('click',
                        () => result.textContent = """ + json.dumps(after) + """);
                }""", batch="CASE-14")
                self.assertEqual(submit.get("resultEvidence", {}).get("kind"), expected)
                self.assertNotIn("CASE-14", json.dumps(submit))

    def test_does_not_serialize_a_result_locator_containing_the_demo_value(self):
        submit = self.record_custom_result("""() => {
            const result = document.querySelector('#outcome');
            document.querySelector('#batch').addEventListener('input',
                event => result.id = 'dynamic-' + event.target.value.toLowerCase());
            document.querySelector('#spaCommit').addEventListener('click',
                () => result.textContent = 'Saved');
        }""", batch="PRIVATE-ID-192")
        self.assertIn("resultEvidence", submit)
        self.assertNotIn("private-id-192", json.dumps(submit).lower())

    def test_echo_uses_an_unfamiliar_field_and_template_receipt(self):
        self.browser._call(lambda: self.browser._primary.evaluate("""() => {
            document.querySelector('label[for=batch]').textContent = 'Pringlod';
            const receipt = document.querySelector('#outcome');
            receipt.removeAttribute('aria-live');
            receipt.setAttribute('data-result', '');
            document.querySelector('#spaCommit').addEventListener('click',
                () => receipt.textContent = 'Filed: ' + document.querySelector('#batch').value);
        }"""))
        self.browser.record_start()
        self.act("#batch", "fill", "XA-462")
        self.act("#spaCommit", "click", action="submit")
        fill, click = self.browser.record_stop()
        self.assertEqual(click["resultEvidence"]["kind"], "field")
        self.assertEqual(click["resultEvidence"]["fieldLocator"], fill["locator"])
        self.assertNotIn("XA-462", json.dumps([fill, click]))

    def test_exact_echo_with_spaces_and_duplicate_reference_review(self):
        for action, expected in (("one", "field"), ("duplicate", "changed")):
            with self.subTest(action=action):
                self.browser.open(self.url)
                self.browser._call(lambda: self.browser._primary.evaluate("""() => {
                    document.querySelector('#spaCommit').addEventListener('click', () => {
                        document.querySelector('#outcome').textContent = document.querySelector('#batch').value;
                    });
                }"""))
                self.browser.record_start()
                self.act("#batch", "fill", "Dock range north")
                if action == "duplicate":
                    self.act("#notes", "fill", "Dock range north")
                self.act("#spaCommit", "click", action="submit")
                events = self.browser.record_stop()
                evidence = events[-1]["resultEvidence"]
                self.assertEqual(evidence["kind"], expected)
                if expected == "field":
                    self.assertFalse(evidence["contains"])
                else:
                    self.assertEqual(set(evidence), {"kind", "locator"})
                self.assertNotIn("Dock range north", json.dumps(events))

    def test_short_echo_is_only_a_changed_position(self):
        submit = self.record_custom_result("""() => {
            document.querySelector('#spaCommit').addEventListener('click', () => {
                document.querySelector('#outcome').textContent = document.querySelector('#batch').value;
            });
        }""", batch="0")
        self.assertEqual(submit["resultEvidence"]["kind"], "changed")
        self.assertEqual(set(submit["resultEvidence"]), {"kind", "locator"})

    def test_selection_click_records_a_readable_state_for_unfamiliar_options(self):
        self.browser._call(lambda: self.browser._primary.evaluate("""() => {
            const custom = document.createElement('button');
            custom.id = 'unfamiliar';
            custom.setAttribute('role', 'option');
            custom.setAttribute('aria-selected', 'false');
            custom.textContent = 'Flarplex';
            custom.onclick = () => setTimeout(() => custom.setAttribute('aria-selected', 'true'), 35);
            const native = document.createElement('input');
            native.id = 'nativeRadio';
            native.type = 'radio';
            document.body.append(custom, native);
        }"""))
        self.browser.record_start()
        self.act("#unfamiliar", "click")
        self.browser._call(lambda: self.browser._primary.wait_for_timeout(350))
        self.act("#nativeRadio", "click")
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["click", "click"])
        for event in events:
            self.assertEqual(event["selectionEvidence"]["state"], "selected")
            self.assertIn("selectionState", event["selectionEvidence"]["locator"].values())
            self.assertNotIn("fieldType", event)
            read = self.browser.perform(self.target, {"locator": event["selectionEvidence"]["locator"]}, "read")
            self.assertEqual(read, {"status": "ok", "value": "selected"})
        no_state = self.browser.perform(self.target, {"locator": {
            "selector": "#details", "readMode": "selectionState"}}, "read")
        self.assertEqual(no_state["status"], "blocked")

    def test_selectable_tab_label_does_not_bypass_a_real_form_submit(self):
        self.browser._call(lambda: self.browser._primary.evaluate("""() => {
            const tab = document.createElement('button');
            tab.id = 'approvalTab';
            tab.type = 'button';
            tab.textContent = '审批';
            tab.setAttribute('role', 'tab');
            tab.setAttribute('aria-selected', 'false');
            tab.onclick = () => tab.setAttribute('aria-selected', 'true');
            document.querySelector('#handoff').append(tab);
            const submit = document.querySelector('#commit');
            submit.setAttribute('role', 'tab');
            submit.setAttribute('aria-selected', 'false');
        }"""))
        guarded = self.browser.perform(self.target, {"locator": {"selector": "#commit"}}, "click")
        self.assertEqual(guarded["status"], "blocked")
        self.browser.record_start()
        self.act("#approvalTab", "click")
        event, = self.browser.record_stop()
        self.assertFalse(event["submitCandidate"])
        self.assertEqual(event["selectionEvidence"]["state"], "selected")
        self.assertEqual(self.act("#outcome", "read"), "No record")

    def test_checkbox_label_records_one_activation_and_replays_once(self):
        setup = """() => {
            const row = document.createElement('section');
            row.innerHTML = '<label id="toggleLabel" for="unknownCheck"><span>Lurstem</span></label>' +
                '<input id="unknownCheck" type="checkbox">';
            document.body.append(row);
        }"""
        self.browser._call(lambda: self.browser._primary.evaluate(setup))
        self.browser.record_start()
        self.act("#toggleLabel span", "click")
        recorded, = self.browser.record_stop()
        self.assertEqual(recorded["locator"]["selector"], "#unknownCheck")
        evidence = recorded["selectionEvidence"]
        self.assertEqual(evidence["state"], "selected")

        self.browser.open(self.url)
        self.browser._call(lambda: self.browser._primary.evaluate(setup))
        read = lambda: self.browser.perform(self.target, {"locator": evidence["locator"]}, "read")
        self.assertEqual(read()["value"], "unselected")
        self.assertEqual(self.browser.perform(self.target, recorded, "click")["status"], "ok")
        self.assertEqual(read()["value"], "selected")

    def test_ordinary_query_gets_only_a_changed_result_location(self):
        self.browser._call(lambda: self.browser._primary.evaluate("""() => {
            const query = document.createElement('button');
            query.id = 'genericQuery';
            query.type = 'button';
            query.textContent = 'Refresh results';
            query.onclick = () => document.querySelector('#outcome').textContent = 'Completed';
            document.body.append(query);
        }"""))
        self.browser.record_start()
        self.act("#genericQuery", "click")
        query, = self.browser.record_stop()
        self.assertFalse(query["submitCandidate"])
        self.assertEqual(query["resultEvidence"]["kind"], "changed")
        self.assertEqual(set(query["resultEvidence"]), {"kind", "locator"})

    def test_unfamiliar_field_has_local_group_context(self):
        self.browser._call(lambda: self.browser._primary.evaluate("""() => {
            const group = document.createElement('fieldset');
            group.innerHTML = '<legend>Warehouse routing</legend><label for="oddName">Tray marking</label>' +
                '<input id="oddName" name="formRow99" aria-label="Fribble" aria-describedby="rowText">' +
                '<p id="rowText">Raw synthetic row text</p>';
            document.body.append(group);
        }"""))
        self.browser.record_start()
        self.act("#oddName", "fill", "PRIVATE ROUTING DATA")
        event, = self.browser.record_stop()
        self.assertEqual((event["label"], event["fieldContext"]), ("Fribble", "Warehouse routing"))
        self.assertEqual(event["fieldLabels"], ["Fribble", "Tray marking"])
        self.assertNotIn("PRIVATE ROUTING DATA", json.dumps(event))

    def test_target_and_selector_guards_prevent_mutation(self):
        wrong = {"kind": "browser", "url": self.url + "/other"}
        step = {"locator": {"selector": "#commit"}, "action": "submit"}
        self.assertEqual(self.browser.perform(wrong, step, "click")["status"], "blocked")
        self.assertEqual(self.browser.perform(self.target, {"locator": {"selector": ".duplicate"}}, "click")["status"], "blocked")
        self.assertEqual(self.browser.perform(self.target, {"locator": {"selector": "#passphrase"}}, "read")["status"], "blocked")
        self.assertEqual(self.browser.perform(self.target, {"locator": {"selector": "#commit"}}, "click")["status"], "blocked")
        self.assertEqual(self.act("#outcome", "read"), "No record")

    def test_named_spa_submission_also_requires_an_approval_step(self):
        step = {"locator": {"selector": "#spaCommit"}, "action": "click"}
        self.assertEqual(self.browser.perform(self.target, step, "click")["status"], "blocked")
        self.assertEqual(self.act("#outcome", "read"), "No record")
        self.act("#spaCommit", "click", action="submit")
        self.assertEqual(self.act("#outcome", "read"), "SPA committed")

    def test_keyboard_copy_and_paste_use_local_values(self):
        self.browser.record_start()
        self.act("#batch", "fill", "ORIGINAL-DEMONSTRATION")
        self.act("#batch", "keys", keys="Control+a")
        self.browser._call(lambda: self.browser._primary.locator("#batch").press("Control+c"))
        self.browser._call(lambda: self.browser._primary.locator("#notes").press("Control+v"))
        self.assertEqual(self.act("#notes", "read"), "ORIGINAL-DEMONSTRATION")
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["fill", "keys", "copy", "paste"])
        self.assertNotIn("ORIGINAL-DEMONSTRATION", json.dumps(events))
        self.browser.open(self.url)
        self.act("#batch", "fill", "NEW-LOCAL-INPUT")
        transfer = self.browser.perform(self.target, events[2], "copy")
        self.assertEqual(transfer, {"status": "ok", "value": "NEW-LOCAL-INPUT"})
        self.assertEqual(self.browser.perform(self.target, events[3], "paste", transfer["value"])["status"], "ok")
        self.assertEqual(self.act("#notes", "read"), "NEW-LOCAL-INPUT")

    def test_recording_enter_on_form_becomes_one_reviewable_submit(self):
        self.browser.record_start()
        self.act("#batch", "fill", "FILING")
        self.browser._call(lambda: self.browser._primary.locator("#batch").press("Enter"))
        self.assertEqual(self.act("#outcome", "read"), "FILING | | 1")
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["fill", "click"])
        self.assertTrue(events[-1]["submitCandidate"])

    def test_scroll_and_drag_keep_targets_and_replay(self):
        self.browser.record_start()
        self.browser._call(lambda: self.browser._primary.locator("#scroller").hover())
        self.browser._call(lambda: self.browser._primary.mouse.wheel(0, 110))
        self.browser._call(lambda: self.browser._primary.wait_for_function("document.querySelector('#scroller').scrollTop > 0"))
        self.browser._call(lambda: self.browser._primary.drag_and_drop("#parcel", "#dock"))
        self.assertEqual(self.act("#placed", "read"), "Placed")
        events = [event for event in self.browser.record_stop() if event["action"] in ("scroll", "drag")]
        self.assertEqual([event["action"] for event in events], ["scroll", "drag"])
        self.assertEqual(events[0]["delta"], {"dx": 0, "dy": 110})
        self.assertEqual(events[1]["endLocator"]["selector"], "#dock")
        self.browser.open(self.url)
        for event in events:
            self.assertEqual(self.browser.perform(self.target, event, event["action"])["status"], "ok")
        self.assertEqual(self.act("#placed", "read"), "Placed")
        self.browser._call(lambda: self.browser._primary.wait_for_function("document.querySelector('#scroller').scrollTop > 0"))

    def test_recorded_double_click_keeps_count(self):
        self.browser.record_start()
        self.browser._call(lambda: self.browser._primary.locator("#inspection").dblclick())
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["click"])
        self.assertEqual(events[0]["locator"]["clickCount"], 2)
        self.browser.open(self.url)
        self.assertEqual(self.browser.perform(self.target, events[0], "click")["status"], "ok")
        self.act("#inspection[data-open=yes]", "wait")

    def test_recorded_select_maps_new_visible_label(self):
        self.browser.record_start()
        self.browser._call(lambda: self.browser._primary.locator("#dest").press("End"))
        self.assertEqual(self.act("#dest", "read"), "S-1")
        events = self.browser.record_stop()
        self.assertEqual([event["action"] for event in events], ["fill"])
        self.assertEqual(events[0]["locator"]["readMode"], "label")
        result = self.browser.perform(self.target, events[0], "fill", "North rack")
        self.assertEqual(result, {"status": "ok"})
        self.assertEqual(self.browser.perform(self.target, events[0], "read"),
                         {"status": "ok", "value": "North rack"})

    def test_managed_worker_replays_navigation_and_reconnects(self):
        profile = self.profile.parent / "worker-profile"
        browser = BrowserAdapter(profile, headless=True)
        self.addCleanup(browser.close, True)
        navigate_step = {"locator": {"selector": "#next"}}
        destination = {"kind": "browser", "url": self.url.replace("/handoff", "/catalogue")}
        destination_step = {"locator": {"selector": "#batch"}}

        browser.open(self.url)
        browser.record_start()
        self.assertEqual(browser.perform(self.target, navigate_step, "click")["status"], "ok")
        self.assertEqual(browser.perform(destination, destination_step, "fill", "REPLACED")["status"], "ok")
        events = browser.record_stop()
        self.assertEqual([event["target"] for event in events], [self.target, destination])
        self.assertEqual([event["action"] for event in events], ["click", "fill"])

        browser.open(self.url)
        self.assertEqual(browser.perform(events[0]["target"], events[0], "click")["status"], "ok")
        self.assertEqual(browser.perform(events[1]["target"], events[1], "fill", "RESUME-ME")["status"], "ok")
        browser.close()
        self.assertEqual(browser.perform(destination, destination_step, "read"), {"status": "ok", "value": "RESUME-ME"})

    def test_worker_environment_removes_model_credentials(self):
        from unittest.mock import patch
        secret_names = (
            "DEEPSEEK_API_KEY", "LANGSMITH_API_KEY", "LANGCHAIN_API_KEY", "LINGXI_LOCAL_MODEL_ENDPOINT",
        )
        with patch.dict("os.environ", {name: "TEST_SENTINEL" for name in secret_names}):
            sandbox = _browser_environment()
        self.assertTrue(set(secret_names).isdisjoint(sandbox))
        self.assertNotIn("TEST_SENTINEL", sandbox.values())

    def test_reconnect_preserves_live_unsaved_page(self):
        self.act("#batch", "fill", "UNSAVED")
        self.browser.close()
        reopened = _BrowserRuntime(self.profile, headless=True)
        self.addCleanup(reopened.close, False)
        read = reopened.perform(self.target, {"locator": {"selector": "#batch"}}, "read")
        self.assertEqual(read, {"status": "ok", "value": "UNSAVED"})
        self.assertEqual(self.act("#outcome", "read"), "No record")


if __name__ == "__main__":
    unittest.main()
