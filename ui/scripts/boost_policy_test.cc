#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_boost_policy.h"

namespace {

using zan::BoostConfig;
using zan::BuildBoostCss;
using zan::BuildBoostInjectScript;
using zan::BuildZapDrainScript;
using zan::BuildZapStartScript;
using zan::BuildZapStopScript;
using zan::EscapeJsStringLiteral;
using zan::IsBoostDefaultEmpty;
using zan::kMaxBoostCustomCssBytes;
using zan::kMaxBoostHostBytes;
using zan::kMaxBoostSelectorBytes;
using zan::kMaxBoostSelectors;
using zan::NormalizeBoostHost;
using zan::SanitizeBoost;

void TestNormalizeBoostHost() {
  assert(NormalizeBoostHost("https://GitHub.COM/AFK-surf/zan") == "github.com");
  assert(NormalizeBoostHost("HTTP://Example.Com:8080/path?a=1#frag") ==
         "example.com");
  assert(NormalizeBoostHost("https://user:pass@Sub.Example.ORG:443/") ==
         "sub.example.org");
  assert(NormalizeBoostHost("http://localhost:3000/app") == "localhost");
  assert(NormalizeBoostHost("http://127.0.0.1:8000") == "127.0.0.1");
  assert(NormalizeBoostHost("  Example.COM.  ") == "example.com");
  assert(NormalizeBoostHost("xn--bcher-kva.example") ==
         "xn--bcher-kva.example");
  assert(NormalizeBoostHost("localhost:5173") == "localhost");

  // Disallowed schemes & malformed inputs.
  assert(NormalizeBoostHost("").empty());
  assert(NormalizeBoostHost("   \t\r\n  ").empty());
  assert(NormalizeBoostHost("chrome://settings").empty());
  assert(NormalizeBoostHost("chrome-extension://abcdef/popup.html").empty());
  assert(NormalizeBoostHost("file:///tmp/index.html").empty());
  assert(NormalizeBoostHost("about:blank").empty());
  assert(NormalizeBoostHost("javascript:alert(1)").empty());
  assert(NormalizeBoostHost("javascript:123").empty());
  assert(NormalizeBoostHost("data:text/html,hi").empty());
  assert(NormalizeBoostHost("ftp://example.com").empty());
  assert(NormalizeBoostHost("https://bad\nhost.com").empty());
  assert(NormalizeBoostHost("https://bad host.com").empty());
  assert(NormalizeBoostHost("https://bücher.example").empty());
  assert(NormalizeBoostHost("https://:8080").empty());
  assert(NormalizeBoostHost("https://example.com:0").empty());
  assert(NormalizeBoostHost("https://example.com:99999").empty());
  assert(NormalizeBoostHost("https://example.com:abc").empty());
  assert(NormalizeBoostHost("example..com").empty());
  assert(NormalizeBoostHost("-bad.example.com").empty());
  assert(NormalizeBoostHost("bad-.example.com").empty());
  assert(NormalizeBoostHost(".example.com").empty());

  // Label > 63 bytes rejected.
  const std::string long_label(64, 'a');
  assert(NormalizeBoostHost(long_label + ".com").empty());

  // Host > 253 bytes rejected, <= 253 accepted.
  std::string max_host;
  while (max_host.size() + 51 <= kMaxBoostHostBytes) {
    if (!max_host.empty()) {
      max_host.push_back('.');
    }
    max_host.append(50, 'a');
  }
  assert(max_host.size() <= kMaxBoostHostBytes);
  assert(NormalizeBoostHost(max_host) == max_host);

  std::string over_host = max_host;
  while (over_host.size() <= kMaxBoostHostBytes) {
    over_host += ".aaaaaaaaaa";
  }
  assert(NormalizeBoostHost(over_host).empty());
}

void TestSanitizeBoostAndDefaultEmpty() {
  BoostConfig empty_cfg;
  empty_cfg.host = "example.com";
  assert(IsBoostDefaultEmpty(SanitizeBoost(empty_cfg)));

  BoostConfig raw;
  raw.host = "HTTPS://Docs.Example.com/guide";
  raw.enabled = true;
  raw.color_hex = "  #A1B2C3 ";
  raw.color_contrast = 999;
  raw.color_lightness = -50;
  raw.invert = true;
  raw.font_family = "rounded";
  raw.font_size_pct = 240;
  raw.text_case = "uppercase";
  raw.zapped_selectors = {
      "  .ad-banner  ",
      ".ad-banner",  // duplicate
      "",
      "div { color: red }",
      "div}body{display:none}",
      "div</STYLE><script>alert(1)</script>",
      "div\nspan",
      "div /* comment",
      "*/ body",
      "@import url(https://evil.example/x.css); div",
      "div\\",
      std::string(kMaxBoostSelectorBytes + 1, 'a'),
      "#promo",
  };
  raw.custom_css = "body { opacity: 0.99; }";

  const BoostConfig clean = SanitizeBoost(raw);
  assert(clean.host == "docs.example.com");
  assert(clean.color_hex == "#a1b2c3");
  assert(clean.color_contrast == 100);
  assert(clean.color_lightness == 0);
  assert(clean.invert);
  assert(clean.font_family == "rounded");
  assert(clean.font_size_pct == 150);
  assert(clean.text_case == "uppercase");
  assert(clean.zapped_selectors.size() == 2);
  assert(clean.zapped_selectors[0] == ".ad-banner");
  assert(clean.zapped_selectors[1] == "#promo");
  assert(!IsBoostDefaultEmpty(clean));

  // Invalid colorHex, fontFamily, textCase, and lower-bound clamps.
  BoostConfig bad;
  bad.host = "example.com";
  bad.color_hex = "#fff";
  bad.color_contrast = -10;
  bad.color_lightness = 200;
  bad.font_family = "comic-sans";
  bad.font_size_pct = 10;
  bad.text_case = "capitalize";
  const BoostConfig sanitized_bad = SanitizeBoost(bad);
  assert(sanitized_bad.color_hex.empty());
  assert(sanitized_bad.color_contrast == 0);
  assert(sanitized_bad.color_lightness == 100);
  assert(sanitized_bad.font_family.empty());
  assert(sanitized_bad.font_size_pct == 75);
  assert(sanitized_bad.text_case.empty());

  // Cap zapped_selectors at 64 preserving order.
  BoostConfig many;
  many.host = "example.com";
  for (size_t i = 0; i < kMaxBoostSelectors + 20; ++i) {
    many.zapped_selectors.push_back("#item-" + std::to_string(i));
  }
  const BoostConfig capped = SanitizeBoost(many);
  assert(capped.zapped_selectors.size() == kMaxBoostSelectors);
  assert(capped.zapped_selectors.front() == "#item-0");
  assert(capped.zapped_selectors.back() == "#item-63");

  // Cap custom_css at 32,768 bytes without splitting or corrupting UTF-8.
  // 2-byte, 3-byte, and 4-byte UTF-8 chars landing EXACTLY on 32,768 stay intact.
  {
    BoostConfig exact2;
    exact2.host = "example.com";
    exact2.custom_css.assign(kMaxBoostCustomCssBytes - 2, 'a');
    exact2.custom_css += "\xC3\xA9";  // 2-byte 'é' -> exact 32768
    const BoostConfig r = SanitizeBoost(exact2);
    assert(r.custom_css.size() == kMaxBoostCustomCssBytes);
    assert(r.custom_css.substr(kMaxBoostCustomCssBytes - 2) == "\xC3\xA9");
  }
  {
    BoostConfig exact3;
    exact3.host = "example.com";
    exact3.custom_css.assign(kMaxBoostCustomCssBytes - 3, 'a');
    exact3.custom_css += "\xE4\xB8\xAD";  // 3-byte '中' -> exact 32768
    const BoostConfig r = SanitizeBoost(exact3);
    assert(r.custom_css.size() == kMaxBoostCustomCssBytes);
    assert(r.custom_css.substr(kMaxBoostCustomCssBytes - 3) == "\xE4\xB8\xAD");
  }
  {
    BoostConfig exact4;
    exact4.host = "example.com";
    exact4.custom_css.assign(kMaxBoostCustomCssBytes - 4, 'a');
    exact4.custom_css += "\xF0\x9F\x98\x80";  // 4-byte '😀' -> exact 32768
    const BoostConfig r = SanitizeBoost(exact4);
    assert(r.custom_css.size() == kMaxBoostCustomCssBytes);
    assert(r.custom_css.substr(kMaxBoostCustomCssBytes - 4) == "\xF0\x9F\x98\x80");
  }
  // 2/3/4-byte UTF-8 chars crossing 32,768 by 1+ bytes are cleanly dropped.
  {
    BoostConfig cross2;
    cross2.host = "example.com";
    cross2.custom_css.assign(kMaxBoostCustomCssBytes - 1, 'a');
    cross2.custom_css += "\xC3\xA9";
    assert(SanitizeBoost(cross2).custom_css.size() == kMaxBoostCustomCssBytes - 1);
  }
  {
    BoostConfig cross3;
    cross3.host = "example.com";
    cross3.custom_css.assign(kMaxBoostCustomCssBytes - 1, 'a');
    cross3.custom_css += "\xE4\xB8\xAD";
    assert(SanitizeBoost(cross3).custom_css.size() == kMaxBoostCustomCssBytes - 1);
  }
  {
    BoostConfig cross4;
    cross4.host = "example.com";
    cross4.custom_css.assign(kMaxBoostCustomCssBytes - 3, 'a');
    cross4.custom_css += "\xF0\x9F\x98\x80";  // 4-byte crossing by 1 byte
    assert(SanitizeBoost(cross4).custom_css.size() == kMaxBoostCustomCssBytes - 3);
  }
}

void TestBoostCssSummaryAndOptionalUpdate() {
  assert(zan::CountBoostCssLines("") == 0);
  assert(zan::CountBoostCssLines(" \t\r\n ") == 0);
  assert(zan::CountBoostCssLines("\r\n p {} \r\n\r\n a {}\r\n") == 3);
  assert(zan::CountBoostCssLines("a {}\rb {}") == 1);
  assert(zan::CountBoostCssLines("\v") == 1);
  assert(zan::CountBoostCssLines("\xC2\xA0") == 1);

  BoostConfig saved;
  saved.custom_css = "p {}\na {}";
  zan::UpdateBoostCustomCss(saved, std::nullopt);
  assert(saved.custom_css == "p {}\na {}");
  zan::UpdateBoostCustomCss(saved, std::string_view{});
  assert(saved.custom_css.empty());
  zan::UpdateBoostCustomCss(saved, "b {}");
  assert(saved.custom_css == "b {}");
}

void TestBuildBoostCss() {
  // Disabled boost produces empty CSS.
  BoostConfig disabled;
  disabled.host = "example.com";
  disabled.enabled = false;
  disabled.invert = true;
  disabled.zapped_selectors = {".ad"};
  assert(BuildBoostCss(disabled).empty());

  // Light tint chooses dark ink; dark tint chooses light ink.
  BoostConfig light_tint;
  light_tint.host = "example.com";
  light_tint.color_hex = "#ffffff";
  light_tint.color_lightness = 80;
  light_tint.color_contrast = 75;
  const std::string light_css = BuildBoostCss(light_tint);
  assert(light_css.find("--zan-boost-accent: #ffffff") != std::string::npos);
  assert(light_css.find("color: #111318 !important") != std::string::npos);
  assert(light_css.find("contrast(120%)") != std::string::npos);

  BoostConfig dark_tint;
  dark_tint.host = "example.com";
  dark_tint.color_hex = "#101820";
  dark_tint.color_lightness = 10;
  const std::string dark_css = BuildBoostCss(dark_tint);
  assert(dark_css.find("color: #f4f6fa !important") != std::string::npos);

  // Full feature combination: invert + contrast + font + size + case + zap + custom.
  BoostConfig full;
  full.host = "news.example.com";
  full.color_hex = "#3b82f6";
  full.color_contrast = 80;
  full.invert = true;
  full.font_family = "serif";
  full.font_size_pct = 115;
  full.text_case = "lowercase";
  full.zapped_selectors = {"aside.promo", "#cookie-banner"};
  full.custom_css = "article { max-width: 72ch; }";
  const std::string css = BuildBoostCss(full);
  assert(css.find("html { filter: invert(1) hue-rotate(180deg) contrast(") !=
         std::string::npos);
  assert(css.find("img, video, picture, canvas, svg image") !=
         std::string::npos);
  assert(css.find("Georgia") != std::string::npos);
  assert(css.find("code, pre, kbd, samp") != std::string::npos);
  assert(css.find("zoom: 115% !important") != std::string::npos);
  assert(css.find("text-transform: lowercase !important") != std::string::npos);
  assert(css.find("aside.promo { display: none !important; visibility: hidden "
                  "!important; }") != std::string::npos);
  assert(css.find("#cookie-banner { display: none !important; visibility: "
                  "hidden !important; }") != std::string::npos);
  assert(css.find("article { max-width: 72ch; }") != std::string::npos);
}

void TestBuildBoostInjectScriptAndEscaping() {
  const std::string hostile =
      "body { content: \"a\\b\"; }\n</script><script>alert(1)</script>\r\t"
      "\xE2\x80\xA8\xE2\x80\xA9";
  const std::string lit = EscapeJsStringLiteral(hostile);
  assert(lit.front() == '"' && lit.back() == '"');
  assert(lit.find("</script>") == std::string::npos);
  assert(lit.find('\n') == std::string::npos);
  assert(lit.find('\r') == std::string::npos);
  assert(lit.find("\\u003C/script\\u003E") != std::string::npos);
  assert(lit.find("\\u2028") != std::string::npos);
  assert(lit.find("\\u2029") != std::string::npos);

  const std::string script = BuildBoostInjectScript(hostile);
  assert(script.find("__zan_boost_style__") != std::string::npos);
  assert(script.find("__zan_zap_temp__") != std::string::npos);
  assert(script.find("if (!root) return false") != std::string::npos);
  assert(script.find("textContent") != std::string::npos);
  assert(script.find("innerHTML") == std::string::npos);
  assert(script.find("</script>") == std::string::npos);

  const std::string clear_script = BuildBoostInjectScript("");
  assert(clear_script.find("const css = \"\"") != std::string::npos);
  assert(clear_script.find("el.remove()") != std::string::npos);
}

void TestZapScripts() {
  const std::string start = BuildZapStartScript();
  assert(start.find("__zan_zap_box__") != std::string::npos);
  assert(start.find("__zan_zap_label__") != std::string::npos);
  assert(start.find("pointer-events:none") != std::string::npos);
  assert(start.find("z-index:2147483647") != std::string::npos);
  assert(start.find("data-testid") != std::string::npos);
  assert(start.find("nth-of-type") != std::string::npos);
  assert(start.find("preventDefault") != std::string::npos);
  assert(start.find("stopPropagation") != std::string::npos);
  assert(start.find("Escape") != std::string::npos);
  assert(start.find("contextmenu") != std::string::npos);
  assert(start.find("__zanZapQueue") != std::string::npos);
  assert(start.find("__zanZapCancelled") != std::string::npos);
  assert(start.find("__zanZapStop") != std::string::npos);
  assert(start.find("if (!root) return false") != std::string::npos);
  assert(start.find("endsWith") != std::string::npos);
  assert(start.find("innerHTML") == std::string::npos);

  const std::string drain = BuildZapDrainScript();
  assert(drain.find("__zanZapQueue") != std::string::npos);
  assert(drain.find("__zanZapCancelled") != std::string::npos);
  assert(drain.find("selectors") != std::string::npos);

  const std::string stop = BuildZapStopScript();
  assert(stop.find("__zanZapStop") != std::string::npos);
  assert(stop.find("__zanZapQueue") != std::string::npos);
}

}  // namespace

int main() {
  TestNormalizeBoostHost();
  TestSanitizeBoostAndDefaultEmpty();
  TestBoostCssSummaryAndOptionalUpdate();
  TestBuildBoostCss();
  TestBuildBoostInjectScriptAndEscaping();
  TestZapScripts();
  std::cout << "BOOST_POLICY_TEST_OK\n";
  return 0;
}
