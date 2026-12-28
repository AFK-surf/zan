"""Exercise native search against a loopback result page."""
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
import math
from socketserver import ThreadingTCPServer
import struct
import sys
from threading import Thread
from urllib.parse import parse_qs, urlsplit
from uuid import uuid4


def build_tone_wav(duration_s=6.0, sample_rate=8000, freq_hz=440.0):
    """Build a valid mono 8-bit PCM WAV clip long enough (>=5s) for Chromium MediaSession."""
    frames = max(1, int(round(duration_s * sample_rate)))
    samples = bytearray(
        max(0, min(255, int(128 + 48 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate))))
        for i in range(frames)
    )
    data_size = len(samples)
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        1,
        sample_rate,
        sample_rate,
        1,
        8,
        b"data",
        data_size,
    )
    return header + bytes(samples)


_TONE_WAV = build_tone_wav()


def matches_search(url, query):
    return url.path == "/search" and parse_qs(url.query, keep_blank_values=True).get("q") == [query]


@contextmanager
def search_provider():
    query = "zan browser search " + uuid4().hex[:12]
    title = "Local search result " + uuid4().hex

    class Result(BaseHTTPRequestHandler):
        def do_GET(self):
            parsed = urlsplit(self.path)
            content_type = "text/html"
            if matches_search(parsed, query):
                body = f"<title>{title}</title><div style='height:3000px'>search</div>".encode()
            elif parsed.path == "/page2":
                body = b"<title>Address Bar Page 2</title><div style='height:3000px'>page2</div>"
            elif parsed.path == "/page3":
                body = b"<title>Address Bar Page 3</title><div style='height:3000px'>page3</div>"
            elif parsed.path == "/media":
                body = (
                    b"<title>Mini Player Media</title>"
                    b"<audio id='player' src='/tone.wav' loop></audio>"
                    b"<div>media</div>"
                )
            elif parsed.path == "/tone.wav":
                content_type = "audio/wav"
                body = _TONE_WAV
            elif parsed.path == "/atc-work":
                body = b"<title>ATC Routed Target</title><div>atc</div>"
            elif parsed.path == "/drop_target":
                body = (
                    b"<title>Drop Target</title>"
                    b"<div id='zone' style='position:fixed;inset:0'>drop here</div>"
                    b"<script>"
                    b"window.__dropped = null;"
                    b"const zone = document.getElementById('zone');"
                    b"zone.addEventListener('dragover', (e) => {"
                    b"  e.preventDefault();"
                    b"  if (e.dataTransfer) e.dataTransfer.dropEffect = 'copy';"
                    b"});"
                    b"zone.addEventListener('drop', async (e) => {"
                    b"  e.preventDefault();"
                    b"  const f = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];"
                    b"  if (!f) { window.__dropped = { error: 'no_file' }; return; }"
                    b"  window.__dropped = { name: f.name, text: await f.text() };"
                    b"  document.title = 'Dropped:' + f.name;"
                    b"});"
                    b"</script>"
                )
            elif parsed.path == "/input_tab":
                body = (
                    b"<title>TabFocusTarget</title>"
                    b"<input id='box' autofocus style='width:300px;height:40px'>"
                    b"<div style='height:3000px'>input</div>"
                )
            else:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", content_type)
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


_MAC_ALPHA_KEYCODES = {
    "a": 0,
    "c": 8,
    "f": 3,
    "n": 45,
    "o": 31,
    "s": 1,
    "u": 32,
    "z": 6,
}


def _type_page_text(browser, text):
    # desktop.text() leads with Cmd/Ctrl+A to replace existing address-bar text,
    # which races Blink's async SelectAll IPC against the first typed character
    # in an already-empty page <input>. Send plain OS virtual keycodes directly.
    if sys.platform == "darwin":
        for ch in text:
            browser.desktop.key(_MAC_ALPHA_KEYCODES[ch])
    else:
        browser.desktop.shortcut(text)


def _press_shortcut(browser, win_combo, mac_code, mac_cmd=False):
    if sys.platform == "darwin":
        flags = 0
        if mac_cmd:
            import Quartz as Q
            flags = Q.kCGEventFlagMaskCommand
        browser.desktop.key(mac_code, flags)
    else:
        browser.desktop.shortcut(win_combo)


def _evaluate(browser, session, expression):
    try:
        res = browser.cdp("Runtime.evaluate", session=session, expression=expression, returnByValue=True)
    except KeyError:  # An error for an answer: the document went away while it was asked.
        return None
    return res.get("result", {}).get("value")


