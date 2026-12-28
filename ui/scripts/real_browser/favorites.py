"""Save, reopen and remove a Favorite on the native desktop."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
import json
from socketserver import ThreadingTCPServer
import sys
import threading

from userdata import read

TITLE = "Saved page fixture"


@contextmanager
def fixture_server():
    body = f"<title>{TITLE}</title>".encode("utf-8")

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != "/saved":
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
        server.daemon_threads = True
        serving = threading.Thread(target=server.serve_forever, daemon=True)
        serving.start()
        try:
            yield f"http://127.0.0.1:{server.server_address[1]}/saved"
        finally:
            server.shutdown()
            serving.join()


def pages(browser):
    return {target["targetId"]: target["url"] for target in browser.cdp("Target.getTargets")["targetInfos"]
            if target["type"] == "page"}


def records(profile):
    raw = read(profile / "Zan" / "profiles" / "Default.json")
    return json.loads(raw).get("favorites", []) if raw is not None else None


def enabled(control):
    if sys.platform == "win32":
        return control.is_enabled()
    from mac import attr
    return bool(attr(control, "AXEnabled"))


def _find_buttons(browser, label):
    if sys.platform == "darwin":
        return browser.desktop.find(label, role="AXButton")
    return browser.desktop.find(label, control_type="Button")


def _find_tabs(browser, label):
    if sys.platform == "darwin":
        return browser.desktop.find(label, role="AXRadioButton")
    return browser.desktop.find(label, control_type="TabItem")


def _press_control(browser, control, *, resolve=None):
    if sys.platform == "win32":
        from win_uia import invoke_control
        invoke_control(resolve if resolve is not None else (lambda: control), initial=control)
    else:
        browser.desktop.click(control)


def press(browser, label, *, control_type="Button"):
    if sys.platform == "win32" and control_type != "TabItem":
        from win_uia import invoke_control
        invoke_control(lambda: browser.control(label, control_type=control_type))
    else:
        browser.desktop.click(browser.control(label, control_type=control_type))


def _settings_closed(browser):
    return not browser.desktop.find("Close Settings") and not browser.desktop.find("Filter Settings")


def dismiss_settings(browser, until):
    # addFavorite's ok reply triggers overlayClose in zan_shell (model.pion),
    # which can close Settings asynchronously after Default.json lands on disk.
    # Reuse any discovered Close Settings control without waiting for it to
    # reappear, and judge success by Settings actually being closed.
    press_error = None
    buttons = _find_buttons(browser, "Close Settings")
    if len(buttons) > 1:
        raise RuntimeError("Ambiguous visible native control: Close Settings")
    if buttons:
        try:
            def resolve_close():
                matches = _find_buttons(browser, "Close Settings")
                if len(matches) > 1:
                    raise RuntimeError("Ambiguous visible native control: Close Settings")
                return matches[0] if matches else None

            _press_control(browser, buttons[0], resolve=resolve_close)
        except Exception as error:
            press_error = error
    try:
        until("favorite Settings closed", lambda: _settings_closed(browser), browser.proc)
    except Exception:
        if press_error is not None:
            raise press_error
        raise


def save(browser, until, url):
    target = browser.cdp("Target.createTarget", url=url)["targetId"]
    browser.control(TITLE, control_type="TabItem")
    url = pages(browser)[target]
    browser.settings()
    browser.fill("Filter Settings", "Favorites")
    # The row takes a press only while the active tab is a web page not yet a Favorite.
    until(
        "Favorite Current Tab enabled",
        lambda: enabled(browser.control("Favorite Current Tab", control_type="Button")),
        browser.proc,
    )
    press(browser, "Favorite Current Tab")
    def saved():
        entries = records(browser.profile)
        return next((f for f in entries or [] if f["title"] == TITLE and f["url"] == url and f["id"]), None)
    favorite = until("favorite ID, URL and title persisted together", saved, browser.proc)
    dismiss_settings(browser, until)
    browser.cdp("Target.closeTarget", targetId=target)
    until("only the Essentials tile retains the closed title",
          lambda: target not in pages(browser) and len(_find_tabs(browser, TITLE)) == 1, browser.proc)
    browser.check("favorite saved to Default")
    return favorite


def reopen_and_remove(browser, favorite, until):
    restored = until("favorites after restart", lambda: records(browser.profile), browser.proc)
    if favorite not in restored:
        raise AssertionError("Favorite identity changed across restart")
    before = pages(browser)
    if favorite["url"] in before.values():
        raise AssertionError("Fixture URL already open before tile activation")
    press(browser, TITLE, control_type="TabItem")
    def opened():
        current = pages(browser)
        fresh = current.keys() - before.keys()
        return (len(fresh) == 1 and before.keys() <= current.keys()
                and current[next(iter(fresh))] == favorite["url"])
    until("one new page with the saved URL", opened, browser.proc)
    browser.check("Essentials tile reopened its saved page")
    browser.settings()
    browser.fill("Filter Settings", "Favorites")
    press(browser, "Remove Favorite " + TITLE)
    def removed():
        entries = records(browser.profile)
        return (entries is not None and not any(f["id"] == favorite["id"] for f in entries)
                and not _find_buttons(browser, "Remove Favorite " + TITLE))
    until("favorite removed from the native settings and profile file", removed, browser.proc)
    browser.check("favorite removed")
