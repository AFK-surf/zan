#ifndef CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure C++20 policy, sanitization, CSS synthesis, and isolated-world script
// builders for per-host Arc Boosts (zero Chromium header dependencies).

inline constexpr size_t kMaxBoostHostBytes = 253;
inline constexpr size_t kMaxBoostNameBytes = 64;
inline constexpr size_t kMaxBoostUrlBytes = 4096;
inline constexpr size_t kMaxBoostSelectors = 64;
inline constexpr size_t kMaxBoostSelectorBytes = 512;
inline constexpr size_t kMaxBoostCustomCssBytes = 32768;

inline constexpr int kBoostColorContrastMin = 0;
inline constexpr int kBoostColorContrastMax = 100;
inline constexpr int kBoostColorContrastDefault = 50;
inline constexpr int kBoostColorLightnessMin = 0;
inline constexpr int kBoostColorLightnessMax = 100;
inline constexpr int kBoostColorLightnessDefault = 50;
inline constexpr int kBoostColorSaturationMin = 0;
inline constexpr int kBoostColorSaturationMax = 100;
inline constexpr int kBoostColorSaturationDefault = 100;
inline constexpr int kBoostFontSizePctMin = 75;
inline constexpr int kBoostFontSizePctMax = 150;
inline constexpr int kBoostFontSizePctDefault = 100;
inline constexpr std::string_view kBoostStyleElementId = "__zan_boost_style__";

struct BoostConfig {
  std::string host;
  std::string name;
  bool enabled = true;
  std::string color_hex;
  int color_contrast = kBoostColorContrastDefault;
  int color_lightness = kBoostColorLightnessDefault;
  int color_saturation = kBoostColorSaturationDefault;
  bool invert = false;
  std::string font_family;
  int font_size_pct = kBoostFontSizePctDefault;
  std::string text_case;
  std::vector<std::string> zapped_selectors;
  std::string custom_css;
};

namespace boost_detail {

constexpr bool IsWs(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
constexpr char Lower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}
constexpr std::string_view Trim(std::string_view sv) noexcept {
  while (!sv.empty() && IsWs(sv.front())) sv.remove_prefix(1);
  while (!sv.empty() && IsWs(sv.back())) sv.remove_suffix(1);
  return sv;
}
constexpr bool EqCi(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (Lower(a[i]) != Lower(b[i])) return false;
  return true;
}
constexpr bool ContainsCi(std::string_view h, std::string_view n) noexcept {
  if (n.empty() || h.size() < n.size()) return false;
  for (size_t i = 0; i + n.size() <= h.size(); ++i)
    if (EqCi(h.substr(i, n.size()), n)) return true;
  return false;
}
constexpr int HexVal(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
  return -1;
}
constexpr char HexChar(unsigned int v) noexcept {
  constexpr std::string_view kD = "0123456789abcdef";
  return kD[v & 0xFu];
}
inline std::string RgbToHex(int r, int g, int b) {
  const auto ur = static_cast<unsigned int>(std::clamp(r, 0, 255));
  const auto ug = static_cast<unsigned int>(std::clamp(g, 0, 255));
  const auto ub = static_cast<unsigned int>(std::clamp(b, 0, 255));
  std::string out = "#000000";
  out[1] = HexChar(ur >> 4); out[2] = HexChar(ur);
  out[3] = HexChar(ug >> 4); out[4] = HexChar(ug);
  out[5] = HexChar(ub >> 4); out[6] = HexChar(ub);
  return out;
}
constexpr bool IsBlockedBareScheme(std::string_view scheme) noexcept {
  constexpr std::array<std::string_view, 12> kBlocked = {
      "about", "blob", "chrome", "data", "devtools", "file",
      "ftp", "javascript", "mailto", "view-source", "ws", "wss"};
  for (std::string_view b : kBlocked)
    if (EqCi(scheme, b)) return true;
  return false;
}
constexpr bool IsValidPort(std::string_view port) noexcept {
  if (port.empty() || port.size() > 5) return false;
  unsigned int v = 0;
  for (char c : port) {
    if (c < '0' || c > '9') return false;
    v = v * 10u + static_cast<unsigned int>(c - '0');
  }
  return v >= 1u && v <= 65535u;
}
inline std::string TruncateUtf8Safe(std::string_view input, size_t max_bytes) {
  std::string out;
  out.reserve(std::min(input.size(), max_bytes));
  for (char c : input) {
    if (c == '\0') continue;
    if (out.size() >= max_bytes) break;
    out.push_back(c);
  }
  if (!out.empty() && out.size() == max_bytes) {
    size_t start = out.size() - 1;
    while (start > 0 && out.size() - start < 4 &&
           (static_cast<unsigned char>(out[start]) & 0xC0u) == 0x80u) {
      --start;
    }
    const unsigned char lead = static_cast<unsigned char>(out[start]);
    size_t need = 0;
    if ((lead & 0x80u) == 0x00u) need = 1;
    else if ((lead & 0xE0u) == 0xC0u) need = 2;
    else if ((lead & 0xF0u) == 0xE0u) need = 3;
    else if ((lead & 0xF8u) == 0xF0u) need = 4;
    if (need == 0 || start + need > out.size()) out.resize(start);
  }
  return out;
}

}  // namespace boost_detail

