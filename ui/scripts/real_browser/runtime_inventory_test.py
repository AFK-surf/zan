"""An observed action cannot cover another button or create another waiver."""
from runtime_inventory import check_debt, check_receipts, direct_methods, table

rows = [
    "case_create\tprofiles\tButton/Add Profile\t0\tactivate\tcreateProfile",
    "gap:historical\tsidebar\tButton/Toggle Sidebar\t0\tactivate\ttoggleSidebar",
]
baseline = table(rows)
receipts = {("case_create", "profiles", "Button/Add Profile", "0", "activate", "createProfile")}
check_receipts(baseline, receipts)
for replacement, verify in [
    ("exempt:review fixture", lambda current: check_debt(current, baseline)),
    ("case_create", lambda current: check_receipts(current, receipts)),
]:
    changed = table([rows[0], rows[1].replace("gap:historical", replacement)])
    try:
        verify(changed)
    except ValueError:
        continue
    raise AssertionError(f"False coverage through {replacement}")


def rejects(check, why):
    try:
        check()
    except ValueError:
        return
    raise AssertionError(why)


def source_mutations():
    from pathlib import Path
    import shutil
    from tempfile import TemporaryDirectory
    from inventory import UI, inventory
    from runtime_inventory import TABLE
    from source_inventory import LEGACY, SOURCE, compare, rows as source_rows

    runtime = table(TABLE.read_text(encoding="utf8").splitlines())
    recorded = source_rows(SOURCE.read_text(encoding="utf8").splitlines())
    compare(inventory(), recorded, recorded, runtime)
    add_button = '''shell_ui::shell_settings_press_row(
        g, "Downloads", "shield-filled", "Downloads", fn() { "Downloads" },
        fn() { (store.invoke)("executeCommand", json_obj_str("command", "openDownloads")) }, group=2,
      )
      '''
    settings_row = 'shell_ui::shell_settings_press_row(\n        g,\n        "Open Chromium Settings",'
    hook = 'let _ = root.on_key_first(fn(k : view::Key) -> Bool {'
    key = '''\n    if k.mods == ui::mod_alt && k.code == ui::key_of_char('h') {
      (store.invoke)("executeCommand", json_obj_str("command", "openHistory"))
      return true
    }'''
    mute = '(store.invoke)("setTabMuted", json_obj_int_bool(tid, "muted", next_muted))'
    variants = [
        ("Chromium category Downloads", "overlay_view", settings_row, add_button + settings_row),
        ("Alt+H", "overlay_view", hook, hook + key),
        ("duplicate command row", "overlay_view", '("new_tab", "New Tab", mod_k("T")),',
         '("new_tab", "New Tab", mod_k("T")),\n    ("new_tab", "Another Tab", ""),'),
        ("existing Mute callback", "context_menu", mute, mute + '\n            (store.invoke)("toggleSidebar", "{}")'),
    ]
    with TemporaryDirectory() as temp:
        packages = Path(temp) / "packages"
        shutil.copytree(UI, packages)
        for name, filename, needle, replacement in variants:
            path = packages / "zan_shell" / "src" / (filename + ".pion")
            original = path.read_text(encoding="utf8")
            if original.count(needle) != 1:
                raise AssertionError("Update mutation anchor: " + name)
            path.write_text(original.replace(needle, replacement), encoding="utf8")
            actual = inventory(packages)
            rejects(lambda: compare(actual, recorded, recorded, runtime), name + " escaped source discovery")
            updated = {k: (recorded.get(k, (LEGACY, ""))[0], methods) for k, (_, methods) in actual.items()}
            rejects(lambda: compare(actual, updated, recorded, runtime), name + " escaped by updating the waiver")
            if name == "Alt+H":
                moved = replacement.replace("key_of_char('h')", "key_of_char('j')")
                path.write_text(original.replace(needle, moved), encoding="utf8")
                changed_key = inventory(packages)
                if len(changed_key) != len(actual):
                    raise AssertionError("Changing a keyboard shortcut unexpectedly changed call count")
                rejects(lambda: compare(changed_key, updated, updated, runtime), "Alt+J inherited Alt+H's exemption")
            path.write_text(original, encoding="utf8")
            print("Rejected source mutation and attempted exemption:", name)

    mute_key, = [k for k, (s, m) in runtime.items() if k[1] == "Button/Mute Tab" and m == "setTabMuted"]
    revised = dict(runtime)
    revised[mute_key] = runtime[mute_key][0], "setTabMuted,toggleSidebar"
    rejects(lambda: check_debt(revised, runtime), "An existing gap acquired another method")


source_mutations()


# A callback's follow-up request cannot satisfy an input binding. A second
# direct call stays visible even when its method is also used by a reply.
assert direct_methods(["overlay\tdirect\tshowProfileInWindow", "overlay\treply\toverlayClose"],
                      "overlay") == ["showProfileInWindow"]
assert direct_methods(["overlay\treply\tshowProfileInWindow"], "overlay") == []
assert direct_methods(["overlay\tdirect\tshowProfileInWindow", "overlay\tdirect\toverlayClose"],
                      "overlay") == ["showProfileInWindow", "overlayClose"]
