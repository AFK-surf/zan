#include <cassert>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_custom_shortcuts_policy.h"

namespace {

using zan::ApplyCustomShortcutEdit;
using zan::ChordKeyToVKey;
using zan::CustomShortcutChord;
using zan::CustomShortcutCommand;
using zan::CustomShortcutOverride;
using zan::CustomShortcutResolutionKind;
using zan::DefaultCustomShortcutChord;
using zan::FindCustomShortcutCommand;
using zan::FormatCustomShortcutChord;
using zan::GetEffectiveShortcutChord;
using zan::GetCustomBindingsToRegister;
using zan::GetDisplacedDefaultBindings;
using zan::HasCustomOverrideForCommand;
using zan::IsCustomShortcutSupportedOnPlatform;
using zan::PolicyAcceleratorBinding;
using zan::kShortcutModAlt;
using zan::kShortcutModCmd;
using zan::kShortcutModCtrl;
using zan::kShortcutModShift;
using zan::ParseCustomShortcutChord;
using zan::ResolveCustomShortcut;
using zan::SanitizeCustomShortcuts;

void TestParseAndFormat() {
  // Empty string means explicitly cleared.
  auto empty = ParseCustomShortcutChord("");
  assert(empty.has_value() && empty->empty());
  assert(FormatCustomShortcutChord(*empty).empty());

  // Canonical order: Ctrl+Alt+Shift+Cmd+<Key>
  auto chord = ParseCustomShortcutChord("Cmd+Shift+y");
  assert(chord.has_value());
  assert(chord->mods == (kShortcutModCmd | kShortcutModShift));
  assert(chord->key == "Y");
  assert(FormatCustomShortcutChord(*chord) == "Shift+Cmd+Y");

  // Arrow keys and glyph aliases
  auto left = ParseCustomShortcutChord("Alt+←");
  assert(left.has_value());
  assert(FormatCustomShortcutChord(*left) == "Alt+Left");
  assert(ChordKeyToVKey(left->key) == 0x25);

  auto right = ParseCustomShortcutChord("Alt+Right");
  assert(right.has_value());
  assert(FormatCustomShortcutChord(*right) == "Alt+Right");
  assert(ChordKeyToVKey(right->key) == 0x27);

  // Space and punctuation including literal '+'
  auto space = ParseCustomShortcutChord("Ctrl+Space");
  assert(space.has_value());
  assert(FormatCustomShortcutChord(*space) == "Ctrl+Space");
  assert(ChordKeyToVKey(space->key) == 0x20);

  auto plus = ParseCustomShortcutChord("Ctrl+Shift++");
  assert(plus.has_value());
  assert(plus->mods == (kShortcutModCtrl | kShortcutModShift));
  assert(plus->key == "+");
  assert(FormatCustomShortcutChord(*plus) == "Ctrl+Shift++");
  assert(ChordKeyToVKey(plus->key) == 0xBB);

  auto comma = ParseCustomShortcutChord("Cmd+,");
  assert(comma.has_value());
  assert(ChordKeyToVKey(comma->key) == 0xBC);

  // Invalid chords rejected (no primary modifier, duplicate modifier, missing key)
  assert(!ParseCustomShortcutChord("T").has_value());
  assert(!ParseCustomShortcutChord("Shift+T").has_value());
  assert(!ParseCustomShortcutChord("Cmd+").has_value());
  assert(!ParseCustomShortcutChord("Cmd+Cmd+T").has_value());
  assert(!ParseCustomShortcutChord("Cmd").has_value());
  assert(!ParseCustomShortcutChord("Bogus+T").has_value());
  assert(!ParseCustomShortcutChord("Cmd+Enter").has_value());
}

void TestDefaultsUniquePerPlatform() {
  assert(IsCustomShortcutSupportedOnPlatform(CustomShortcutCommand::kSettings, true));
  assert(!IsCustomShortcutSupportedOnPlatform(CustomShortcutCommand::kSettings, false));
  for (bool is_mac : {false, true}) {
    std::vector<CustomShortcutChord> seen;
    constexpr size_t kCount =
        static_cast<size_t>(CustomShortcutCommand::kCount);
    for (size_t i = 0; i < kCount; ++i) {
      const auto cmd = static_cast<CustomShortcutCommand>(i);
      const auto def = DefaultCustomShortcutChord(cmd, is_mac);
      if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac)) {
        assert(def.empty());
        continue;
      }
      assert(!def.empty());
      assert(ChordKeyToVKey(def.key) != 0);
      for (const auto& prev : seen) {
        assert(!(prev == def));
      }
      seen.push_back(def);
    }
    assert(seen.size() == (is_mac ? 13u : 12u));
  }
}