inline std::string NormalizeBoostHost(std::string_view url_or_host) {
  std::string_view s = boost_detail::Trim(url_or_host);
  if (s.empty() || s.size() > kMaxBoostUrlBytes) return {};
  for (char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20u || u == 0x7Fu) return {};
  }
  std::string_view authority;
  const size_t sep = s.find("://");
  if (sep != std::string_view::npos) {
    const std::string_view scheme = s.substr(0, sep);
    if (!boost_detail::EqCi(scheme, "http") &&
        !boost_detail::EqCi(scheme, "https")) return {};
    std::string_view rest = s.substr(sep + 3);
    const size_t end = rest.find_first_of("/?#");
    authority = rest.substr(0, end);
    if (const size_t at = authority.rfind('@'); at != std::string_view::npos)
      authority.remove_prefix(at + 1);
  } else {
    if (s.find_first_of("/?#@\\") != std::string_view::npos) return {};
    authority = s;
  }
  if (authority.empty() || authority.front() == ':' || authority.front() == '[')
    return {};
  std::string_view host = authority;
  if (const size_t colon = authority.find(':'); colon != std::string_view::npos) {
    const std::string_view prefix = authority.substr(0, colon);
    const std::string_view port = authority.substr(colon + 1);
    if (sep == std::string_view::npos && boost_detail::IsBlockedBareScheme(prefix))
      return {};
    if (!boost_detail::IsValidPort(port)) return {};
    host = prefix;
  }
  if (host.size() > 1 && host.back() == '.') host.remove_suffix(1);
  if (host.empty() || host.size() > kMaxBoostHostBytes ||
      host.front() == '.' || host.back() == '.') return {};
  std::string out;
  out.reserve(host.size());
  size_t label_len = 0;
  char prev = '\0';
  for (char c : host) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u >= 0x80u || boost_detail::IsWs(c)) return {};
    const char lc = boost_detail::Lower(c);
    if (lc == '.') {
      if (label_len == 0 || prev == '-') return {};
      label_len = 0; prev = lc; out.push_back(lc); continue;
    }
    if (!((lc >= 'a' && lc <= 'z') || (lc >= '0' && lc <= '9') || lc == '-'))
      return {};
    if ((label_len == 0 && lc == '-') || ++label_len > 63) return {};
    prev = lc; out.push_back(lc);
  }
  return (label_len == 0 || prev == '-') ? std::string() : out;
}

inline std::string SanitizeBoostColorHex(std::string_view raw) {
  const std::string_view t = boost_detail::Trim(raw);
  if (t.size() != 7 || t.front() != '#') return {};
  std::string out = "#000000";
  for (size_t i = 1; i < 7; ++i) {
    if (boost_detail::HexVal(t[i]) < 0) return {};
    out[i] = boost_detail::Lower(t[i]);
  }
  return out;
}

inline std::string SanitizeBoostName(std::string_view raw) {
  const std::string_view s = boost_detail::Trim(raw);
  if (s.empty()) return {};
  for (char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20u || u == 0x7Fu) return {};
  }
  const std::string truncated =
      boost_detail::TruncateUtf8Safe(s, kMaxBoostNameBytes);
  return std::string(boost_detail::Trim(truncated));
}

struct BoostFontSpec {
  std::string_view key;
  std::string_view stack;
  std::string_view extra_decls;
  bool is_mono;
};

inline constexpr std::array<BoostFontSpec, 19> kBoostFontSpecs = {{
    {"sans",
     "-apple-system, BlinkMacSystemFont, \"Segoe UI\", Roboto, Helvetica, Arial, sans-serif",
     "", false},
    {"serif",
     "Georgia, \"Iowan Old Style\", \"Times New Roman\", Times, serif",
     "", false},
    {"mono",
     "ui-monospace, \"SFMono-Regular\", Menlo, Consolas, \"Liberation Mono\", monospace",
     "", true},
    {"rounded",
     "ui-rounded, \"SF Pro Rounded\", \"Hiragino Maru Gothic ProN\", Quicksand, sans-serif",
     "", false},
    {"sans-bold",
     "-apple-system, BlinkMacSystemFont, \"Segoe UI\", Roboto, Helvetica, Arial, sans-serif",
     " font-weight: 700 !important;", false},
    {"sans-light",
     "-apple-system, BlinkMacSystemFont, \"Segoe UI\", Roboto, Helvetica, Arial, sans-serif",
     " font-weight: 300 !important;", false},
    {"serif-bold",
     "Georgia, \"Iowan Old Style\", \"Times New Roman\", Times, serif",
     " font-weight: 700 !important;", false},
    {"mono-bold",
     "ui-monospace, \"SFMono-Regular\", Menlo, Consolas, \"Liberation Mono\", monospace",
     " font-weight: 600 !important;", true},
    {"grotesk",
     "\"Helvetica Neue\", Inter, Arial, -apple-system, sans-serif",
     " letter-spacing: -0.015em !important;", false},
    {"editorial",
     "\"Iowan Old Style\", \"Palatino Linotype\", Palatino, Georgia, serif",
     " letter-spacing: 0.005em !important;", false},
    {"classic",
     "Baskerville, \"Times New Roman\", Times, Georgia, serif",
     "", false},
    {"typewriter",
     "\"American Typewriter\", \"Courier New\", Courier, ui-monospace, monospace",
     "", true},
    {"humanist",
     "Optima, \"Gill Sans\", \"Segoe UI\", \"Trebuchet MS\", sans-serif",
     "", false},
    {"compact",
     "\"Avenir Next Condensed\", \"Arial Narrow\", \"Roboto Condensed\", -apple-system, sans-serif",
     " letter-spacing: -0.02em !important;", false},
    {"display",
     "Didot, \"Bodoni MT\", \"Playfair Display\", Georgia, serif",
     " font-weight: 700 !important;", false},
    {"book",
     "Charter, \"Book Antiqua\", Palatino, Georgia, serif",
     " font-weight: 300 !important;", false},
    {"code",
     "\"JetBrains Mono\", \"Fira Code\", \"SFMono-Regular\", Menlo, Consolas, monospace",
     " font-weight: 500 !important;", true},
    {"heavy",
     "Impact, \"Arial Black\", \"SF Pro Display\", -apple-system, sans-serif",
     " font-weight: 700 !important;", false},
    {"subtle",
     "\"Avenir Next\", \"Helvetica Neue\", \"Segoe UI Light\", -apple-system, sans-serif",
     " font-weight: 300 !important; letter-spacing: 0.015em !important;", false},
}};

inline const BoostFontSpec* FindBoostFontSpec(std::string_view key) {
  for (const BoostFontSpec& spec : kBoostFontSpecs) {
    if (spec.key == key) return &spec;
  }
  return nullptr;
}

inline std::string SanitizeBoostFontFamily(std::string_view raw) {
  const std::string_view s = boost_detail::Trim(raw);
  return FindBoostFontSpec(s) ? std::string(s) : std::string();
}

inline std::string SanitizeBoostTextCase(std::string_view raw) {
  const std::string_view s = boost_detail::Trim(raw);
  return (s == "uppercase" || s == "lowercase") ? std::string(s) : std::string();
}

