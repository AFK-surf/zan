"""Offline regressions for native tab actions and their accessibility snapshots."""
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import tabs


class PinTest(unittest.TestCase):
    def test_reopen_after_delayed_move_and_animation(self):
        for pinned in (True, False):
            with self.subTest(pinned=pinned):
                old, moving, final = (70, 48, 35) if pinned else (35, 52, 70)
                title = "Tab actions fixture"
                divider = [("New Tab", (10, 50))]

                def row(y):
                    return title, (10, y)

                frames = [[row(old)] + divider, [row(old)] + divider,
                          [row(moving)] + divider, [row(final)] + divider,
                          [row(final)] + divider * 2, [row(final)] + divider,
                          divider, [row(final)] + divider, [row(final)] + divider]
                browser = Mock()
                browser.desktop.row_point.side_effect = lambda point: point
                # Reopening as soon as the menu closes still offers the old action.
                def action(point):
                    return "Unpin Tab" if point[1] < 50 else "Pin Tab"

                self.assertEqual(action(frames[0][0][1]), "Pin Tab" if pinned else "Unpin Tab")

                def until(description, observe, proc):
                    for index, frame in enumerate(frames):
                        browser.desktop.tab_buttons.return_value = frame
                        result = observe()
                        if result:
                            self.assertEqual(index, len(frames) - 1)
                            return result
                    self.fail(description)

                point = tabs.settled_tab_row(browser, until, title, pinned=pinned)
                self.assertEqual(action(point), "Unpin Tab" if pinned else "Pin Tab")


class PopupTest(unittest.TestCase):
    def setUp(self):
        self.desktop = self
        self.proc = None
        self.now = 0
        self.menu = False
        self.muted = False
        self.reopened = None
        self.rollback = {}
        self.checked = []
        for stub in (patch.object(tabs, "time", self), patch.object(tabs.sys, "platform", "darwin")):
            stub.start()
            self.addCleanup(stub.stop)

    def monotonic(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds

    def until(self, description, observe, proc, seconds=15):
        end = self.now + seconds
        while self.now < end:
            result = observe()
            if result:
                return result
            self.sleep(.1)
        raise RuntimeError(description)

    def check(self, stage):
        self.checked.append(stage)

    def control(self, title):
        return title

    def context_menu(self, title):
        self.menu = True
        if self.muted:
            self.reopened = self.now

    def click(self, action):
        self.assertTrue(self.menu)
        self.assertIn(action, ("Mute Tab", "Dismiss Context Menu"))
        self.muted = True
        self.menu = False

    def row_point(self, action):
        # Local and popup copies appear at different positions.
        return (50 if self.reopened is None or self.now - self.reopened < .05 else 100, 40)

    def find(self, label):
        if label == "Page":
            return [label]
        if label in ("Dismiss Context Menu", "Sidebar Context Menu"):
            return [label] if self.menu else []
        for subject in ("Page", "Tab"):
            if subject == "Tab" and not self.menu:
                continue
            muted = self.muted
            if self.reopened is not None and self.now - self.reopened >= self.rollback.get(subject, 10):
                muted = False
            if label == ("Unmute " if muted else "Mute ") + subject:
                return [label]
        return []

    def test_stable_popup(self):
        tabs.check_same_tab(self, self.until, "Page")
        self.assertFalse(self.menu)
        self.assertTrue(self.checked)

    def test_local_unmute_replaced_by_stale_popup(self):
        self.rollback["Tab"] = .05
        with self.assertRaisesRegex(AssertionError, "Mute Tab"):
            tabs.check_same_tab(self, self.until, "Page")
        self.assertFalse(self.checked)

    def test_conflicting_or_duplicate_menu_actions(self):
        for extra in ("Mute Tab", "Unmute Tab"):
            with self.subTest(extra=extra):
                self.muted = self.menu = False
                self.reopened = None
                find = self.find

                def overlap(label):
                    return find(label) + ([extra] if self.reopened is not None and label == extra else [])

                with patch.object(self, "find", overlap), self.assertRaises(AssertionError):
                    tabs.check_same_tab(self, self.until, "Page")
                self.assertFalse(self.checked)

    def test_rollback_while_dismiss_settles(self):
        for subject in ("Tab", "Page"):
            with self.subTest(subject=subject):
                self.muted = self.menu = False
                self.reopened = None
                self.rollback = {subject: .25}
                with self.assertRaisesRegex(AssertionError, "Mute " + subject):
                    tabs.check_same_tab(self, self.until, "Page")
                self.assertFalse(self.checked)


if __name__ == "__main__":
    unittest.main()
