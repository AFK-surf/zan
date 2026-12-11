"""Bind Address Bar and Reload to their direct bridge calls and the resulting document."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import sys
from threading import Thread
from uuid import uuid4


def exercise(browser, until):
    page_path = "/document/" + uuid4().hex

    class Page(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != page_path:
                self.send_error(404)
                return
            title = "Navigation fixture " + uuid4().hex
            body = f"<title>{title}</title>".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    def pages():
        return [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]

    original, = pages()
    with ThreadingHTTPServer(("127.0.0.1", 0), Page) as server:
        url = f"http://127.0.0.1:{server.server_port}{page_path}"
        worker = Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            browser.click("Address Bar", witness=("case_sidebar_address", "sidebar"))
            browser.desktop.text(url)
            if sys.platform == "win32":
                browser.desktop.shortcut("{ENTER}")
            else:
                browser.desktop.key(36)

            def committed(previous_title):
                current = pages()
                if len(current) != 1 or current[0]["targetId"] != original["targetId"]:
                    raise AssertionError("Navigation replaced the original tab or opened another")
                page, = current
                if (page["url"] == url and page["title"].startswith("Navigation fixture ")
                        and page["title"] != previous_title):
                    return page["title"]

            first = until("address submission committed the local document",
                          lambda: committed(None), browser.proc)
            browser.check("sidebar address submission")
            browser.click("Reload", witness=("case_sidebar_reload", "sidebar"))
            until("reload committed a new response in the same tab",
                  lambda: committed(first), browser.proc)
            browser.check("sidebar reload")
        finally:
            server.shutdown()
            worker.join()