inline std::string SanitizeBoostSelector(std::string_view raw) {
  const std::string_view s = boost_detail::Trim(raw);
  if (s.empty() || s.size() > kMaxBoostSelectorBytes || s.back() == '\\')
    return {};
  for (char c : s) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (c == '{' || c == '}' || c == ';' || u < 0x20u || u == 0x7Fu) return {};
  }
  if (s.find("/*") != std::string_view::npos ||
      s.find("*/") != std::string_view::npos ||
      boost_detail::ContainsCi(s, "</style")) {
    return {};
  }
  return std::string(s);
}

// Match Pion's boost_css_lines: trim ASCII space, tab, CR and LF, then
// count line breaks, including any blank lines inside the remaining text.
inline int CountBoostCssLines(std::string_view css) {
  css = boost_detail::Trim(css);
  return css.empty() ? 0 : 1 + static_cast<int>(std::count(css.begin(), css.end(), '\n'));
}

inline void UpdateBoostCustomCss(BoostConfig& config,
                                 std::optional<std::string_view> css) {
  if (css)
    config.custom_css = *css;
}

inline BoostConfig SanitizeBoost(const BoostConfig& raw) {
  BoostConfig out;
  out.host = NormalizeBoostHost(raw.host);
  out.name = SanitizeBoostName(raw.name);
  out.enabled = raw.enabled;
  out.color_hex = SanitizeBoostColorHex(raw.color_hex);
  out.color_contrast = std::clamp(raw.color_contrast, kBoostColorContrastMin, kBoostColorContrastMax);
  out.color_lightness = std::clamp(raw.color_lightness, kBoostColorLightnessMin, kBoostColorLightnessMax);
  out.color_saturation = std::clamp(raw.color_saturation, kBoostColorSaturationMin, kBoostColorSaturationMax);
  out.invert = raw.invert;
  out.font_family = SanitizeBoostFontFamily(raw.font_family);
  out.font_size_pct = std::clamp(raw.font_size_pct, kBoostFontSizePctMin, kBoostFontSizePctMax);
  out.text_case = SanitizeBoostTextCase(raw.text_case);
  std::set<std::string> seen;
  for (const std::string& sel : raw.zapped_selectors) {
    if (out.zapped_selectors.size() >= kMaxBoostSelectors) break;
    if (std::string clean = SanitizeBoostSelector(sel);
        !clean.empty() && seen.insert(clean).second) {
      out.zapped_selectors.push_back(std::move(clean));
    }
  }
  out.custom_css = boost_detail::TruncateUtf8Safe(raw.custom_css, kMaxBoostCustomCssBytes);
  return out;
}

inline bool IsBoostDefaultEmpty(const BoostConfig& b) {
  return b.color_hex.empty() &&
         b.color_saturation == kBoostColorSaturationDefault &&
         !b.invert && b.font_family.empty() &&
         b.font_size_pct == kBoostFontSizePctDefault && b.text_case.empty() &&
         b.zapped_selectors.empty() && b.custom_css.empty();
}

struct ZapOp {
  enum class Kind { kAdd, kUndo };
  Kind kind = Kind::kAdd;
  std::string selector;
};

struct ZapEpochToken {
  uint64_t shared_profile_epoch = 0;
  uint64_t shared_host_epoch = 0;
  uint64_t local_profile_epoch = 0;
  uint64_t local_host_epoch = 0;
};

using ZapEpochMap = std::map<std::string, uint64_t>;

namespace boost_detail {

inline std::string ZapProfileEpochKey(std::string_view profile_id) {
  std::string key;
  key.reserve(2 + profile_id.size());
  key.append("p\n");
  key.append(profile_id);
  return key;
}

inline std::string ZapHostEpochKey(std::string_view profile_id,
                                   std::string_view host) {
  std::string key;
  key.reserve(3 + profile_id.size() + host.size());
  key.append("h\n");
  key.append(profile_id);
  key.push_back('\n');
  key.append(host);
  return key;
}

inline std::string ProfileMutationSeqKey(std::string_view profile_id) {
  std::string key;
  key.reserve(2 + profile_id.size());
  key.append("m\n");
  key.append(profile_id);
  return key;
}

inline uint64_t ReadZapEpoch(const ZapEpochMap& epochs,
                             const std::string& key) {
  auto it = epochs.find(key);
  return it != epochs.end() ? it->second : 0;
}

}  // namespace boost_detail

inline uint64_t ReadProfileMutationSeq(const ZapEpochMap& epochs,
                                       std::string_view profile_id) {
  if (profile_id.empty()) return 0;
  return boost_detail::ReadZapEpoch(
      epochs, boost_detail::ProfileMutationSeqKey(profile_id));
}

inline uint64_t BumpProfileMutationSeq(ZapEpochMap& epochs,
                                       std::string_view profile_id) {
  if (profile_id.empty()) return 0;
  return ++epochs[boost_detail::ProfileMutationSeqKey(profile_id)];
}

inline ZapEpochToken SnapshotZapEpoch(const ZapEpochMap& shared_epochs,
                                      const ZapEpochMap& local_host_epochs,
                                      uint64_t local_profile_epoch,
                                      std::string_view profile_id,
                                      std::string_view host) {
  return {
      boost_detail::ReadZapEpoch(shared_epochs,
                                 boost_detail::ZapProfileEpochKey(profile_id)),
      boost_detail::ReadZapEpoch(
          shared_epochs, boost_detail::ZapHostEpochKey(profile_id, host)),
      local_profile_epoch,
      boost_detail::ReadZapEpoch(local_host_epochs, std::string(host))};
}

inline bool CanCommitZapEpoch(const ZapEpochMap& shared_epochs,
                              const ZapEpochMap& local_host_epochs,
                              uint64_t current_local_profile_epoch,
                              const ZapEpochToken& token,
                              std::string_view expected_pid,
                              std::string_view current_pid,
                              std::string_view target_host) {
  return !target_host.empty() && expected_pid == current_pid &&
         token.local_profile_epoch == current_local_profile_epoch &&
         token.local_host_epoch ==
             boost_detail::ReadZapEpoch(local_host_epochs,
                                        std::string(target_host)) &&
         token.shared_profile_epoch ==
             boost_detail::ReadZapEpoch(
                 shared_epochs, boost_detail::ZapProfileEpochKey(current_pid)) &&
         token.shared_host_epoch ==
             boost_detail::ReadZapEpoch(
                 shared_epochs,
                 boost_detail::ZapHostEpochKey(current_pid, target_host));
}

