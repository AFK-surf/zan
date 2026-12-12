"""Exercise native search against a loopback result page."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
from socketserver import ThreadingTCPServer
import sys
from threading import Thread
from urllib.parse import parse_qs, urlsplit
from uuid import uuid4


def matches_search(url, query):
    return url.path == "/search" and parse_qs(url.query, keep_blank_values=True).get("q") == [query]


@contextmanager
def search_provider():
    query = "zan browser search " + uuid4().hex[:12]
    title = "Local search result " + uuid4().hex

    class Result(BaseHTTPRequestHandler):
        def do_GET(self):
            if not matches_search(urlsplit(self.path), query):
                self.send_error(404)
                return
            body = f"<title>{title}</title>".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

    with ThreadingTCPServer(("127.0.0.1", 0), Result) as server:
        # Chromium can preconnect without sending an HTTP request.
        server.daemon_threads = True
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_address[1]}/", query, title
        finally:
            server.shutdown()
            thread.join()


def submit_address(browser, until, text, *, before_input=None, before_return=None):
    desktop = browser.desktop
    field = None

    def focused():
        nonlocal field
        field = desktop.focused_address()
        return field

    def entered():
        if not focused() or field[0] != window:
            raise RuntimeError("Address field lost focus or changed windows")
        return field[1] == text

    stage = "focus"
    try:
        window, previous = until("focused native address field", focused, browser.proc)
        if previous == text:
            raise RuntimeError("Fresh fixture already present before input")
        stage = "input"
        if before_input is not None:
            before_input()
        desktop.text(text)
        stage = "value"
        until("complete address in the same focused window", entered, browser.proc)
        stage = "return"
        if before_return is not None:
            before_return()
        if sys.platform == "darwin":
            desktop.key(36)
        else:
            desktop.shortcut("{ENTER}")
    except RuntimeError as error:
        length = len(field[1] or "") if field else 0
        raise RuntimeError(f"{error} (stage={stage} focused={field is not None} length={length}/{len(text)})") from error


def check_search(browser, until, provider):
    base_url, query, title = provider
    def pages():
        return [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]
    original, = pages()
    original_id = original["targetId"]
    browser.click("Address Bar")
    submit_address(browser, until, query)

    def committed():
        targets = pages()
        if len(targets) != 1:
            raise AssertionError(f"Search changed the number of pages to {len(targets)}")
        target, = targets
        url = urlsplit(target["url"])
        return (target["targetId"] == original_id and target["title"] == title
                and url.scheme == "http" and url.netloc == urlsplit(base_url).netloc
                and matches_search(url, query))

    until("local result for the complete search in the original tab", committed, browser.proc)
    browser.check("native address search committed the local result in the original tab")
