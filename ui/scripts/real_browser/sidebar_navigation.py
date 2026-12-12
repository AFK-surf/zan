"""Bind Address Bar and Reload to their direct bridge calls and the resulting document."""
from http.server import BaseHTTPRequestHandler
from socketserver import ThreadingTCPServer
from threading import Lock, Thread
from uuid import uuid4

from address_search import submit_address


def only_page(browser):
    pages = [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]
    if len(pages) != 1:
        raise AssertionError("Expected only the original tab")
    return pages[0]


def exercise(browser, until, *, before_input, original_id=None):
    page_path = "/document/" + uuid4().hex

    issued = set()
    lock = Lock()

    def begin_request_batch():
        with lock:
            issued.clear()

    class Page(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != page_path:
                self.send_error(404)
                return
            # Assign the response at request time, even if its body arrives after the next input.
            with lock:
                title = "Navigation fixture " + uuid4().hex
                issued.add(title)
            body = f"<title>{title}</title>".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    current_id = only_page(browser)["targetId"]
    if original_id is None:
        original_id = current_id
    elif current_id != original_id:
        raise AssertionError("Search and windows replaced the original tab")
    with ThreadingTCPServer(("127.0.0.1", 0), Page) as server:
        url = f"http://127.0.0.1:{server.server_address[1]}{page_path}"
        server.daemon_threads = True
        worker = Thread(target=server.serve_forever, args=(0.05,), daemon=True)
        worker.start()
        try:
            browser.click("Address Bar", witness=("case_sidebar_address", "sidebar"))
            submit_address(browser, until, url, before_input=before_input, before_return=begin_request_batch)

            def committed(previous_title):
                page = only_page(browser)
                if page["targetId"] != original_id:
                    raise AssertionError("Navigation replaced the original tab or opened another")
                with lock:
                    if page["url"] == url and page["title"] in issued and page["title"] != previous_title:
                        return page["title"]

            first = until("address submission committed the local document",
                          lambda: committed(None), browser.proc)
            browser.check("sidebar address submission")
            browser.click("Reload", witness=("case_sidebar_reload", "sidebar"),
                          before_dispatch=begin_request_batch)
            until("reload committed a new response in the same tab",
                  lambda: committed(first), browser.proc)
            browser.check("sidebar reload")
        finally:
            server.shutdown()
            worker.join()