inline void InvalidateLocalZapHostEpoch(ZapEpochMap& local_host_epochs,
                                        std::string_view host) {
  if (host.empty()) return;
  ++local_host_epochs[std::string(host)];
}

inline void InvalidateZapHostEpoch(ZapEpochMap& epochs,
                                   std::string_view profile_id,
                                   std::string_view host) {
  if (profile_id.empty() || host.empty()) return;
  ++epochs[boost_detail::ZapHostEpochKey(profile_id, host)];
}

inline void InvalidateZapProfileEpoch(ZapEpochMap& epochs,
                                      std::string_view profile_id) {
  if (profile_id.empty()) return;
  ++epochs[boost_detail::ZapProfileEpochKey(profile_id)];
  const std::string prefix = "h\n" + std::string(profile_id) + '\n';
  for (auto it = epochs.lower_bound(prefix);
       it != epochs.end() && it->first.size() >= prefix.size() &&
       it->first.compare(0, prefix.size(), prefix) == 0;) {
    it = epochs.erase(it);
  }
}

inline bool ApplyZapOps(BoostConfig& config, const std::vector<ZapOp>& ops) {
  config = SanitizeBoost(config);
  const std::vector<std::string> before = config.zapped_selectors;
  const bool was_enabled = config.enabled;
  for (const ZapOp& op : ops) {
    const std::string clean = SanitizeBoostSelector(op.selector);
    if (clean.empty()) continue;
    if (op.kind == ZapOp::Kind::kAdd) {
      if (std::find(config.zapped_selectors.begin(),
                    config.zapped_selectors.end(),
                    clean) != config.zapped_selectors.end()) {
        continue;
      }
      if (config.zapped_selectors.size() >= kMaxBoostSelectors) continue;
      config.zapped_selectors.push_back(clean);
    } else {
      auto it = std::find(config.zapped_selectors.begin(),
                          config.zapped_selectors.end(), clean);
      if (it != config.zapped_selectors.end()) {
        config.zapped_selectors.erase(it);
      }
    }
  }
  config = SanitizeBoost(config);
  bool has_net_new = false;
  for (const std::string& sel : config.zapped_selectors) {
    if (std::find(before.begin(), before.end(), sel) == before.end()) {
      has_net_new = true;
      break;
    }
  }
  if (has_net_new) config.enabled = true;
  return config.zapped_selectors != before || (!was_enabled && has_net_new);
}

inline std::string BuildBoostCss(const BoostConfig& raw) {
  const BoostConfig b = SanitizeBoost(raw);
  if (!b.enabled || b.host.empty() || IsBoostDefaultEmpty(b)) return {};
  std::string css;
  css.reserve(512 + b.custom_css.size());
  std::string html_filter = b.invert ? "invert(1) hue-rotate(180deg)" : "";

  if (!b.color_hex.empty()) {
    const int br = boost_detail::HexVal(b.color_hex[1]) * 16 + boost_detail::HexVal(b.color_hex[2]);
    const int bg = boost_detail::HexVal(b.color_hex[3]) * 16 + boost_detail::HexVal(b.color_hex[4]);
    const int bb = boost_detail::HexVal(b.color_hex[5]) * 16 + boost_detail::HexVal(b.color_hex[6]);
    int r = br, g = bg, bl = bb;
    if (b.color_lightness > 50) {
      const double t = static_cast<double>(b.color_lightness - 50) / 50.0 * 0.85;
      r = static_cast<int>(std::lround(br + (255.0 - br) * t));
      g = static_cast<int>(std::lround(bg + (255.0 - bg) * t));
      bl = static_cast<int>(std::lround(bb + (255.0 - bb) * t));
    } else if (b.color_lightness < 50) {
      const double t = static_cast<double>(50 - b.color_lightness) / 50.0 * 0.85;
      r = static_cast<int>(std::lround(br * (1.0 - t) + 14.0 * t));
      g = static_cast<int>(std::lround(bg * (1.0 - t) + 16.0 * t));
      bl = static_cast<int>(std::lround(bb * (1.0 - t) + 20.0 * t));
    }
    const double luma = (0.2126 * r + 0.7152 * g + 0.0722 * bl) / 255.0;
    const std::string bg_hex = boost_detail::RgbToHex(r, g, bl);
    const std::string_view fg_hex = (luma >= 0.52) ? "#111318" : "#f4f6fa";
    css += ":root { --zan-boost-accent: " + b.color_hex + "; --zan-boost-bg: " + bg_hex +
           "; --zan-boost-fg: " + std::string(fg_hex) + "; accent-color: " + b.color_hex + " !important; }\n";
    css += "html, body { background-color: " + bg_hex + " !important; color: " + std::string(fg_hex) + " !important; }\n";
    if (b.color_contrast != kBoostColorContrastDefault) {
      if (!html_filter.empty()) html_filter.push_back(' ');
      html_filter += "contrast(" + std::to_string(60 + (b.color_contrast * 80) / 100) + "%)";
    }
  }
  if (b.color_saturation != kBoostColorSaturationDefault) {
    if (!html_filter.empty()) html_filter.push_back(' ');
    html_filter += "saturate(" + std::to_string(b.color_saturation) + "%)";
  }
  if (!html_filter.empty()) css += "html { filter: " + html_filter + " !important; }\n";
  if (b.invert) {
    css += "img, video, picture, canvas, svg image, [style*=\"background-image\"] "
           "{ filter: invert(1) hue-rotate(180deg) !important; }\n";
  }
  if (!b.font_family.empty()) {
    if (const BoostFontSpec* spec = FindBoostFontSpec(b.font_family)) {
      css += "body, p, li, a, span, div, h1, h2, h3, h4, h5, h6, input, button, textarea { font-family: " +
             std::string(spec->stack) + " !important;" + std::string(spec->extra_decls) + " }\n";
      const std::string_view code_stack =
          spec->is_mono
              ? spec->stack
              : std::string_view("ui-monospace, \"SFMono-Regular\", Menlo, Consolas, monospace");
      css += "code, pre, kbd, samp, code *, pre * { font-family: " +
             std::string(code_stack) + " !important; }\n";
    }
  }
  if (b.font_size_pct != kBoostFontSizePctDefault)
    css += "html { zoom: " + std::to_string(b.font_size_pct) + "% !important; }\n";
  if (!b.text_case.empty()) {
    css += "body, p, li, a, span, div, h1, h2, h3, h4, h5, h6, input, button, textarea { text-transform: " +
           b.text_case + " !important; }\n";
    css += "code, pre, kbd, samp, code *, pre * { text-transform: none !important; }\n";
  }
  for (const std::string& sel : b.zapped_selectors)
    css += sel + " { display: none !important; visibility: hidden !important; }\n";
  if (!b.custom_css.empty()) {
    css += b.custom_css;
    if (css.back() != '\n') css.push_back('\n');
  }
  return css;
}