void TestSanitizeCorruptAndConflictsFailOpen() {
  for (bool is_mac : {false, true}) {
    const std::string primary = is_mac ? "Cmd" : "Ctrl";
    const std::string new_chord = primary + "+Shift+Y";
    const std::string taken_default = primary + "+W";  // Close Tab default
    const std::string own_default = primary + "+T";    // New Tab default

    std::vector<std::pair<std::string, std::string>> raw = {
        {"unknownCommand", primary + "+J"},
        {"reload", "Shift+R"},               // malformed (no primary mod)
        {"back", "not-a-chord"},             // malformed
        {"newTab", own_default},             // equals default -> dropped
        {"findInPage", new_chord},           // valid override
        {"savePage", new_chord},             // collides with findInPage -> dropped
        {"focusAddressBar", taken_default},  // collides with closeTab default -> dropped
        {"closeTab", ""},                    // valid explicit clear
    };
    // Note: because closeTab IS cleared, focusAddressBar taking primary+W is
    // actually free! Verify that explicitly:
    auto sanitized = SanitizeCustomShortcuts(raw, is_mac);
    // Expected kept: focusAddressBar (primary+W), closeTab (""), savePage (primary+Shift+Y; precedes findInPage in enum order)
    assert(sanitized.size() == 3);
    assert(sanitized[0].command == CustomShortcutCommand::kFocusAddressBar);
    assert(FormatCustomShortcutChord(sanitized[0].chord) == primary + "+W");
    assert(sanitized[1].command == CustomShortcutCommand::kCloseTab);
    assert(sanitized[1].chord.empty());
    assert(sanitized[2].command == CustomShortcutCommand::kSavePage);
    assert(FormatCustomShortcutChord(sanitized[2].chord) ==
           (is_mac ? "Shift+Cmd+Y" : "Ctrl+Shift+Y"));

    // Now test collision against a NON-overridden default (reload = primary+R).
    std::vector<std::pair<std::string, std::string>> raw_collide = {
        {"newTab", primary + "+R"},  // collides with reload default -> dropped
    };
    auto sanitized2 = SanitizeCustomShortcuts(raw_collide, is_mac);
    assert(sanitized2.empty());
  }
}

void TestApplyEditAndRuntimeResolution() {
  for (bool is_mac : {false, true}) {
    const std::string primary = is_mac ? "Cmd" : "Ctrl";
    std::vector<CustomShortcutOverride> state;
    std::string err;

    // Fast path: empty overrides -> kNotOverridden for everything.
    auto r0 = ResolveCustomShortcut(state, is_mac, 'T', false, !is_mac, false,
                                    is_mac);
    assert(r0.kind == CustomShortcutResolutionKind::kNotOverridden);

    // Remap newTab -> primary+Shift+Y
    assert(ApplyCustomShortcutEdit(state, "newTab", primary + "+Shift+Y",
                                   is_mac, &state, &err));
    assert(state.size() == 1);
    assert(HasCustomOverrideForCommand(state, CustomShortcutCommand::kNewTab));

    // Pressing primary+Shift+Y now executes kNewTab.
    auto r_new = ResolveCustomShortcut(state, is_mac, 'Y', true, !is_mac, false,
                                       is_mac);
    assert(r_new.kind == CustomShortcutResolutionKind::kExecute);
    assert(r_new.command == CustomShortcutCommand::kNewTab);
    assert(r_new.suppress_auto_repeat);

    // Pressing old default primary+T is now suppressed!
    auto r_old = ResolveCustomShortcut(state, is_mac, 'T', false, !is_mac,
                                       false, is_mac);
    assert(r_old.kind == CustomShortcutResolutionKind::kSuppress);
    assert(r_old.command == CustomShortcutCommand::kNewTab);

    // Pressing unrelated default primary+W is still kNotOverridden.
    auto r_other = ResolveCustomShortcut(state, is_mac, 'W', false, !is_mac,
                                         false, is_mac);
    assert(r_other.kind == CustomShortcutResolutionKind::kNotOverridden);

    // Conflict rejection: closeTab cannot take primary+Shift+Y.
    err.clear();
    assert(!ApplyCustomShortcutEdit(state, "closeTab", primary + "+Shift+Y",
                                    is_mac, &state, &err));
    assert(err == "shortcut_conflict");

    // Clear closeTab -> primary+W is now suppressed.
    assert(ApplyCustomShortcutEdit(state, "closeTab", "", is_mac, &state, &err));
    assert(state.size() == 2);
    assert(GetEffectiveShortcutChord(state, CustomShortcutCommand::kCloseTab,
                                     is_mac)
               .empty());
    auto r_cleared = ResolveCustomShortcut(state, is_mac, 'W', false, !is_mac,
                                           false, is_mac);
    assert(r_cleared.kind == CustomShortcutResolutionKind::kSuppress);
    assert(r_cleared.command == CustomShortcutCommand::kCloseTab);

    // Restoring newTab to its platform default removes its override.
    assert(ApplyCustomShortcutEdit(state, "newTab", primary + "+T", is_mac,
                                   &state, &err));
    assert(state.size() == 1);
    assert(!HasCustomOverrideForCommand(state, CustomShortcutCommand::kNewTab));
    auto r_restored = ResolveCustomShortcut(state, is_mac, 'T', false, !is_mac,
                                            false, is_mac);
    assert(r_restored.kind == CustomShortcutResolutionKind::kNotOverridden);

    // Invalid command ID rejected.
    err.clear();
    assert(!ApplyCustomShortcutEdit(state, "bogus", primary + "+J", is_mac,
                                    &state, &err));
    assert(err == "invalid_shortcut");
  }
}

}  // namespace

