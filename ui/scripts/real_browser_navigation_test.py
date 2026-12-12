"""Mock host checks for the search provider and asynchronous Profile editor ownership."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPConnection
from pathlib import Path
import socket
import sys
from threading import Event
import unittest
from unittest import mock
from urllib.parse import urlencode, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import address_search
with mock.patch.dict(sys.modules, {"websocket": mock.Mock(), "psutil": mock.Mock()}):
    import profiles


class SearchTest(unittest.TestCase):
    def test_empty_duplicate_query_is_rejected_on_either_side(self):
        with address_search.search_provider() as (base, query, title):
            pair = urlencode({"q": query})
            for params, status in ((pair, 200), ("q=&" + pair, 404), (pair + "&q=", 404)):
                url = urlsplit(base + "search?" + params)
                self.assertEqual(address_search.matches_search(url, query), status == 200)
                client = HTTPConnection(url.hostname, url.port, timeout=5)
                try:
                    client.request("GET", url.path + "?" + url.query)
                    response = client.getresponse()
                    self.assertEqual(response.status, status)
                    if status == 200:
                        self.assertIn(title, response.read().decode())
                finally:
                    client.close()

    def test_shutdown_while_a_preconnection_is_idle(self):
        accepted = Event()
        handler = address_search.BaseHTTPRequestHandler
        handle = handler.handle

        def signal_and_read(request):
            accepted.set()
            handle(request)

        with mock.patch.object(handler, "handle", signal_and_read), ThreadPoolExecutor(1) as worker:
            with ExitStack() as provider:
                base, _, _ = provider.enter_context(address_search.search_provider())
                url = urlsplit(base)
                with socket.create_connection((url.hostname, url.port), timeout=5):
                    self.assertTrue(accepted.wait(5))
                    worker.submit(provider.close).result(timeout=5)


class HandoffTest(unittest.TestCase):
    def setUp(self):
        self.browser = mock.Mock(proc=None)
        self.browser.profile_id.side_effect = {"HandoffHome": "Default", profiles.NAME: "P2"}.__getitem__
        self.browser.desktop.field_value.side_effect = lambda field: field
        self.current = {"Save Rename Profile Home": [1], "Rename Profile": ["Home"]}
        self.previous = "Save Rename Profile " + profiles.NAME

    def transfer(self, *frames):
        # Advance the native tree only when the runner waits for the next observation.
        frame = iter(frames)
        state = next(frame)
        self.browser.desktop.find.side_effect = lambda label: state.get(label, [])
        with mock.patch.object(profiles, "time") as clock:
            clock.monotonic.side_effect = [0] + list(range(len(frames))) + [16]

            def advance(_seconds):
                nonlocal state
                state = next(frame, state)

            clock.sleep.side_effect = advance
            name = profiles.switch_rename_editor(self.browser, "Home", "P2")
            self.assertEqual(clock.sleep.call_count, len(frames) - 1)
            return name

    def test_old_row_releases_the_editor_before_save(self):
        old = {self.previous: [1], "Rename Profile": ["Unsaved draft"]}
        self.assertEqual(self.transfer(old, {}, self.current), "HandoffHome")
        self.browser.click.assert_called_with("Save Rename Profile Home")
        self.assertEqual(self.browser.profile_id.call_args_list, [mock.call("HandoffHome"), mock.call(profiles.NAME)])

    def test_stale_or_ambiguous_controls_never_save(self):
        for bad in ({self.previous: [1]}, {"Save Rename Profile Home": [1, 2]},
                    {"Rename Profile": ["Home", "Unsaved draft"]}, {"Rename Profile": ["Unsaved draft"]}):
            with self.subTest(bad=bad), self.assertRaisesRegex(RuntimeError, "Timed out waiting for one rename editor"):
                self.transfer({**self.current, **bad})
        self.assertNotIn(mock.call("Save Rename Profile Home"), self.browser.click.call_args_list)
        self.browser.profile_id.assert_not_called()


if __name__ == "__main__":
    unittest.main()