inline std::string EscapeJsStringLiteral(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 16);
  out.push_back('"');
  for (size_t i = 0; i < input.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(input[i]);
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c == '<') out += "\\u003C";
    else if (c == '>') out += "\\u003E";
    else if (c == 0xE2u && i + 2 < input.size() &&
             static_cast<unsigned char>(input[i + 1]) == 0x80u &&
             (static_cast<unsigned char>(input[i + 2]) == 0xA8u ||
              static_cast<unsigned char>(input[i + 2]) == 0xA9u)) {
      out += (static_cast<unsigned char>(input[i + 2]) == 0xA8u) ? "\\u2028" : "\\u2029";
      i += 2;
    } else if (c < 0x20u) {
      out += "\\u00"; out.push_back(boost_detail::HexChar(c >> 4)); out.push_back(boost_detail::HexChar(c));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  out.push_back('"');
  return out;
}

inline std::string BuildBoostInjectScript(std::string_view css) {
  return "(() => { const id = \"" + std::string(kBoostStyleElementId) +
         "\"; const css = " + EscapeJsStringLiteral(css) +
         "; let el = document.getElementById(id); if (!css) { if (el) el.remove(); return false; } "
         "if (!el) { const root = document.head || document.documentElement; if (!root) return false; "
         "el = document.createElement(\"style\"); el.id = id; root.appendChild(el); } "
         "if (el.textContent !== css) el.textContent = css; return true; })();";
}

inline std::string EscapeJsSelectorArray(
    const std::vector<std::string>& selectors) {
  std::string out = "[";
  bool first = true;
  std::set<std::string> seen;
  for (const std::string& raw : selectors) {
    if (seen.size() >= kMaxBoostSelectors) break;
    std::string clean = SanitizeBoostSelector(raw);
    if (clean.empty() || !seen.insert(clean).second) continue;
    if (!first) out.push_back(',');
    first = false;
    out += EscapeJsStringLiteral(clean);
  }
  out.push_back(']');
  return out;
}