void TestWindowsSettingsUnsupported() {
  // Windows settings page has no `settings` shortcut row (macOS-only).
  std::vector<std::pair<std::string, std::string>> raw = {
      {"settings", "Ctrl+Shift+,"},
      {"newTab", "Ctrl+Shift+Y"},
  };
  auto sanitized = SanitizeCustomShortcuts(raw, /*is_mac=*/false);
  assert(sanitized.size() == 1);
  assert(sanitized[0].command == CustomShortcutCommand::kNewTab);

  std::vector<CustomShortcutOverride> state;
  std::string err;
  assert(!ApplyCustomShortcutEdit(state, "settings", "Ctrl+Shift+,",
                                  /*is_mac=*/false, &state, &err));
  assert(err == "invalid_shortcut");
  assert(state.empty());

  // Even if a stale override vector contains kSettings, Windows ignores it.
  auto chord = ParseCustomShortcutChord("Ctrl+Shift+,");
  assert(chord.has_value());
  std::vector<CustomShortcutOverride> stale = {
      {CustomShortcutCommand::kSettings, *chord},
  };
  auto res = ResolveCustomShortcut(stale, /*is_mac=*/false, 0xBC, true, true,
                                   false, false);
  assert(res.kind == CustomShortcutResolutionKind::kNotOverridden);
  assert(GetCustomBindingsToRegister(stale, /*is_mac=*/false).empty());
  assert(GetDisplacedDefaultBindings(stale, /*is_mac=*/false).empty());
}