def _assert_focus_and_space_scroll(browser, until, session, label, *, check_scroll=True):
    def page_has_focus():
        res = browser.cdp(
            "Runtime.evaluate",
            session=session,
            expression="document.hasFocus()",
            returnByValue=True,
        )
        return bool(res.get("result", {}).get("value"))

    def scroll_y():
        res = browser.cdp(
            "Runtime.evaluate",
            session=session,
            expression="window.scrollY",
            returnByValue=True,
        )
        return float(res.get("result", {}).get("value") or 0)

    until(f"active page has keyboard focus ({label})", page_has_focus, browser.proc)
    if check_scroll:
        # Chromium drops the keys a new document gets while its first contentful paint is held
        # (WidgetInputHandlerManager::DispatchEvent), and Space is pressed once.
        until(
            f"page painted ({label})",
            lambda: _evaluate(browser, session, "performance.getEntriesByName('first-contentful-paint').length > 0"),
            browser.proc,
        )
        browser.cdp("Runtime.evaluate", session=session, expression="window.scrollTo(0, 0)")
        until(f"page scrolled to top ({label})", lambda: scroll_y() == 0, browser.proc)
        _press_shortcut(browser, "{SPACE}", 49)
        until(f"Space scrolls active page ({label})", lambda: scroll_y() > 0, browser.proc)
    return page_has_focus


def _requires_sidebar_space_scroll(desktop):
    if sys.platform != "win32":
        return True
    return bool(desktop.require_remote)


def _click_sidebar_blank(browser):
    import win32gui
    from windows import send_click
    window = win32gui.GetForegroundWindow()
    groups = [
        el for root in browser.desktop.foreground_roots(window)
        for el in root.descendants(title="Sidebar", control_type="Group")
        if el.is_visible()
    ]
    if len(groups) != 1:
        raise RuntimeError(f"Expected single Sidebar group, found {len(groups)}")
    rect = groups[0].rectangle()
    # Pick a point in the lower blank area of the sidebar above the footer strip.
    point = (int(rect.left + rect.width() * 0.5), int(rect.bottom - 90))
    browser.desktop.require_own_point(point)
    browser.desktop._last_click = send_click(
        browser.desktop._user32, point, "left", browser.desktop._last_click
    )