inline std::string BuildZapStartScript(
    const std::vector<std::string>& existing_zapped_selectors = {}) {
  const std::string initial_json =
      EscapeJsSelectorArray(existing_zapped_selectors);
  return std::string(R"JS((() => {
  if (typeof window.__zanZapStop === "function") window.__zanZapStop();
  window.__zanZapOps = [];
  window.__zanZapCancelled = false;
  const MAX_ZAPS = 64;
  const esc = (s) => (window.CSS && typeof CSS.escape === "function") ? CSS.escape(s) : String(s).replace(/([^a-zA-Z0-9_-])/g, "\\$1");
  const isSafeSel = (sel) => {
    if (!sel || typeof sel !== "string" || sel.length > 512) return false;
    if (/[{};\x00-\x1f\x7f]/.test(sel) || /\/\*|\*\/|<\/style/i.test(sel) || sel.endsWith("\\")) return false;
    const lo = sel.trim().toLowerCase();
    if (!lo || lo === "html" || lo === "body" || lo === "*") return false;
    return true;
  };
  const querySafe = (sel, host) => {
    if (!isSafeSel(sel)) return [];
    try {
      const list = Array.from(document.querySelectorAll(sel));
      if (list.some((n) => n === document.documentElement || n === document.body)) return [];
      return list.filter((n) => n && n !== host && (!host || !host.contains(n)));
    } catch (_) { return []; }
  };
  const isUniqueFor = (sel, el, host) => {
    const m = querySafe(sel, host);
    return m.length === 1 && m[0] === el;
  };
  const isStableCls = (c) => c && c.length >= 2 && c.length < 48 &&
    !/^(css|sc|jsx|styled|emotion)-[a-z0-9]{5,}$/i.test(c) &&
    !/^[a-z]{1,2}[0-9a-f]{5,}$/i.test(c) && !/_[a-zA-Z0-9]{6,}$/.test(c) && !/[0-9]{4,}/.test(c);
  const buildUniqueSelector = (el, host) => {
    if (!el || el === document.documentElement || el === document.body) return "";
    if (el.id) { const s = "#" + esc(el.id); if (isUniqueFor(s, el, host)) return s; }
    const tid = el.getAttribute && el.getAttribute("data-testid");
    if (tid && !/[\x00-\x1f\x7f]/.test(tid)) {
      const s = "[data-testid=\"" + tid.replace(/\\/g, "\\\\").replace(/"/g, "\\\"") + "\"]";
      if (isUniqueFor(s, el, host)) return s;
    }
    const tag = el.tagName ? el.tagName.toLowerCase() : "";
    if (tag && el.classList && el.classList.length) {
      const cls = Array.from(el.classList).filter((c) => c && c.length < 48).slice(0, 2);
      if (cls.length) { const s = tag + "." + cls.map(esc).join("."); if (isUniqueFor(s, el, host)) return s; }
    }
    const parts = []; let cur = el;
    while (cur && cur.nodeType === 1 && cur !== document.documentElement) {
      if (cur !== el && cur.id) {
        const idSel = "#" + esc(cur.id);
        if (isUniqueFor(idSel, cur, host)) {
          parts.unshift(idSel);
          const j = parts.join(" > ");
          if (isUniqueFor(j, el, host)) return j;
          break;
        }
      }
      let idx = 1, sib = cur.previousElementSibling;
      while (sib) { if (sib.tagName === cur.tagName) idx++; sib = sib.previousElementSibling; }
      parts.unshift(cur.tagName.toLowerCase() + ":nth-of-type(" + idx + ")");
      const j = parts.join(" > "); if (isUniqueFor(j, el, host)) return j;
      cur = cur.parentElement;
    }
    const finalSel = parts.join(" > ");
    return isUniqueFor(finalSel, el, host) ? finalSel : "";
  };
  const mkRelatedSel = (el, host, fallback) => {
    const tag = el && el.tagName ? el.tagName.toLowerCase() : "";
    if (!tag || tag === "html" || tag === "body") return fallback;
    const cls = el.classList ? Array.from(el.classList).filter(isStableCls) : [];
    const cands = [];
    if (cls.length >= 2) cands.push(tag + "." + cls.slice(0, 2).map(esc).join("."));
    if (cls.length >= 1) cands.push(tag + "." + esc(cls[0]));
    const p = el.parentElement;
    if (p && p !== document.documentElement && p !== document.body) {
      const pTag = p.tagName ? p.tagName.toLowerCase() : "";
      if (p.id && isUniqueFor("#" + esc(p.id), p, host)) cands.push("#" + esc(p.id) + " > " + tag);
      const pCls = p.classList ? Array.from(p.classList).filter(isStableCls) : [];
      if (pTag && pCls.length) cands.push(pTag + "." + esc(pCls[0]) + " > " + tag);
    }
    const role = el.getAttribute && el.getAttribute("role");
    if (role && /^[a-zA-Z0-9_-]{2,32}$/.test(role)) cands.push(tag + "[role=\"" + role + "\"]");
    for (const cand of cands) {
      if (querySafe(cand, host).length >= 2) return cand;
    }
    return fallback;
  };
  const root = document.documentElement || document.body; if (!root) return false;
  const host = document.createElement("div");
  host.id = "__zan_zap_root__";
  host.style.cssText = "all:initial;position:fixed;inset:0;pointer-events:none;z-index:2147483647;";
  const shadow = host.attachShadow({ mode: "closed" });
  const style = document.createElement("style");
  style.textContent = [
    ":host{all:initial;position:fixed;inset:0;pointer-events:none;z-index:2147483647;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;}",
    "*{box-sizing:border-box;font-family:inherit;}",
    ".box,.pbox{position:fixed;pointer-events:none;border:1.5px solid #e5b832;background:rgba(229,184,50,0.14);border-radius:6px;}",
    ".box{display:none;}",
    ".card{position:fixed;pointer-events:auto;display:none;flex-direction:column;background:#ffffff;color:#1f2328;border-radius:12px;box-shadow:0 10px 30px rgba(0,0,0,0.24),0 0 0 1px rgba(0,0,0,0.08);overflow:hidden;min-width:260px;max-width:min(440px,calc(100vw - 24px));}",
    ".btns{display:flex;align-items:center;gap:8px;padding:8px 8px 7px;}",
    ".btn{appearance:none;border:none;border-radius:8px;padding:7px 12px;font-size:13px;font-weight:600;line-height:1.2;color:#ffffff;cursor:pointer;white-space:nowrap;}",
    ".btn-one{background:#f03e2f;}.btn-one:hover{background:#dc2f20;}",
    ".btn-all{background:linear-gradient(180deg,#ff6a2b,#ef4d23);flex:1;text-align:center;}.btn-all:hover{background:linear-gradient(180deg,#f55a1c,#df3f16);}",
    ".btn-cancel{background:#6b7075;}.btn-cancel:hover{background:#565b60;}",
    ".meta{display:flex;align-items:center;gap:8px;padding:6px 10px;background:#f3f4f6;border-top:1px solid rgba(0,0,0,0.06);font-size:11.5px;color:#57606a;}",
    ".cnt{font-weight:600;color:#24292f;flex-shrink:0;}",
    ".sel{overflow:hidden;text-overflow:ellipsis;white-space:nowrap;flex:1;min-width:0;font-family:ui-monospace,SFMono-Regular,Menlo,Consolas,monospace;}",
    ".done{position:fixed;right:16px;bottom:16px;pointer-events:auto;appearance:none;border:none;border-radius:8px;padding:7px 14px;background:#9e5428;color:#ffffff;font-size:13px;font-weight:600;cursor:pointer;box-shadow:0 3px 12px rgba(0,0,0,0.28);}",
    ".done:hover{background:#8b4720;}",
    ".unzap-wrap{position:fixed;left:16px;bottom:16px;display:none;align-items:flex-end;gap:8px;pointer-events:none;}",
    ".unzap-btn{pointer-events:auto;appearance:none;border:none;width:32px;height:32px;border-radius:8px;background:#9e5428;color:#ffffff;font-size:15px;font-weight:700;cursor:pointer;display:flex;align-items:center;justify-content:center;box-shadow:0 3px 12px rgba(0,0,0,0.28);}",
    ".unzap-btn:hover{background:#8b4720;}",
    ".unzap-tip{display:none;flex-direction:column;gap:3px;max-width:min(320px,calc(100vw - 80px));}",
    ".unzap-hint{font-size:11px;font-weight:500;color:rgba(255,255,255,0.86);text-shadow:0 1px 2px rgba(0,0,0,0.45);}",
    ".unzap-card{background:#ffffff;color:#1f2328;border-radius:8px;padding:6px 10px;font-size:11.5px;line-height:1.35;box-shadow:0 6px 20px rgba(0,0,0,0.24),0 0 0 1px rgba(0,0,0,0.08);word-break:break-all;}",
    "@media (prefers-color-scheme:light){.unzap-hint{color:#4b5563;text-shadow:none;}}"
  ].join("");
  shadow.appendChild(style);
  const previewLayer = document.createElement("div");
  const box = document.createElement("div"); box.className = "box";
  const card = document.createElement("div"); card.className = "card";
  const btns = document.createElement("div"); btns.className = "btns";
  const btnOne = document.createElement("button"); btnOne.type = "button"; btnOne.className = "btn btn-one"; btnOne.textContent = "Zap this";
  const btnAll = document.createElement("button"); btnAll.type = "button"; btnAll.className = "btn btn-all"; btnAll.textContent = "Zap all related elements";
  const btnCancel = document.createElement("button"); btnCancel.type = "button"; btnCancel.className = "btn btn-cancel"; btnCancel.textContent = "Cancel";
  btns.appendChild(btnOne); btns.appendChild(btnAll); btns.appendChild(btnCancel);
  const meta = document.createElement("div"); meta.className = "meta";
  const cntEl = document.createElement("span"); cntEl.className = "cnt";
  const selEl = document.createElement("span"); selEl.className = "sel";
  meta.appendChild(cntEl); meta.appendChild(selEl);
  card.appendChild(btns); card.appendChild(meta);
  const doneBtn = document.createElement("button"); doneBtn.type = "button"; doneBtn.className = "done"; doneBtn.textContent = "Done";
  const unzapWrap = document.createElement("div"); unzapWrap.className = "unzap-wrap";
  const unzapBtn = document.createElement("button"); unzapBtn.type = "button"; unzapBtn.className = "unzap-btn"; unzapBtn.textContent = "\u21A9"; unzapBtn.setAttribute("aria-label", "Restore last zapped element");
  const unzapTip = document.createElement("div"); unzapTip.className = "unzap-tip";
  const unzapHint = document.createElement("div"); unzapHint.className = "unzap-hint"; unzapHint.textContent = "\u2190 Click to unzap";
  const unzapCard = document.createElement("div"); unzapCard.className = "unzap-card";
  unzapTip.appendChild(unzapHint); unzapTip.appendChild(unzapCard);
  unzapWrap.appendChild(unzapBtn); unzapWrap.appendChild(unzapTip);
  shadow.appendChild(previewLayer); shadow.appendChild(box); shadow.appendChild(card); shadow.appendChild(doneBtn); shadow.appendChild(unzapWrap);
  root.appendChild(host);

  let zappedStack = )JS") + initial_json + std::string(R"JS(;
  const tempStyles = new Map();
  let selectedEl = null, singleSel = "", relatedSel = "", relatedPreviewEls = [];

  const addTempStyle = (sel) => {
    if (tempStyles.has(sel)) return;
    const sroot = document.head || document.documentElement;
    if (!sroot) return;
    const el = document.createElement("style");
    el.textContent = sel + " { display: none !important; visibility: hidden !important; }\n";
    sroot.appendChild(el);
    tempStyles.set(sel, el);
  };
  const removeTempStyle = (sel) => {
    const el = tempStyles.get(sel);
    if (el) { el.remove(); tempStyles.delete(sel); }
  };
  const clearAllTempStyles = () => {
    for (const el of tempStyles.values()) el.remove();
    tempStyles.clear();
  };
  const refreshUnzap = () => {
    if (zappedStack.length > 0) {
      unzapWrap.style.display = "flex";
      unzapCard.textContent = "Restore " + zappedStack[zappedStack.length - 1];
    } else {
      unzapWrap.style.display = "none";
      unzapTip.style.display = "none";
    }
  };
  refreshUnzap();
  window.__zanZapSync = (sels, clearPending) => {
    if (clearPending) {
      window.__zanZapOps.length = 0;
      clearAllTempStyles();
      zappedStack = Array.isArray(sels) ? sels.filter(isSafeSel) : [];
      refreshUnzap();
      return;
    }
    const next = Array.isArray(sels) ? sels.filter(isSafeSel) : [];
    const pendingAdds = new Set();
    for (const item of window.__zanZapOps) {
      if (!item || !isSafeSel(item.sel)) continue;
      if (item.op === "add") {
        if (!next.includes(item.sel) && next.length < MAX_ZAPS) next.push(item.sel);
        pendingAdds.add(item.sel);
      } else if (item.op === "undo") {
        const idx = next.indexOf(item.sel);
        if (idx >= 0) next.splice(idx, 1);
        pendingAdds.delete(item.sel);
      }
    }
    zappedStack = next;
    for (const key of Array.from(tempStyles.keys())) {
      if (!pendingAdds.has(key)) removeTempStyle(key);
    }
    refreshUnzap();
  };
  const clearPreview = () => { while (previewLayer.firstChild) previewLayer.removeChild(previewLayer.firstChild); };
  const placeBox = (r) => {
    box.style.display = "block";
    box.style.left = r.left + "px"; box.style.top = r.top + "px";
    box.style.width = r.width + "px"; box.style.height = r.height + "px";
  };
  const positionCard = (r) => {
    card.style.display = "flex";
    const cr = card.getBoundingClientRect();
    const cw = cr.width || 340, ch = cr.height || 80;
    const vw = window.innerWidth || 1024, vh = window.innerHeight || 768;
    const left = Math.max(12, Math.min(vw - cw - 12, r.left));
    const top = (r.bottom + 8 + ch <= vh - 12) ? (r.bottom + 8) : Math.max(12, r.top - ch - 8);
    card.style.left = left + "px"; card.style.top = top + "px";
  };
  const clearSelection = () => {
    selectedEl = null; singleSel = ""; relatedSel = ""; relatedPreviewEls = [];
    clearPreview(); box.style.display = "none"; card.style.display = "none";
  };
  const renderRelatedPreview = (targetSel, matches) => {
    cntEl.textContent = String(matches.length || 1);
    selEl.textContent = targetSel;
    clearPreview();
    const limit = Math.min(matches.length, 64);
    for (let i = 0; i < limit; i++) {
      const mr = matches[i].getBoundingClientRect();
      if (mr.width <= 0 && mr.height <= 0) continue;
      const pb = document.createElement("div"); pb.className = "pbox";
      pb.style.left = mr.left + "px"; pb.style.top = mr.top + "px";
      pb.style.width = mr.width + "px"; pb.style.height = mr.height + "px";
      previewLayer.appendChild(pb);
    }
  };
  const applyZap = (sel) => {
    if (!isSafeSel(sel)) return;
    if (zappedStack.includes(sel) || zappedStack.length >= MAX_ZAPS) { clearSelection(); return; }
    addTempStyle(sel);
    zappedStack.push(sel);
    window.__zanZapOps.push({ op: "add", sel });
    refreshUnzap();
    clearSelection();
  };
  const isOwnEvent = (e) => {
    if (!e) return false;
    if (e.target === host) return true;
    if (typeof e.composedPath === "function") return e.composedPath().includes(host);
    return false;
  };
  const pick = (x, y) => {
    const e = document.elementFromPoint(x, y);
    if (!e || e === host || host.contains(e) || e === document.documentElement || e === document.body) return null;
    return e;
  };

  btnOne.addEventListener("click", (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation();
    if (!selectedEl || !selectedEl.isConnected || !isUniqueFor(singleSel, selectedEl, host)) {
      clearSelection(); return;
    }
    applyZap(singleSel);
  });
  btnAll.addEventListener("click", (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation();
    const targetSel = relatedSel || singleSel;
    if (!selectedEl || !selectedEl.isConnected) { clearSelection(); return; }
    const liveEls = querySafe(targetSel, host);
    const sameSet = liveEls.length > 0 &&
      liveEls.includes(selectedEl) &&
      liveEls.length === relatedPreviewEls.length &&
      liveEls.every((n, i) => n === relatedPreviewEls[i]);
    if (!sameSet) {
      if (!liveEls.length || !liveEls.includes(selectedEl)) { clearSelection(); return; }
      relatedPreviewEls = liveEls;
      renderRelatedPreview(targetSel, liveEls);
      return;
    }
    applyZap(targetSel);
  });
  btnAll.addEventListener("pointerenter", (e) => {
    if (!e || !e.isTrusted || !selectedEl) return;
    const targetSel = relatedSel || singleSel;
    relatedPreviewEls = querySafe(targetSel, host);
    renderRelatedPreview(targetSel, relatedPreviewEls);
  });
  btnAll.addEventListener("pointerleave", (e) => {
    if (!e || !e.isTrusted) return;
    clearPreview();
    if (selectedEl) { cntEl.textContent = "1"; selEl.textContent = singleSel; }
  });
  btnCancel.addEventListener("click", (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation(); clearSelection();
  });
  doneBtn.addEventListener("click", (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation();
    window.__zanZapCancelled = true;
    if (typeof window.__zanZapStop === "function") window.__zanZapStop();
  });
  unzapBtn.addEventListener("pointerenter", (e) => {
    if (!e || !e.isTrusted) return;
    if (zappedStack.length > 0) unzapTip.style.display = "flex";
  });
  unzapBtn.addEventListener("pointerleave", (e) => {
    if (!e || !e.isTrusted) return;
    unzapTip.style.display = "none";
  });
  unzapBtn.addEventListener("click", (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation();
    if (!zappedStack.length) return;
    const popped = zappedStack.pop();
    removeTempStyle(popped);
    window.__zanZapOps.push({ op: "undo", sel: popped });
    refreshUnzap();
  });

  const onMove = (e) => {
    if (!e || !e.isTrusted || selectedEl || isOwnEvent(e)) return;
    const el = pick(e.clientX, e.clientY);
    if (!el) { box.style.display = "none"; return; }
    placeBox(el.getBoundingClientRect());
  };
  const onClick = (e) => {
    if (!e || !e.isTrusted || isOwnEvent(e)) return;
    e.preventDefault(); e.stopPropagation(); e.stopImmediatePropagation();
    const el = pick(e.clientX, e.clientY);
    if (!el) { clearSelection(); return; }
    const s1 = buildUniqueSelector(el, host);
    if (!isSafeSel(s1)) return;
    selectedEl = el;
    singleSel = s1;
    relatedSel = mkRelatedSel(el, host, s1);
    relatedPreviewEls = querySafe(relatedSel, host);
    clearPreview();
    const r = el.getBoundingClientRect();
    placeBox(r);
    cntEl.textContent = "1";
    selEl.textContent = singleSel;
    positionCard(r);
  };
  const onViewport = () => {
    if (!selectedEl) return;
    const r = selectedEl.getBoundingClientRect();
    placeBox(r); positionCard(r);
  };
  const cancelAll = (e) => {
    if (!e || !e.isTrusted) return;
    e.preventDefault(); e.stopPropagation();
    window.__zanZapCancelled = true;
    if (typeof window.__zanZapStop === "function") window.__zanZapStop();
  };
  const onKey = (e) => {
    if (!e || !e.isTrusted || e.key !== "Escape") return;
    e.preventDefault(); e.stopPropagation();
    if (selectedEl) { clearSelection(); return; }
    window.__zanZapCancelled = true;
    if (typeof window.__zanZapStop === "function") window.__zanZapStop();
  };
  window.addEventListener("pointermove", onMove, true);
  window.addEventListener("click", onClick, true);
  window.addEventListener("keydown", onKey, true);
  window.addEventListener("contextmenu", cancelAll, true);
  window.addEventListener("scroll", onViewport, true);
  window.addEventListener("resize", onViewport, true);
  window.__zanZapStop = () => {
    window.removeEventListener("pointermove", onMove, true);
    window.removeEventListener("click", onClick, true);
    window.removeEventListener("keydown", onKey, true);
    window.removeEventListener("contextmenu", cancelAll, true);
    window.removeEventListener("scroll", onViewport, true);
    window.removeEventListener("resize", onViewport, true);
    host.remove();
    clearAllTempStyles();
    delete window.__zanZapSync;
    delete window.__zanZapStop;
  };
  return true;
})();)JS");
}

