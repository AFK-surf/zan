#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_POLICY_H_

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

// Pure C++20 policy for Zan's customizable keyboard shortcuts.
// Zero Chromium/platform headers; wire IDs & format match settings_shortcuts.pion.

inline constexpr char kCustomShortcutsPref[] = "zan.custom_shortcuts";

inline constexpr unsigned kShortcutModCtrl = 1u << 0;
inline constexpr unsigned kShortcutModAlt = 1u << 1;
inline constexpr unsigned kShortcutModShift = 1u << 2;
inline constexpr unsigned kShortcutModCmd = 1u << 3;
inline constexpr unsigned kShortcutPrimaryModMask =
    kShortcutModCtrl | kShortcutModAlt | kShortcutModCmd;

enum class CustomShortcutCommand : int {
  kFocusAddressBar = 0,
  kNewTab,
  kCloseTab,
  kReopenClosedTab,
  kReload,
  kBack,
  kForward,
  kSearchTabs,
  kToggleSidebar,
  kSavePage,
  kFindInPage,
  kSettings,
  kDevTools,
  kCount,
};

struct CustomShortcutSpec {
  CustomShortcutCommand command;
  std::string_view id;
  std::string_view mac_default;
  std::string_view win_default;
  bool suppress_auto_repeat;
};

inline constexpr std::array<CustomShortcutSpec,
                            static_cast<size_t>(CustomShortcutCommand::kCount)>
    kCustomShortcutSpecs = {{
        {CustomShortcutCommand::kFocusAddressBar, "focusAddressBar", "Cmd+L", "Ctrl+L", true},
        {CustomShortcutCommand::kNewTab, "newTab", "Cmd+T", "Ctrl+T", true},
        {CustomShortcutCommand::kCloseTab, "closeTab", "Cmd+W", "Ctrl+W", true},
        {CustomShortcutCommand::kReopenClosedTab, "reopenClosedTab", "Shift+Cmd+T", "Ctrl+Shift+T", true},
        {CustomShortcutCommand::kReload, "reload", "Cmd+R", "Ctrl+R", false},
        {CustomShortcutCommand::kBack, "back", "Cmd+[", "Alt+Left", false},
        {CustomShortcutCommand::kForward, "forward", "Cmd+]", "Alt+Right", false},
        {CustomShortcutCommand::kSearchTabs, "searchTabs", "Shift+Cmd+A", "Ctrl+Shift+A", true},
        {CustomShortcutCommand::kToggleSidebar, "toggleSidebar", "Cmd+S", "Ctrl+Shift+S", true},
        {CustomShortcutCommand::kSavePage, "savePage", "Shift+Cmd+S", "Ctrl+S", true},
        {CustomShortcutCommand::kFindInPage, "findInPage", "Cmd+F", "Ctrl+F", false},
        {CustomShortcutCommand::kSettings, "settings", "Cmd+,", "", true},
        {CustomShortcutCommand::kDevTools, "devTools", "Alt+Cmd+I", "Ctrl+Shift+I", true},
    }};

struct CustomShortcutChord {
  unsigned mods = 0;
  std::string key;
  bool empty() const { return key.empty(); }
  bool operator==(const CustomShortcutChord&) const = default;
};

struct CustomShortcutOverride {
  CustomShortcutCommand command = CustomShortcutCommand::kFocusAddressBar;
  CustomShortcutChord chord;  // empty() == explicitly cleared/unbound.
  bool operator==(const CustomShortcutOverride&) const = default;
};

enum class CustomShortcutResolutionKind { kNotOverridden, kExecute, kSuppress };

struct CustomShortcutResolution {
  CustomShortcutResolutionKind kind = CustomShortcutResolutionKind::kNotOverridden;
  CustomShortcutCommand command = CustomShortcutCommand::kFocusAddressBar;
  bool suppress_auto_repeat = false;
};

inline const CustomShortcutSpec& GetCustomShortcutSpec(CustomShortcutCommand cmd) {
  return kCustomShortcutSpecs[static_cast<size_t>(cmd)];
}

inline std::optional<CustomShortcutCommand> FindCustomShortcutCommand(std::string_view id) {
  for (const auto& spec : kCustomShortcutSpecs) {
    if (spec.id == id) return spec.command;
  }
  return std::nullopt;
}