def check_search(browser, until, provider):
    base_url, query, title = provider
    def pages():
        return [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"] == "page"]
    original, = pages()
    original_id = original["targetId"]

    # Group A1: Mouse-click Address Bar -> search -> Enter -> focus + Space scroll.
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
    session = browser.cdp("Target.attachToTarget", targetId=original_id, flatten=True)["sessionId"]
    try:
        page_has_focus = _assert_focus_and_space_scroll(browser, until, session, "mouse Address Bar submit")

        # Group B: Escape cancel from both Ctrl+L and mouse-click Address Bar restores page focus.
        for open_label, opener in (
            ("Ctrl+L", lambda: _press_shortcut(browser, "^l", 37, mac_cmd=True)),
            ("mouse Address Bar", lambda: browser.click("Address Bar")),
        ):
            opener()
            until(f"focused native address field ({open_label} Escape)", browser.desktop.focused_address, browser.proc)
            until(f"page unfocused while overlay open ({open_label} Escape)", lambda: not page_has_focus(), browser.proc)
            _press_shortcut(browser, "{ESC}", 53)
            until(f"address overlay closed ({open_label} Escape)", lambda: not browser.desktop.focused_address(), browser.proc)
            until(f"page regained focus after Escape ({open_label})", page_has_focus, browser.proc)

        # Group A2: Ctrl+L -> URL -> Enter -> focus + Space scroll (also creates Back history).
        page2_url = base_url + "page2"
        _press_shortcut(browser, "^l", 37, mac_cmd=True)
        submit_address(browser, until, page2_url)
        until(
            "Ctrl+L navigation committed page2",
            lambda: any(t["targetId"] == original_id and t["title"] == "Address Bar Page 2" for t in pages()),
            browser.proc,
        )
        _assert_focus_and_space_scroll(browser, until, session, "Ctrl+L submit")

        # Group D: Back, Reload, and sidebar blank click keep page focus.
        # On Windows Remote (and macOS) there is no child HWND stealing Win32
        # focus, so Space must also scroll immediately; Windows Legacy's
        # child HWND takes Win32 ::GetFocus() on sidebar clicks (pre-existing).
        check_sidebar_scroll = _requires_sidebar_space_scroll(browser.desktop)
        print(
            f"[focus-check] sidebar_scroll_required={check_sidebar_scroll}",
            flush=True,
        )
        browser.click("Back", control_type="Button")
        until("Back returned to search result page", committed, browser.proc)
        _assert_focus_and_space_scroll(
            browser, until, session, "Back click", check_scroll=check_sidebar_scroll
        )

        # (the page reloaded has the same address and title: told apart by a mark on the one before)
        _evaluate(browser, session, "window.beforeReload = true")
        browser.click("Reload", control_type="Button")
        until(
            "Reload settled on search result page",
            lambda: committed() and _evaluate(browser, session, "window.beforeReload === undefined"),
            browser.proc,
        )
        _assert_focus_and_space_scroll(
            browser, until, session, "Reload click", check_scroll=check_sidebar_scroll
        )

        if sys.platform == "win32":
            _click_sidebar_blank(browser)
            _assert_focus_and_space_scroll(
                browser, until, session, "sidebar blank click", check_scroll=check_sidebar_scroll
            )

        # Group A3: Ctrl+T -> URL -> Enter -> new tab focus + Space scroll -> close extra tab.
        page3_url = base_url + "page3"
        _press_shortcut(browser, "^t", 17, mac_cmd=True)
        submit_address(browser, until, page3_url)
        new_tab = until(
            "Ctrl+T navigation opened page3 tab",
            lambda: next((t for t in pages() if t["targetId"] != original_id and t["title"] == "Address Bar Page 3"), None),
            browser.proc,
        )
        new_session = browser.cdp("Target.attachToTarget", targetId=new_tab["targetId"], flatten=True)["sessionId"]
        try:
            _assert_focus_and_space_scroll(browser, until, new_session, "Ctrl+T submit")
        finally:
            browser.cdp("Target.detachFromTarget", sessionId=new_session)
            browser.cdp("Target.closeTarget", targetId=new_tab["targetId"])
            until("only original tab remains after Ctrl+T check", lambda: [t["targetId"] for t in pages()] == [original_id], browser.proc)

        # Group C: Click sidebar tab row -> immediately type into page <input> without clicking page.
        input_url = base_url + "input_tab"
        input_id = browser.cdp("Target.createTarget", url=input_url)["targetId"]
        input_session = browser.cdp("Target.attachToTarget", targetId=input_id, flatten=True)["sessionId"]
        try:
            until(
                "input_tab loaded with focused input",
                lambda: browser.cdp(
                    "Runtime.evaluate",
                    session=input_session,
                    expression="document.title === 'TabFocusTarget' && document.activeElement && document.activeElement.id === 'box'",
                    returnByValue=True,
                ).get("result", {}).get("value") is True,
                browser.proc,
            )
            from tabs import settled_tab_rows
            settled_tab_rows(browser, until, (title, "TabFocusTarget"), pinned=False)
            browser.click(title, control_type="TabItem")
            until("switched back to search result via sidebar click", page_has_focus, browser.proc)
            settled_tab_rows(browser, until, (title, "TabFocusTarget"), pinned=False)
            browser.click("TabFocusTarget", control_type="TabItem")
            try:
                until(
                    "input_tab focused after sidebar tab click",
                    lambda: browser.cdp(
                        "Runtime.evaluate",
                        session=input_session,
                        expression="document.hasFocus()",
                        returnByValue=True,
                    ).get("result", {}).get("value") is True,
                    browser.proc,
                )
            except RuntimeError:
                try:
                    diag = browser.cdp(
                        "Runtime.evaluate",
                        session=input_session,
                        expression="({vis: document.visibilityState, focus: document.hasFocus(), active: document.activeElement && document.activeElement.id})",
                        returnByValue=True,
                    ).get("result", {}).get("value")
                except Exception as diag_err:
                    diag = repr(diag_err)
                print(f"[address_search] input_tab focus timeout diag={diag}", flush=True)
                raise
            _type_page_text(browser, "zanfocus")
            until(
                "typed text entered page input immediately after sidebar tab switch",
                lambda: "zanfocus" in str(browser.cdp(
                    "Runtime.evaluate",
                    session=input_session,
                    expression="document.getElementById('box').value",
                    returnByValue=True,
                ).get("result", {}).get("value") or ""),
                browser.proc,
            )
        finally:
            browser.cdp("Target.detachFromTarget", sessionId=input_session)
            browser.cdp("Target.closeTarget", targetId=input_id)
            until("only original tab remains after tab switch focus check", lambda: [t["targetId"] for t in pages()] == [original_id], browser.proc)
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.check("native address search committed the local result in the original tab")