inline std::string BuildZapSyncStateScript(
    const std::vector<std::string>& zapped_selectors,
    bool clear_pending = false) {
  return "(() => { if (typeof window.__zanZapSync === \"function\") { "
         "window.__zanZapSync(" + EscapeJsSelectorArray(zapped_selectors) +
         ", " + (clear_pending ? "true" : "false") +
         "); return true; } return false; })();";
}

inline std::string BuildZapDrainScript() {
  return "(() => { const ops = Array.isArray(window.__zanZapOps) ? window.__zanZapOps.splice(0) : []; "
         "const cancelled = Boolean(window.__zanZapCancelled); window.__zanZapCancelled = false; "
         "return { ops, cancelled }; })();";
}

inline std::string BuildZapStopAndDrainScript() {
  return "(() => { const ops = Array.isArray(window.__zanZapOps) ? window.__zanZapOps.splice(0) : []; "
         "window.__zanZapCancelled = false; "
         "if (typeof window.__zanZapStop === \"function\") window.__zanZapStop(); "
         "return { ops }; })();";
}

inline std::string BuildZapStopScript() {
  return "(() => { window.__zanZapOps = []; window.__zanZapCancelled = false; "
         "if (typeof window.__zanZapStop === \"function\") window.__zanZapStop(); "
         "return true; })();";
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_
