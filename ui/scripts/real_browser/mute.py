"""Check the menu and speaker immediately after native mute, on the same tab."""
import sys
import time


def check_mute(browser, until):
    title = "Audible mute fixture"
    target = browser.cdp("Target.createTarget", url="data:text/html,<title>Preparing%20audio</title>")["targetId"]
    browser.control("Preparing audio")
    session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    result = browser.cdp("Runtime.evaluate", session=session, userGesture=True, awaitPromise=True, returnByValue=True,
                         expression="""(async () => {
                             const ctx = window.audio = new AudioContext();
                             const osc = window.osc = ctx.createOscillator(), gain = ctx.createGain();
                             gain.gain.value = 0.12;
                             osc.connect(gain).connect(ctx.destination);
                             osc.start(); await ctx.resume(); return ctx.state;
                         })()""")
    if result["result"].get("value") != "running":
        raise AssertionError(f"Fixture audio could not start: {result}")
    # The title change publishes the fixture after audio has started. From the
    # first native click until both assertions below there is no host mutation
    # other than the user's Mute action.
    time.sleep(1)
    browser.cdp("Runtime.evaluate", session=session, expression="document.title = 'Audible mute fixture'")
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.control("Mute " + title)
    browser.desktop.context_menu(browser.control(title))
    item = browser.control("Mute Tab")
    if sys.platform == "win32":
        item.iface_invoke.Invoke()
    else:
        browser.desktop.click(item)
    until("original tab menu dismissed", lambda: not browser.desktop.find("Dismiss Context Menu"), browser.proc)
    # No page or tab interaction while waiting for the host's coalesced update.
    speaker = wait_for_unmute(browser.desktop, title)
    browser.desktop.context_menu(browser.control(title))
    menu = wait_for_unmute(browser.desktop, "Tab")
    print(f"Same-tab mute after bounded wait: menu={menu!r}, speaker={speaker!r}", flush=True)
    browser.check("native mute on an audible tab")
    if (menu, speaker) != ("Unmute Tab", "Unmute " + title):
        raise AssertionError(f"Expected both controls to offer Unmute on the same tab: menu={menu!r}, speaker={speaker!r}")
    browser.cdp("Target.closeTarget", targetId=target)


def wait_for_unmute(desktop, subject):
    expected, old = "Unmute " + subject, "Mute " + subject
    deadline = time.monotonic() + 2.0
    while True:
        if desktop.find(expected):
            return expected
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            return old if desktop.find(old) else "absent"
        time.sleep(min(.05, remaining))