inline std::string_view CustomShortcutId(CustomShortcutCommand cmd) {
  return GetCustomShortcutSpec(cmd).id;
}

inline bool IsCustomShortcutSupportedOnPlatform(CustomShortcutCommand cmd, bool is_mac) {
  return is_mac || cmd != CustomShortcutCommand::kSettings;
}

inline std::string_view DefaultCustomShortcutWire(CustomShortcutCommand cmd, bool is_mac) {
  if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac)) return {};
  const auto& spec = GetCustomShortcutSpec(cmd);
  return is_mac ? spec.mac_default : spec.win_default;
}

inline std::string_view TrimAsciiWhitespace(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
    s.remove_suffix(1);
  return s;
}

inline bool AsciiCaseInsensitiveEq(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

inline unsigned ParseShortcutModifierToken(std::string_view token) {
  if (AsciiCaseInsensitiveEq(token, "Ctrl") || AsciiCaseInsensitiveEq(token, "Control") || token == "\xE2\x8C\x83")
    return kShortcutModCtrl;
  if (AsciiCaseInsensitiveEq(token, "Alt") || AsciiCaseInsensitiveEq(token, "Option") ||
      AsciiCaseInsensitiveEq(token, "Opt") || token == "\xE2\x8C\xA5")
    return kShortcutModAlt;
  if (AsciiCaseInsensitiveEq(token, "Shift") || token == "\xE2\x87\xA7")
    return kShortcutModShift;
  if (AsciiCaseInsensitiveEq(token, "Cmd") || AsciiCaseInsensitiveEq(token, "Command") ||
      AsciiCaseInsensitiveEq(token, "Meta") || AsciiCaseInsensitiveEq(token, "Win") || token == "\xE2\x8C\x98")
    return kShortcutModCmd;
  return 0u;
}

inline std::optional<std::string> NormalizeShortcutKeyToken(std::string_view token) {
  if (token.empty()) return std::nullopt;
  if (AsciiCaseInsensitiveEq(token, "Space") || token == " ") return std::string("Space");
  if (AsciiCaseInsensitiveEq(token, "Left") || token == "\xE2\x86\x90") return std::string("Left");
  if (AsciiCaseInsensitiveEq(token, "Right") || token == "\xE2\x86\x92") return std::string("Right");
  if (AsciiCaseInsensitiveEq(token, "Up") || token == "\xE2\x86\x91") return std::string("Up");
  if (AsciiCaseInsensitiveEq(token, "Down") || token == "\xE2\x86\x93") return std::string("Down");
  if (token.size() == 1) {
    const unsigned char c = static_cast<unsigned char>(token[0]);
    if (c >= 'a' && c <= 'z') return std::string(1, static_cast<char>(c - 'a' + 'A'));
    if (c >= 33 && c <= 126) return std::string(1, static_cast<char>(c));
  }
  return std::nullopt;
}

inline int ChordKeyToVKey(std::string_view key) {
  if (key.empty()) return 0;
  if (key == "Space") return 0x20;
  if (key == "Left") return 0x25;
  if (key == "Up") return 0x26;
  if (key == "Right") return 0x27;
  if (key == "Down") return 0x28;
  if (key.size() != 1) return 0;
  const char c = key[0];
  if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<int>(c);
  switch (c) {
    case ';': case ':': return 0xBA;
    case '=': case '+': return 0xBB;
    case ',': case '<': return 0xBC;
    case '-': case '_': return 0xBD;
    case '.': case '>': return 0xBE;
    case '/': case '?': return 0xBF;
    case '`': case '~': return 0xC0;
    case '[': case '{': return 0xDB;
    case '\\': case '|': return 0xDC;
    case ']': case '}': return 0xDD;
    case '\'': case '"': return 0xDE;
    case '!': return '1';
    case '@': return '2';
    case '#': return '3';
    case '$': return '4';
    case '%': return '5';
    case '^': return '6';
    case '&': return '7';
    case '*': return '8';
    case '(': return '9';
    case ')': return '0';
    default: return 0;
  }
}

inline std::optional<CustomShortcutChord> ParseCustomShortcutChord(std::string_view raw) {
  const std::string_view trimmed = TrimAsciiWhitespace(raw);
  if (trimmed.empty()) return CustomShortcutChord{};
  std::vector<std::string_view> tokens;
  size_t pos = 0;
  while (pos < trimmed.size()) {
    const size_t plus = trimmed.find('+', pos);
    if (plus == std::string_view::npos) {
      tokens.push_back(TrimAsciiWhitespace(trimmed.substr(pos)));
      break;
    }
    if (plus == pos) {
      if (plus + 1 == trimmed.size()) {
        tokens.push_back("+");
        break;
      }
      return std::nullopt;
    }
    tokens.push_back(TrimAsciiWhitespace(trimmed.substr(pos, plus - pos)));
    pos = plus + 1;
    if (pos == trimmed.size()) return std::nullopt;
  }
  if (tokens.empty()) return std::nullopt;
  unsigned mods = 0u;
  std::optional<std::string> key;
  for (size_t i = 0; i < tokens.size(); ++i) {
    const std::string_view tok = tokens[i];
    if (tok.empty()) return std::nullopt;
    if (i + 1 < tokens.size()) {
      const unsigned mod = ParseShortcutModifierToken(tok);
      if (mod == 0u || (mods & mod) != 0u) return std::nullopt;
      mods |= mod;
    } else {
      if (ParseShortcutModifierToken(tok) != 0u) return std::nullopt;
      key = NormalizeShortcutKeyToken(tok);
      if (!key || ChordKeyToVKey(*key) == 0) return std::nullopt;
    }
  }
  if (!key || (mods & kShortcutPrimaryModMask) == 0u) return std::nullopt;
  return CustomShortcutChord{mods, std::move(*key)};
}

inline std::string FormatCustomShortcutChord(const CustomShortcutChord& chord) {
  if (chord.empty()) return std::string();
  std::string out;
  auto append = [&](std::string_view part) {
    if (!out.empty()) out.push_back('+');
    out.append(part.data(), part.size());
  };
  if ((chord.mods & kShortcutModCtrl) != 0u) append("Ctrl");
  if ((chord.mods & kShortcutModAlt) != 0u) append("Alt");
  if ((chord.mods & kShortcutModShift) != 0u) append("Shift");
  if ((chord.mods & kShortcutModCmd) != 0u) append("Cmd");
  append(chord.key);
  return out;
}

inline CustomShortcutChord DefaultCustomShortcutChord(CustomShortcutCommand cmd, bool is_mac) {
  if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac)) return {};
  const auto parsed = ParseCustomShortcutChord(DefaultCustomShortcutWire(cmd, is_mac));
  return parsed ? *parsed : CustomShortcutChord{};
}