void TestAcceleratorTableSyncLifecycle() {
  // Mirrors BrowserView::LoadAccelerators sync loop on Windows:
  // remap -> old default unregistered, custom registered;
  // clear -> old default unregistered;
  // reset -> old defaults restored, custom unregistered.
  struct AccelKey {
    int vkey;
    unsigned mods;
    bool operator==(const AccelKey&) const = default;
  };
  std::vector<std::pair<AccelKey, CustomShortcutCommand>> table = {
      {{'T', kShortcutModCtrl}, CustomShortcutCommand::kNewTab},
      {{'W', kShortcutModCtrl}, CustomShortcutCommand::kCloseTab},
      {{'S', kShortcutModCtrl | kShortcutModShift},
       CustomShortcutCommand::kToggleSidebar},
  };
  std::vector<AccelKey> fm = {
      {'T', kShortcutModCtrl},
      {'W', kShortcutModCtrl},
      {'S', kShortcutModCtrl | kShortcutModShift},
  };
  std::vector<AccelKey> registered;
  std::vector<std::pair<AccelKey, CustomShortcutCommand>> suppressed;

  auto fm_has = [&](AccelKey k) {
    for (const auto& a : fm)
      if (a == k) return true;
    return false;
  };
  auto fm_erase = [&](AccelKey k) {
    for (auto it = fm.begin(); it != fm.end(); ++it) {
      if (*it == k) {
        fm.erase(it);
        return;
      }
    }
  };
  auto table_has = [&](AccelKey k) {
    for (const auto& p : table)
      if (p.first == k) return true;
    return false;
  };
  auto sync = [&](const std::vector<CustomShortcutOverride>& overrides) {
    for (const auto& prev : registered) fm_erase(prev);
    registered.clear();
    for (const auto& [def_k, orig_cmd] : suppressed) {
      table.emplace_back(def_k, orig_cmd);
      fm.push_back(def_k);
    }
    suppressed.clear();
    for (const auto& d : GetDisplacedDefaultBindings(overrides, false)) {
      AccelKey dk{d.vkey, d.mods};
      for (auto it = table.begin(); it != table.end(); ++it) {
        if (it->first == dk) {
          fm_erase(dk);
          suppressed.emplace_back(dk, it->second);
          table.erase(it);
          break;
        }
      }
    }
    for (const auto& b : GetCustomBindingsToRegister(overrides, false)) {
      AccelKey ak{b.vkey, b.mods};
      if (!table_has(ak)) {
        fm.push_back(ak);
        registered.push_back(ak);
      }
    }
  };

  std::vector<CustomShortcutOverride> state;
  assert(ApplyCustomShortcutEdit(state, "newTab", "Ctrl+Shift+Y", false, &state));
  sync(state);
  assert(!fm_has({'T', kShortcutModCtrl}));
  assert(!table_has({'T', kShortcutModCtrl}));
  assert(fm_has({'Y', kShortcutModCtrl | kShortcutModShift}));
  assert(fm_has({'W', kShortcutModCtrl}));

  // Clear closeTab: Ctrl+W is unregistered.
  assert(ApplyCustomShortcutEdit(state, "closeTab", "", false, &state));
  sync(state);
  assert(!fm_has({'W', kShortcutModCtrl}));
  assert(!table_has({'W', kShortcutModCtrl}));

  // Rebind newTab to freed Ctrl+W: Ctrl+W becomes registered custom binding.
  assert(ApplyCustomShortcutEdit(state, "newTab", "Ctrl+W", false, &state));
  sync(state);
  assert(!fm_has({'Y', kShortcutModCtrl | kShortcutModShift}));
  assert(fm_has({'W', kShortcutModCtrl}));
  assert(!table_has({'W', kShortcutModCtrl}));

  // Reset to defaults: Ctrl+T and Ctrl+W restored to table + FocusManager.
  state.clear();
  sync(state);
  assert(fm_has({'T', kShortcutModCtrl}));
  assert(table_has({'T', kShortcutModCtrl}));
  assert(fm_has({'W', kShortcutModCtrl}));
  assert(table_has({'W', kShortcutModCtrl}));
  assert(registered.empty() && suppressed.empty());
}

zan::CustomShortcutsObserverTable<std::function<void()>>& TestObserverTable() {
  static zan::CustomShortcutsObserverTable<std::function<void()>> table;
  return table;
}

void UnregisterTestObserver(uint64_t token) {
  TestObserverTable().Unregister(token);
}

using TestSubscription = zan::ScopedShortcutToken<&UnregisterTestObserver>;

void TestObserverSubscriptionDeterministicUnregister() {
  auto& table = TestObserverTable();
  assert(table.size() == 0);

  int hits_a = 0;
  int hits_b = 0;
  auto state_a = std::make_shared<int>(42);
  std::weak_ptr<int> weak_a = state_a;
  auto state_b = std::make_shared<int>(99);
  std::weak_ptr<int> weak_b = state_b;

  {
    TestSubscription sub_a(table.Register([&hits_a, s = std::move(state_a)]() {
      hits_a += *s;
    }));
    TestSubscription sub_b(table.Register([&hits_b, s = std::move(state_b)]() {
      hits_b += *s;
    }));
    assert(table.size() == 2);
    assert(!weak_a.expired() && !weak_b.expired());

    table.Notify();
    assert(hits_a == 42 && hits_b == 99);

    // Closing window A immediately drops observer count and frees captured state
    // without waiting for another register or notify.
    sub_a.Reset();
    assert(table.size() == 1);
    assert(weak_a.expired());
    assert(!weak_b.expired());

    // Overwriting window B's subscription (e.g. repeated LoadAccelerators)
    // deterministically unregisters its prior token first.
    sub_b = TestSubscription(table.Register([&hits_b]() { hits_b += 1; }));
    assert(table.size() == 1);
    assert(weak_b.expired());

    table.Notify();
    assert(hits_a == 42 && hits_b == 100);
  }

  // Exiting scope destroys sub_b -> observer table immediately returns to 0.
  assert(table.size() == 0);
}

int main() {
  assert(FindCustomShortcutCommand("newTab") == CustomShortcutCommand::kNewTab);
  assert(!FindCustomShortcutCommand("nonexistent").has_value());
  TestParseAndFormat();
  TestDefaultsUniquePerPlatform();
  TestSanitizeCorruptAndConflictsFailOpen();
  TestApplyEditAndRuntimeResolution();
  TestWindowsSettingsUnsupported();
  TestAcceleratorTableSyncLifecycle();
  TestObserverSubscriptionDeterministicUnregister();
  std::cout << "custom_shortcuts_policy_test OK\n";
  return 0;
}
