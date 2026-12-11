"""Isolate native mute, with an independent clean profile for each audio condition."""
from itertools import groupby
import sys
import time


def exercise(browser, playing, until):
    title = "Tab actions fixture"
    target = browser.cdp("Target.createTarget", url="data:text/html,<title>Tab%20actions%20fixture</title>")["targetId"]
    browser.control(title)
    log = browser.profile / "mute-probe.log"
    def evidence(stage):
        events = [row for row, _ in groupby(log.read_text().splitlines())]
        print(stage, events, flush=True)
    def menu():
        browser.desktop.context_menu(browser.control(title))
        return until("native mute menu state", lambda: next((name for name in ("Unmute Tab", "Mute Tab")
                    if browser.desktop.find(name)), None), browser.proc)
    def dismiss():
        if sys.platform == "win32":
            browser.desktop.shortcut("{ESC}")
        else:
            browser.desktop.key(53)
        until("context menu dismissed", lambda: not browser.desktop.find("Dismiss Context Menu"), browser.proc)
    def refresh():
        # A genuine tab-strip change makes Chromium publish a fresh snapshot.
        spare = browser.cdp("Target.createTarget", url="about:blank")["targetId"]
        browser.cdp("Target.activateTarget", targetId=target)
        browser.cdp("Target.closeTarget", targetId=spare)
    if playing:
        session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
        reply = browser.cdp("Runtime.evaluate", session=session, awaitPromise=True, userGesture=True,
                            returnByValue=True, expression="""(async () => {
                const ctx = window.tone = new AudioContext();
                const osc = window.osc = ctx.createOscillator(), gain = ctx.createGain();
                gain.gain.value = 0.12;
                osc.connect(gain).connect(ctx.destination); osc.start();
                await ctx.resume(); return ctx.state;
            })()""")
        print("Fresh fixture audio context", reply, flush=True)
        browser.cdp("Target.detachFromTarget", sessionId=session)
        time.sleep(1)
        refresh()
        until("host snapshot reports audible fixture", lambda: "audible=1 muted=0" in log.read_text(), browser.proc)
    evidence("Before native click")
    original = menu()
    if original != "Mute Tab":
        raise AssertionError(f"Unexpected initial state {original}")
    control = browser.control(original)
    if sys.platform == "win32":
        control.iface_invoke.Invoke()
    else:
        browser.desktop.click(control)
    until("native click forwarded and accepted", lambda: "host replied true" in log.read_text(), browser.proc)
    until("original context menu closed", lambda: not browser.desktop.find("Dismiss Context Menu"), browser.proc)
    observed = menu()
    evidence("After native click")
    print("Immediate menu state:", playing, observed, flush=True)
    dismiss()
    refresh()
    until("fresh snapshot of the fixture after tab-strip change", lambda: "muted=1" in log.read_text(), browser.proc)
    refreshed = menu()
    evidence("After independent tab-strip change")
    print("Fresh menu state:", playing, refreshed, flush=True)
    dismiss()
    browser.check("tab mute diagnosis")
    if refreshed != "Unmute Tab":
        raise AssertionError("Native menu disagrees with an explicit muted snapshot")
    return observed