inline const CustomShortcutOverride* FindOverrideForCommand(
    const std::vector<CustomShortcutOverride>& overrides,
    CustomShortcutCommand cmd) {
  for (const auto& ov : overrides) {
    if (ov.command == cmd) return &ov;
  }
  return nullptr;
}

inline bool HasCustomOverrideForCommand(
    const std::vector<CustomShortcutOverride>& overrides,
    CustomShortcutCommand cmd) {
  return FindOverrideForCommand(overrides, cmd) != nullptr;
}

inline CustomShortcutChord GetEffectiveShortcutChord(
    const std::vector<CustomShortcutOverride>& overrides,
    CustomShortcutCommand cmd,
    bool is_mac) {
  if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac)) return {};
  if (const auto* ov = FindOverrideForCommand(overrides, cmd)) return ov->chord;
  return DefaultCustomShortcutChord(cmd, is_mac);
}

inline std::vector<CustomShortcutOverride> SanitizeCustomShortcuts(
    const std::vector<std::pair<std::string, std::string>>& raw_entries,
    bool is_mac) {
  constexpr size_t kCount = static_cast<size_t>(CustomShortcutCommand::kCount);
  std::array<std::optional<CustomShortcutChord>, kCount> by_cmd;
  for (const auto& [id, raw_keys] : raw_entries) {
    const auto cmd = FindCustomShortcutCommand(id);
    if (!cmd || !IsCustomShortcutSupportedOnPlatform(*cmd, is_mac)) continue;
    const auto chord = ParseCustomShortcutChord(raw_keys);
    if (!chord) continue;
    if (*chord == DefaultCustomShortcutChord(*cmd, is_mac)) {
      by_cmd[static_cast<size_t>(*cmd)].reset();
      continue;
    }
    by_cmd[static_cast<size_t>(*cmd)] = *chord;
  }
  std::vector<CustomShortcutChord> claimed;
  for (size_t i = 0; i < kCount; ++i) {
    const auto cmd = static_cast<CustomShortcutCommand>(i);
    if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac)) continue;
    if (!by_cmd[i].has_value()) {
      const auto def = DefaultCustomShortcutChord(cmd, is_mac);
      if (!def.empty()) claimed.push_back(def);
    }
  }
  std::vector<CustomShortcutOverride> out;
  for (size_t i = 0; i < kCount; ++i) {
    const auto cmd = static_cast<CustomShortcutCommand>(i);
    if (!IsCustomShortcutSupportedOnPlatform(cmd, is_mac) || !by_cmd[i].has_value()) continue;
    const CustomShortcutChord& chord = *by_cmd[i];
    if (!chord.empty()) {
      bool collision = false;
      for (const auto& c : claimed) {
        if (c == chord) {
          collision = true;
          break;
        }
      }
      if (collision) continue;
      claimed.push_back(chord);
    }
    out.push_back(CustomShortcutOverride{static_cast<CustomShortcutCommand>(i), chord});
  }
  return out;
}

