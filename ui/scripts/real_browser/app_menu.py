"""Exercise Chromium pages opened from the Windows Zan menu and native Settings."""
from urllib.parse import urlsplit

import settings_local
from tabs import find_many


# A path through the menu: Bookmarks sits on its More Tools page (an in-place page of the same card).
MENU = ((("History",), "history"), (("Downloads",), "downloads"),
        (("More Tools", "Bookmarks"), "bookmarks"), (("Extensions",), "extensions"))
SETTINGS = (("Open History", "history"), ("Open Downloads", "downloads"),
            ("Open Bookmarks", "bookmarks"), ("Open Chromium Settings", "settings"),
            ("Close Settings", None))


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
        from win_uia import invoke_control
        browser.click("Zan Menu")
        for label in path:
            invoke_control(lambda label=label: menu_item(label))

    initial = pages()
    original, = initial
    original_window = window(original)

    def unchanged():
        if pages() != initial or window(original) != original_window:
            raise AssertionError("Settings changed the original page or tab set")

    for label, host in SETTINGS if settings else MENU:
        if settings:
            browser.open_settings()
            if label == SETTINGS[0][0]:
                settings_local.exercise(browser, until, unchanged)
            browser.fill("Filter Settings", "Chromium")
            if host is None:
                browser.control("Open History")
            browser.click(label, witness=("case_chromium_" + (host or "close"), "settings-chromium"),
                          preflight=unchanged)

            def dismissed():
                if host is None:
                    unchanged()
                return not any(
                    find_many(browser.desktop, (("Filter Settings", None), ("Close Settings", None))).values()
                )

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
