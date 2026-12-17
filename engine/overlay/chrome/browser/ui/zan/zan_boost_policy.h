#ifndef CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure C++20 policy, sanitization, CSS synthesis, and isolated-world script
// builders for per-host Arc Boosts (zero Chromium header dependencies).

inline constexpr size_t kMaxBoostHostBytes = 253;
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
inline constexpr int kBoostFontSizePctMin = 75;
inline constexpr int kBoostFontSizePctMax = 150;
inline constexpr int kBoostFontSizePctDefault = 100;
inline constexpr std::string_view kBoostStyleElementId = "__zan_boost_style__";

struct BoostConfig {
  std::string host;
  bool enabled = true;
  std::string color_hex;
  int color_contrast = kBoostColorContrastDefault;
  int color_lightness = kBoostColorLightnessDefault;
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

inline std::string SanitizeBoostFontFamily(std::string_view raw) {
  const std::string_view s = boost_detail::Trim(raw);
  return (s == "sans" || s == "serif" || s == "mono" || s == "rounded")
             ? std::string(s) : std::string();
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
  out.enabled = raw.enabled;
  out.color_hex = SanitizeBoostColorHex(raw.color_hex);
  out.color_contrast = std::clamp(raw.color_contrast, kBoostColorContrastMin, kBoostColorContrastMax);
  out.color_lightness = std::clamp(raw.color_lightness, kBoostColorLightnessMin, kBoostColorLightnessMax);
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
  return b.color_hex.empty() && !b.invert && b.font_family.empty() &&
         b.font_size_pct == kBoostFontSizePctDefault && b.text_case.empty() &&
         b.zapped_selectors.empty() && b.custom_css.empty();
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
  if (!html_filter.empty()) css += "html { filter: " + html_filter + " !important; }\n";
  if (b.invert) {
    css += "img, video, picture, canvas, svg image, [style*=\"background-image\"] "
           "{ filter: invert(1) hue-rotate(180deg) !important; }\n";
  }
  if (!b.font_family.empty()) {
    std::string_view stack =
        (b.font_family == "sans") ? "-apple-system, BlinkMacSystemFont, \"Segoe UI\", Roboto, Helvetica, Arial, sans-serif" :
        (b.font_family == "serif") ? "Georgia, \"Iowan Old Style\", \"Times New Roman\", Times, serif" :
        (b.font_family == "mono") ? "ui-monospace, \"SFMono-Regular\", Menlo, Consolas, \"Liberation Mono\", monospace" :
        (b.font_family == "rounded") ? "ui-rounded, \"SF Pro Rounded\", \"Hiragino Maru Gothic ProN\", Quicksand, sans-serif" : "";
    if (!stack.empty()) {
      css += "body, p, li, a, span, div, h1, h2, h3, h4, h5, h6, input, button, textarea { font-family: " +
             std::string(stack) + " !important; }\n";
      css += "code, pre, kbd, samp, code *, pre * { font-family: ui-monospace, \"SFMono-Regular\", Menlo, Consolas, monospace !important; }\n";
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
         "; const tmp = document.getElementById(\"__zan_zap_temp__\"); if (tmp) tmp.remove(); "
         "let el = document.getElementById(id); if (!css) { if (el) el.remove(); return false; } "
         "if (!el) { const root = document.head || document.documentElement; if (!root) return false; "
         "el = document.createElement(\"style\"); el.id = id; root.appendChild(el); } "
         "if (el.textContent !== css) el.textContent = css; return true; })();";
}

inline std::string BuildZapStartScript() {
  return R"JS((() => {
  if (typeof window.__zanZapStop === "function") window.__zanZapStop();
  window.__zanZapQueue = []; window.__zanZapCancelled = false;
  const esc = (s) => (window.CSS && typeof CSS.escape === "function") ? CSS.escape(s) : String(s).replace(/([^a-zA-Z0-9_-])/g, "\\$1");
  const isU = (sel) => { try { return document.querySelectorAll(sel).length === 1; } catch (_) { return false; } };
  const lbl = (el) => ((el.tagName ? el.tagName.toLowerCase() : "") + (el.id ? "#" + el.id : (el.classList && el.classList.length ? "." + Array.from(el.classList).slice(0, 2).join(".") : ""))).slice(0, 64);
  const mkSel = (el) => {
    if (!el || el === document.documentElement || el === document.body) return "";
    if (el.id) { const s = "#" + esc(el.id); if (isU(s)) return s; }
    const tid = el.getAttribute && el.getAttribute("data-testid");
    if (tid && !/[\x00-\x1f\x7f]/.test(tid)) { const s = "[data-testid=\"" + tid.replace(/\\/g, "\\\\").replace(/"/g, "\\\"") + "\"]"; if (isU(s)) return s; }
    const tag = el.tagName ? el.tagName.toLowerCase() : "";
    if (tag && el.classList && el.classList.length) {
      const cls = Array.from(el.classList).filter((c) => c && c.length < 48).slice(0, 2);
      if (cls.length) { const s = tag + "." + cls.map(esc).join("."); if (isU(s)) return s; }
    }
    const parts = []; let cur = el;
    while (cur && cur.nodeType === 1 && cur !== document.documentElement) {
      if (cur.id) { parts.unshift("#" + esc(cur.id)); const j = parts.join(" > "); if (isU(j)) return j; break; }
      let idx = 1, sib = cur.previousElementSibling;
      while (sib) { if (sib.tagName === cur.tagName) idx++; sib = sib.previousElementSibling; }
      parts.unshift(cur.tagName.toLowerCase() + ":nth-of-type(" + idx + ")");
      const j = parts.join(" > "); if (isU(j)) return j;
      cur = cur.parentElement;
    }
    return parts.join(" > ");
  };
  const root = document.documentElement || document.body; if (!root) return false;
  const box = document.createElement("div"); box.id = "__zan_zap_box__";
  box.style.cssText = "position:fixed;pointer-events:none;z-index:2147483647;display:none;box-sizing:border-box;border:2px solid #ef4444;background:rgba(239,68,68,0.14);border-radius:4px;";
  const tag = document.createElement("div"); tag.id = "__zan_zap_label__";
  tag.style.cssText = "position:fixed;pointer-events:none;z-index:2147483647;display:none;padding:2px 6px;border-radius:4px;background:#ef4444;color:#fff;font:600 11px/1.3 -apple-system,BlinkMacSystemFont,sans-serif;white-space:nowrap;";
  root.appendChild(box); root.appendChild(tag);
  const pick = (x, y) => { const e = document.elementFromPoint(x, y); return (!e || e === box || e === tag || e === document.documentElement || e === document.body) ? null : e; };
  const onMove = (e) => {
    const el = pick(e.clientX, e.clientY);
    if (!el) { box.style.display = "none"; tag.style.display = "none"; return; }
    const r = el.getBoundingClientRect();
    box.style.display = "block"; box.style.left = r.left + "px"; box.style.top = r.top + "px"; box.style.width = r.width + "px"; box.style.height = r.height + "px";
    tag.textContent = lbl(el); tag.style.display = "block";
    tag.style.left = Math.max(4, Math.min(window.innerWidth - 160, r.left)) + "px";
    tag.style.top = (r.top >= 24 ? r.top - 22 : r.bottom + 4) + "px";
  };
  const onClick = (e) => {
    e.preventDefault(); e.stopPropagation(); e.stopImmediatePropagation();
    const el = pick(e.clientX, e.clientY); if (!el) return;
    const sel = mkSel(el);
    if (sel && sel.length <= 512 && !/[{};\x00-\x1f\x7f]/.test(sel) && !/\/\*|\*\/|<\/style/i.test(sel) && !sel.endsWith("\\")) {
      const sroot = document.head || document.documentElement;
      if (sroot) {
        let tmp = document.getElementById("__zan_zap_temp__");
        if (!tmp) { tmp = document.createElement("style"); tmp.id = "__zan_zap_temp__"; sroot.appendChild(tmp); }
        tmp.textContent += sel + " { display: none !important; visibility: hidden !important; }\n";
      }
      window.__zanZapQueue.push(sel); box.style.display = "none"; tag.style.display = "none";
    }
  };
  const cancel = (e) => { e.preventDefault(); e.stopPropagation(); window.__zanZapCancelled = true; if (typeof window.__zanZapStop === "function") window.__zanZapStop(); };
  const onKey = (e) => { if (e.key === "Escape") cancel(e); };
  window.addEventListener("pointermove", onMove, true); window.addEventListener("click", onClick, true);
  window.addEventListener("keydown", onKey, true); window.addEventListener("contextmenu", cancel, true);
  window.__zanZapStop = () => {
    window.removeEventListener("pointermove", onMove, true); window.removeEventListener("click", onClick, true);
    window.removeEventListener("keydown", onKey, true); window.removeEventListener("contextmenu", cancel, true);
    box.remove(); tag.remove(); delete window.__zanZapStop;
  };
  return true;
})();)JS";
}

inline std::string BuildZapDrainScript() {
  return "(() => { const q = Array.isArray(window.__zanZapQueue) ? window.__zanZapQueue.splice(0) : []; "
         "const cancelled = Boolean(window.__zanZapCancelled); window.__zanZapCancelled = false; "
         "return { selectors: q, cancelled }; })();";
}

inline std::string BuildZapStopScript() {
  return "(() => { if (typeof window.__zanZapStop === \"function\") window.__zanZapStop(); "
         "window.__zanZapQueue = []; window.__zanZapCancelled = false; return true; })();";
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_BOOST_POLICY_H_