inline bool ApplyCustomShortcutEdit(
    const std::vector<CustomShortcutOverride>& current,
    std::string_view id,
    std::string_view raw_keys,
    bool is_mac,
    std::vector<CustomShortcutOverride>* out_next,
    std::string* out_error = nullptr) {
  const auto cmd = FindCustomShortcutCommand(id);
  if (!cmd || !IsCustomShortcutSupportedOnPlatform(*cmd, is_mac)) {
    if (out_error) *out_error = "invalid_shortcut";
    return false;
  }
  const auto chord = ParseCustomShortcutChord(raw_keys);
  if (!chord) {
    if (out_error) *out_error = "invalid_shortcut";
    return false;
  }
  constexpr size_t kCount = static_cast<size_t>(CustomShortcutCommand::kCount);
  if (!chord->empty()) {
    for (size_t i = 0; i < kCount; ++i) {
      const auto other = static_cast<CustomShortcutCommand>(i);
      if (other != *cmd && IsCustomShortcutSupportedOnPlatform(other, is_mac) &&
          GetEffectiveShortcutChord(current, other, is_mac) == *chord) {
        if (out_error) *out_error = "shortcut_conflict";
        return false;
      }
    }
  }
  std::vector<CustomShortcutOverride> next;
  const CustomShortcutChord def = DefaultCustomShortcutChord(*cmd, is_mac);
  for (size_t i = 0; i < kCount; ++i) {
    const auto c = static_cast<CustomShortcutCommand>(i);
    if (!IsCustomShortcutSupportedOnPlatform(c, is_mac)) continue;
    if (c == *cmd) {
      if (*chord != def) next.push_back(CustomShortcutOverride{c, *chord});
    } else if (const auto* ov = FindOverrideForCommand(current, c)) {
      next.push_back(*ov);
    }
  }
  if (out_next) *out_next = std::move(next);
  return true;
}

inline unsigned PackShortcutMods(bool shift, bool ctrl, bool alt, bool cmd) {
  return (ctrl ? kShortcutModCtrl : 0u) | (alt ? kShortcutModAlt : 0u) |
         (shift ? kShortcutModShift : 0u) | (cmd ? kShortcutModCmd : 0u);
}

