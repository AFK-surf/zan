"""Exercise Chromium pages opened from the Windows Zan menu and native Settings."""
import sys
from urllib.parse import urlsplit

import settings_local


# A path through the menu: Bookmarks sits on its More Tools page (an in-place page of the same card).
MENU = ((("History",), "history"), (("Downloads",), "downloads"),
        (("More Tools", "Bookmarks"), "bookmarks"), (("Extensions",), "extensions"))
SETTINGS = (("Open History", "history"), ("Open Downloads", "downloads"),
            ("Open Bookmarks", "bookmarks"), ("Open Chromium Settings", "settings"),
            ("Close Settings", None))


def check_command_bar(browser, until, unchanged=None):
    """Zan Menu > Command Bar opens the bar over the page; Escape, once its field has the keys, puts it away."""
    def shown():
        return [el for el in browser.desktop.find("Command Bar") if el.element_info.control_type != "MenuItem"]

    def field_focused():
        # The overlay shows inactive and then takes the keys: Escape before that would reach the page instead.
        # (UI Automation may fail for a moment as the field comes and goes: asked again, as windows.py does)
        try:
            fields = browser.desktop.find("Command Bar Search", control_type="Edit")
            return len(fields) == 1 and bool(fields[0].element_info.element.CurrentHasKeyboardFocus)
        except Exception as error:
            if sys.platform == "win32":
                from windows import _is_transient_uia_error
                if _is_transient_uia_error(error):
                    return False
            raise

    check = unchanged or (lambda: None)
    browser.click("Zan Menu", control_type="Button")
    browser.click("Command Bar", control_type="MenuItem", invoke=True,
                  witness=("case_app_menu_command_bar", "app-menu"), preflight=check)
    until("Command Bar opened from the Zan Menu", lambda: shown() or None, browser.proc)
    until("Command Bar Search has the keys", field_focused, browser.proc)
    check()
    browser.desktop.shortcut("{ESC}")
    until("Escape closed the Command Bar", lambda: not shown(), browser.proc)
    browser.check("Zan Menu opened and Escape closed the Command Bar")
    check()


def check_pages(browser, until, *, settings=False):
    def pages():
        return {t["targetId"]: (t["url"], t["title"]) for t in browser.cdp("Target.getTargets")["targetInfos"]
                if t["type"] == "page"}

    def window(target):
        return browser.cdp("Browser.getWindowForTarget", targetId=target)["windowId"]

    def menu_item(label):
        def find():
            # A toolbar button and a menu item can both be called Extensions.
            items = [el for el in browser.desktop.find(label) if el.element_info.control_type == "MenuItem"]
            if len(items) > 1:
                raise AssertionError(f"The open menu has duplicate {label} commands")
            return items[0] if items else None
        return until(label + " menu item", find, browser.proc)

    def select_menu(path):
        browser.click("Zan Menu")
        for label in path:
            menu_item(label).iface_invoke.Invoke()

    initial = pages()
    original, = initial
    original_window = window(original)

    def unchanged():
        if pages() != initial or window(original) != original_window:
            raise AssertionError("Settings changed the original page or tab set")

    if not settings:
        check_command_bar(browser, until, unchanged)

    for label, host in SETTINGS if settings else MENU:
        if settings:
            browser.open_settings()
            quiet = settings_local.exercise(browser, until, unchanged) if label == SETTINGS[0][0] else None
            browser.fill("Filter Settings", "Chromium")
            if quiet:
                quiet()
            if host is None:
                browser.control("Open History")
            browser.click(label, witness=("case_chromium_" + (host or "close"), "settings-chromium"),
                          preflight=unchanged)

            def dismissed():
                if host is None:
                    unchanged()
                return not browser.desktop.find("Filter Settings") and not browser.desktop.find("Close Settings")

            until(label + " dismissed Settings", dismissed, browser.proc)
            if host is None:
                browser.check("closed Settings without opening a page")
                unchanged()
                continue
        else:
            select_menu(label)
            label = label[-1]

        def opened():
            current = pages()
            if original not in current or len(current) > 2:
                raise AssertionError(f"{label} changed unrelated tabs")
            if settings and (current[original] != initial[original] or window(original) != original_window):
                raise AssertionError(f"{label} changed the original page or window")
            for target, (url, _) in current.items():
                parsed = urlsplit(url)
                if target != original and (parsed.scheme, parsed.hostname) == ("chrome", host):
                    return target

        target = until(label + " browser page", opened, browser.proc)
        if window(target) != original_window:
            raise AssertionError(f"{label} opened in a different window")
        session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
        def document_loaded():
            result = browser.cdp("Runtime.evaluate", session=session, returnByValue=True, expression=
                                 "document.readyState === 'complete' && document.title && location.origin")
            return result["result"].get("value") == "chrome://" + host
        until("committed document for " + label, document_loaded, browser.proc)
        browser.check(("Settings" if settings else "Zan Menu") + " opened chrome://" + host)
        if settings and (opened() != target or window(target) != original_window or not dismissed()):
            raise AssertionError(f"{label} did not leave exactly the expected page and dismiss Settings")
        original_title = initial[original][1]
        closed_title = pages().get(target, ("", ""))[1]
        browser.cdp("Target.closeTarget", targetId=target)

        def returned():
            if set(pages()) != {original}:
                return False
            tabs = [title for title, _ in browser.desktop.tab_buttons()
                    if title not in ("New Tab", "Clear")]
            if closed_title and closed_title != original_title and closed_title in tabs:
                return False
            return len(tabs) == 1 and (not original_title or tabs[0] == original_title)

        until("returned to the original tab after " + label, returned, browser.proc)
        if settings:
            unchanged()
