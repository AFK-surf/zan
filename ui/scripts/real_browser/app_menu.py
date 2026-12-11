"""Exercise the Windows Zan menu entries which open Chromium browser pages."""
from urllib.parse import urlsplit


def check_pages(browser, until):
    def pages():
        return {t["targetId"]: t["url"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                if t["type"] == "page"}

    def window(target):
        return browser.cdp("Browser.getWindowForTarget", targetId=target)["windowId"]

    original, = pages()
    original_window = window(original)
    for label, host in (("History", "history"), ("Downloads", "downloads"),
                        ("Bookmarks", "bookmarks"), ("Extensions", "extensions")):
        browser.click("Zan Menu")

        def menu_item():
            # A toolbar button and a menu item can both be called Extensions.
            items = [el for el in browser.desktop.find(label) if el.element_info.control_type == "MenuItem"]
            if len(items) > 1:
                raise AssertionError(f"The open menu has duplicate {label} commands")
            return items[0] if items else None

        until(label + " menu item", menu_item, browser.proc).iface_invoke.Invoke()

        def opened():
            current = pages()
            if original not in current or len(current) > 2:
                raise AssertionError(f"{label} changed unrelated tabs: {current}")
            for target, url in current.items():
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
        browser.check("Zan Menu opened chrome://" + host)
        browser.cdp("Target.closeTarget", targetId=target)
        until("returned to the original tab after " + label,
              lambda: set(pages()) == {original}, browser.proc)