inline CustomShortcutResolution ResolveCustomShortcut(
    const std::vector<CustomShortcutOverride>& overrides,
    bool is_mac,
    int vkey,
    bool shift,
    bool ctrl,
    bool alt,
    bool cmd) {
  if (overrides.empty() || vkey == 0) return {};
  const unsigned mods = PackShortcutMods(shift, ctrl, alt, cmd);
  if ((mods & kShortcutPrimaryModMask) == 0u) return {};
  for (const auto& ov : overrides) {
    if (!IsCustomShortcutSupportedOnPlatform(ov.command, is_mac)) continue;
    if (!ov.chord.empty() && ov.chord.mods == mods && ChordKeyToVKey(ov.chord.key) == vkey) {
      return CustomShortcutResolution{
          CustomShortcutResolutionKind::kExecute, ov.command,
          GetCustomShortcutSpec(ov.command).suppress_auto_repeat};
    }
  }
  for (const auto& ov : overrides) {
    if (!IsCustomShortcutSupportedOnPlatform(ov.command, is_mac)) continue;
    const CustomShortcutChord def = DefaultCustomShortcutChord(ov.command, is_mac);
    if (!def.empty() && def.mods == mods && ChordKeyToVKey(def.key) == vkey) {
      return CustomShortcutResolution{CustomShortcutResolutionKind::kSuppress, ov.command, false};
    }
  }
  return {};
}

struct PolicyAcceleratorBinding {
  int vkey = 0;
  unsigned mods = 0;
  CustomShortcutCommand command = CustomShortcutCommand::kFocusAddressBar;
  bool operator==(const PolicyAcceleratorBinding&) const = default;
};

inline std::vector<PolicyAcceleratorBinding> GetCustomBindingsToRegister(
    const std::vector<CustomShortcutOverride>& overrides,
    bool is_mac) {
  std::vector<PolicyAcceleratorBinding> out;
  for (const auto& ov : overrides) {
    if (!IsCustomShortcutSupportedOnPlatform(ov.command, is_mac) || ov.chord.empty()) continue;
    const int vkey = ChordKeyToVKey(ov.chord.key);
    if (vkey != 0) out.push_back(PolicyAcceleratorBinding{vkey, ov.chord.mods, ov.command});
  }
  return out;
}

inline std::vector<PolicyAcceleratorBinding> GetDisplacedDefaultBindings(
    const std::vector<CustomShortcutOverride>& overrides,
    bool is_mac) {
  std::vector<PolicyAcceleratorBinding> out;
  for (const auto& ov : overrides) {
    if (!IsCustomShortcutSupportedOnPlatform(ov.command, is_mac)) continue;
    const CustomShortcutChord def = DefaultCustomShortcutChord(ov.command, is_mac);
    const int vkey = ChordKeyToVKey(def.key);
    if (!def.empty() && vkey != 0)
      out.push_back(PolicyAcceleratorBinding{vkey, def.mods, ov.command});
  }
  return out;
}

template <typename Fn>
class CustomShortcutsObserverTable {
 public:
  uint64_t Register(Fn cb) {
    if (!cb) return 0;
    const uint64_t token = next_token_++;
    entries_.emplace_back(token, std::move(cb));
    return token;
  }
  void Unregister(uint64_t token) {
    if (token == 0) return;
    std::erase_if(entries_, [token](const auto& e) { return e.first == token; });
  }
  void Notify() {
    auto snapshot = entries_;
    for (const auto& [token, cb] : snapshot) {
      if (cb) cb();
    }
  }
  size_t size() const { return entries_.size(); }

 private:
  uint64_t next_token_ = 1;
  std::vector<std::pair<uint64_t, Fn>> entries_;
};

template <void (*Unreg)(uint64_t)>
class ScopedShortcutToken {
 public:
  ScopedShortcutToken() = default;
  explicit ScopedShortcutToken(uint64_t token) : token_(token) {}
  ScopedShortcutToken(const ScopedShortcutToken&) = delete;
  ScopedShortcutToken& operator=(const ScopedShortcutToken&) = delete;
  ScopedShortcutToken(ScopedShortcutToken&& o) noexcept
      : token_(std::exchange(o.token_, 0)) {}
  ScopedShortcutToken& operator=(ScopedShortcutToken&& o) noexcept {
    if (this != &o) {
      Reset();
      token_ = std::exchange(o.token_, 0);
    }
    return *this;
  }
  ~ScopedShortcutToken() { Reset(); }
  void Reset() {
    if (token_ != 0) Unreg(std::exchange(token_, 0));
  }
  uint64_t token() const { return token_; }
  explicit operator bool() const { return token_ != 0; }

 private:
  uint64_t token_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CUSTOM_SHORTCUTS_POLICY_H_
