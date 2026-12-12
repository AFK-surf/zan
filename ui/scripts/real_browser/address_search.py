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


def check_search(browser, until, provider):
    base_url, query, title = provider
    def pages():
        return [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]
    original, = pages()
    browser.click("Address Bar")
    browser.desktop.text(query)
    if sys.platform == "darwin":
        browser.desktop.key(36)
    else:
        browser.desktop.shortcut("{ENTER}")

    def committed():
        targets = pages()
        if len(targets) != 1:
            raise AssertionError(f"Search changed the number of pages to {len(targets)}")
        target, = targets
        url = urlsplit(target["url"])
        return (target["targetId"] == original["targetId"] and target["title"] == title
                and url.scheme == "http" and url.netloc == urlsplit(base_url).netloc
                and matches_search(url, query))

    until("local result for the complete search in the original tab", committed, browser.proc)
    browser.check("native address search committed the local result in the original tab")
