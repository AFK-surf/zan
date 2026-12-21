#include <algorithm>
#include <cassert>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_boost_policy.h"

namespace {

using zan::ApplyZapOps;
using zan::BoostConfig;
using zan::BuildBoostCss;
using zan::BuildBoostInjectScript;
using zan::BuildZapDrainScript;
using zan::BuildZapStartScript;
using zan::BuildZapStopAndDrainScript;
using zan::BuildZapStopScript;
using zan::BuildZapSyncStateScript;
using zan::EscapeJsStringLiteral;
using zan::IsBoostDefaultEmpty;
using zan::kBoostColorSaturationDefault;
using zan::kMaxBoostCustomCssBytes;
using zan::kMaxBoostHostBytes;
using zan::kMaxBoostNameBytes;
using zan::kMaxBoostSelectorBytes;
using zan::kMaxBoostSelectors;
using zan::NormalizeBoostHost;
using zan::SanitizeBoost;
using zan::CanCommitZapEpoch;
using zan::InvalidateZapHostEpoch;
using zan::InvalidateZapProfileEpoch;
using zan::SanitizeBoostFontFamily;
using zan::SanitizeBoostName;
using zan::SnapshotZapEpoch;
using zan::ZapEpochMap;
using zan::ZapEpochToken;
using zan::ZapOp;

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
  assert(script.find("__zan_zap_temp__") == std::string::npos);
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
  assert(start.find("__zan_zap_root__") != std::string::npos);
  assert(start.find("attachShadow({ mode: \"closed\" })") != std::string::npos);
  assert(start.find("e.isTrusted") != std::string::npos);
  assert(start.find("new Map()") != std::string::npos);
  assert(start.find("#e5b832") != std::string::npos);
  assert(start.find("rgba(229,184,50,0.14)") != std::string::npos);
  assert(start.find("Zap this") != std::string::npos);
  assert(start.find("Zap all related elements") != std::string::npos);
  assert(start.find("Cancel") != std::string::npos);
  assert(start.find("Done") != std::string::npos);
  assert(start.find("Restore ") != std::string::npos);
  assert(start.find("Click to unzap") != std::string::npos);
  assert(start.find("pointer-events:none") != std::string::npos);
  assert(start.find("z-index:2147483647") != std::string::npos);
  assert(start.find("data-testid") != std::string::npos);
  assert(start.find("nth-of-type") != std::string::npos);
  assert(start.find("buildUniqueSelector") != std::string::npos);
  assert(start.find("mkRelatedSel") != std::string::npos);
  assert(start.find("preventDefault") != std::string::npos);
  assert(start.find("stopPropagation") != std::string::npos);
  assert(start.find("Escape") != std::string::npos);
  assert(start.find("contextmenu") != std::string::npos);
  assert(start.find("__zanZapOps") != std::string::npos);
  assert(start.find("__zanZapSync") != std::string::npos);
  assert(start.find("__zanZapCancelled") != std::string::npos);
  assert(start.find("__zanZapStop") != std::string::npos);
  assert(start.find("if (!root) return false") != std::string::npos);
  assert(start.find("endsWith") != std::string::npos);
  assert(start.find("innerHTML") == std::string::npos);
  assert(start.find("let zappedStack = [];") != std::string::npos);

  const std::string start_with_stack = BuildZapStartScript(
      {"  .ad-slot  ", "#promo", ".ad-slot", "bad { color: red }"});
  assert(start_with_stack.find("let zappedStack = [\".ad-slot\",\"#promo\"];") !=
         std::string::npos);
  assert(start_with_stack.find("bad { color: red }") == std::string::npos);

  const std::string sync_script = BuildZapSyncStateScript(
      {".hero", "div</style><script>x</script>", "#banner"});
  assert(sync_script.find("__zanZapSync") != std::string::npos);
  assert(sync_script.find("[\".hero\",\"#banner\"], false") !=
         std::string::npos);
  assert(sync_script.find("</style>") == std::string::npos);

  const std::string sync_clear_script =
      BuildZapSyncStateScript({}, /*clear_pending=*/true);
  assert(sync_clear_script.find("window.__zanZapSync([], true)") !=
         std::string::npos);

  const std::string drain = BuildZapDrainScript();
  assert(drain.find("__zanZapOps") != std::string::npos);
  assert(drain.find("__zanZapCancelled") != std::string::npos);
  assert(drain.find("{ ops, cancelled }") != std::string::npos);

  const std::string stop_drain = BuildZapStopAndDrainScript();
  assert(stop_drain.find("__zanZapOps") != std::string::npos);
  assert(stop_drain.find("__zanZapStop") != std::string::npos);
  assert(stop_drain.find("{ ops }") != std::string::npos);

  const std::string stop = BuildZapStopScript();
  assert(stop.find("__zanZapStop") != std::string::npos);
  assert(stop.find("__zanZapOps") != std::string::npos);
}

void TestApplyZapOps() {
  // Ordered batch: add -> undo exact selector -> add.
  {
    BoostConfig cfg;
    cfg.host = "example.com";
    cfg.enabled = false;
    cfg.zapped_selectors = {".keep-a", ".remove-me"};
    const bool changed = ApplyZapOps(
        cfg, {
                 {ZapOp::Kind::kAdd, ".temp-b"},
                 {ZapOp::Kind::kUndo, ".temp-b"},
                 {ZapOp::Kind::kUndo, ".remove-me"},
                 {ZapOp::Kind::kAdd, ".final-c"},
             });
    assert(changed);
    assert(cfg.enabled);
    assert(cfg.zapped_selectors.size() == 2);
    assert(cfg.zapped_selectors[0] == ".keep-a");
    assert(cfg.zapped_selectors[1] == ".final-c");
  }

  // Exact undo of non-existent selector does not pop tail.
  {
    BoostConfig cfg;
    cfg.host = "example.com";
    cfg.zapped_selectors = {".first", ".second"};
    const bool changed =
        ApplyZapOps(cfg, {{ZapOp::Kind::kUndo, ".missing-selector"}});
    assert(!changed);
    assert(cfg.zapped_selectors.size() == 2);
    assert(cfg.zapped_selectors[0] == ".first");
    assert(cfg.zapped_selectors[1] == ".second");
  }

  // 64-selector cap: adding #65 then undoing #65 must NOT delete #64.
  {
    BoostConfig cfg;
    cfg.host = "example.com";
    for (size_t i = 0; i < kMaxBoostSelectors; ++i) {
      cfg.zapped_selectors.push_back("#item-" + std::to_string(i));
    }
    const bool changed = ApplyZapOps(
        cfg, {
                 {ZapOp::Kind::kAdd, "#item-64"},
                 {ZapOp::Kind::kUndo, "#item-64"},
             });
    assert(!changed);
    assert(cfg.zapped_selectors.size() == kMaxBoostSelectors);
    assert(cfg.zapped_selectors.back() == "#item-63");
  }

  // Undo then add in same batch preserves chronological order.
  {
    BoostConfig cfg;
    cfg.host = "example.com";
    cfg.zapped_selectors = {".a"};
    const bool changed = ApplyZapOps(
        cfg, {
                 {ZapOp::Kind::kUndo, ".a"},
                 {ZapOp::Kind::kAdd, ".b"},
             });
    assert(changed);
    assert(cfg.zapped_selectors.size() == 1);
    assert(cfg.zapped_selectors[0] == ".b");
  }

  // Disabled boost with custom CSS receiving [add .x, undo .x] stays disabled.
  {
    BoostConfig cfg;
    cfg.host = "example.com";
    cfg.enabled = false;
    cfg.custom_css = "body { color: red; }";
    const bool changed = ApplyZapOps(
        cfg, {
                 {ZapOp::Kind::kAdd, ".transient"},
                 {ZapOp::Kind::kUndo, ".transient"},
             });
    assert(!changed);
    assert(!cfg.enabled);
    assert(cfg.zapped_selectors.empty());
  }

  // Cross-window shared ZapEpochMap + per-host local cancel isolation +
  // dual-window Reset/stale-read race + WeakPtr broadcast UAF safety:
  {
    ZapEpochMap shared;
    ZapEpochMap win1_local_hosts;
    ZapEpochMap win2_local_hosts;
    uint64_t win1_local_prof = 0;
    uint64_t win2_local_prof = 0;

    // 1) Window 1 exits B normally (B's stop-drain pending), then edits A;
    //    Window 2 deletes A -> Window 1 stops A without touching B's epoch.
    const ZapEpochToken win1_b_stop = SnapshotZapEpoch(
        shared, win1_local_hosts, win1_local_prof, "Default", "b.example");
    const ZapEpochToken win1_a_poll = SnapshotZapEpoch(
        shared, win1_local_hosts, win1_local_prof, "Default", "a.example");
    const ZapEpochToken win2_a_poll = SnapshotZapEpoch(
        shared, win2_local_hosts, win2_local_prof, "Default", "a.example");

    // Window 2 deletes A: bumps shared host epoch for A and stops Window 1's
    // active zap on A (which bumps only win1_local_hosts["a.example"]).
    zan::BumpProfileMutationSeq(shared, "Default");
    InvalidateZapHostEpoch(shared, "Default", "a.example");
    zan::InvalidateLocalZapHostEpoch(win1_local_hosts, "a.example");

    // B's delayed stop-drain callback still commits; A's callbacks are rejected.
    assert(CanCommitZapEpoch(shared, win1_local_hosts, win1_local_prof,
                             win1_b_stop, "Default", "Default", "b.example"));
    assert(!CanCommitZapEpoch(shared, win1_local_hosts, win1_local_prof,
                              win1_a_poll, "Default", "Default", "a.example"));
    assert(!CanCommitZapEpoch(shared, win2_local_hosts, win2_local_prof,
                              win2_a_poll, "Default", "Default", "a.example"));

    // Window 1 local cancel on a.example never affects Window 2's fresh zap on
    // a.example.
    const ZapEpochToken win2_a_fresh = SnapshotZapEpoch(
        shared, win2_local_hosts, win2_local_prof, "Default", "a.example");
    zan::InvalidateLocalZapHostEpoch(win1_local_hosts, "a.example");
    assert(CanCommitZapEpoch(shared, win2_local_hosts, win2_local_prof,
                             win2_a_fresh, "Default", "Default", "a.example"));

    // deleteProfile invalidates all hosts for "Default", leaving "Profile 2"
    // untouched.
    const ZapEpochToken prof2_a = SnapshotZapEpoch(
        shared, win2_local_hosts, win2_local_prof, "Profile 2", "a.example");
    InvalidateZapProfileEpoch(shared, "Default");
    assert(!CanCommitZapEpoch(shared, win1_local_hosts, win1_local_prof,
                              win1_b_stop, "Default", "Default", "b.example"));
    assert(CanCommitZapEpoch(shared, win2_local_hosts, win2_local_prof, prof2_a,
                             "Profile 2", "Profile 2", "a.example"));
  }

  // 2) Dual-window ResetZaps + stale async ReadState race:
  //    Both windows have a.example=[.old]. Win 1 starts async read (capturing
  //    [.old] & read_start_seq). Win 2 resets A -> bumps mutation_seq, clears
  //    Win 1's local cache & overlay. Win 1 adds .new before reload finishes;
  //    then the stale async read arrives and is discarded. Final = [.new].
  {
    ZapEpochMap shared;
    struct MockWindow {
      std::string profile_id = "Default";
      std::map<std::string, BoostConfig> boosts;
      ZapEpochMap local_hosts;
      uint64_t local_prof = 0;
      uint64_t store_read_seq = 0;
      bool zap_active = false;
      std::string zap_host;
      int overlay_clears = 0;
      int reload_retries = 0;
      std::function<void()> on_state_changed;
      std::vector<MockWindow*>* registry = nullptr;

      ~MockWindow() {
        if (registry) {
          registry->erase(
              std::remove(registry->begin(), registry->end(), this),
              registry->end());
        }
      }
    };

    std::vector<MockWindow*> registry;
    auto make_win = [&]() {
      auto w = std::make_shared<MockWindow>();
      w->registry = &registry;
      registry.push_back(w.get());
      BoostConfig a;
      a.host = "a.example";
      a.zapped_selectors = {".old"};
      w->boosts["a.example"] = a;
      return w;
    };

    auto w1 = make_win();
    auto w2 = make_win();
    w1->zap_active = true;
    w1->zap_host = "a.example";

    // Win 1 starts an async store read before Win 2 resets A.
    const uint64_t stale_read_seq = ++w1->store_read_seq;
    const uint64_t stale_mut_seq =
        zan::ReadProfileMutationSeq(shared, "Default");
    const std::vector<std::string> stale_snapshot = {".old"};

    // Win 2 ResetZaps("a.example"): bumps mutation_seq & shared host epoch,
    // synchronously clears peer Win 1's local cache and overlay.
    zan::BumpProfileMutationSeq(shared, "Default");
    InvalidateZapHostEpoch(shared, "Default", "a.example");
    w2->boosts["a.example"].zapped_selectors.clear();
    // Peer notification on Win 1:
    ++w1->store_read_seq;
    w1->boosts["a.example"].zapped_selectors.clear();
    if (w1->zap_active && w1->zap_host == "a.example") ++w1->overlay_clears;
    assert(w1->overlay_clears == 1);
    assert(w1->boosts["a.example"].zapped_selectors.empty());

    // Before reload returns, Win 1 adds ".new".
    assert(ApplyZapOps(w1->boosts["a.example"], {{ZapOp::Kind::kAdd, ".new"}}));
    zan::BumpProfileMutationSeq(shared, "Default");
    assert(w1->boosts["a.example"].zapped_selectors ==
           std::vector<std::string>({".new"}));

    // Stale async read from before Reset arrives at Win 1: must be discarded
    // both by store_read_seq and by ReadProfileMutationSeq != stale_mut_seq.
    auto deliver_store_read = [&](MockWindow& w, uint64_t seq, uint64_t mut_seq,
                                  const std::vector<std::string>& snap) {
      if (seq != w.store_read_seq) return;
      if (zan::ReadProfileMutationSeq(shared, w.profile_id) != mut_seq) {
        ++w.reload_retries;
        return;
      }
      w.boosts["a.example"].zapped_selectors = snap;
    };
    deliver_store_read(*w1, stale_read_seq, stale_mut_seq, stale_snapshot);
    assert(w1->boosts["a.example"].zapped_selectors ==
           std::vector<std::string>({".new"}));

    // Even if store_read_seq happened to match (e.g., read started before
    // another window's non-peer mutation), mutation_seq mismatch still rejects
    // the stale snapshot and schedules a fresh reload.
    deliver_store_read(*w1, w1->store_read_seq, stale_mut_seq, stale_snapshot);
    assert(w1->reload_retries == 1);
    assert(w1->boosts["a.example"].zapped_selectors ==
           std::vector<std::string>({".new"}));

    // 3) Broadcast WeakPtr snapshot safety under ASan/UBSan:
    //    During Win 1's broadcast, Win 2's synchronous callback destroys Win 3.
    std::vector<std::shared_ptr<MockWindow>> owned = {w1, w2, make_win()};
    std::vector<std::weak_ptr<MockWindow>> peer_snapshots;
    for (size_t i = 1; i < owned.size(); ++i) {
      peer_snapshots.push_back(owned[i]);
    }
    int w2_notified = 0;
    int w3_notified = 0;
    owned[1]->on_state_changed = [&]() {
      ++w2_notified;
      owned[2].reset();  // Synchronously destroy Win 3 during broadcast!
    };
    owned[2]->on_state_changed = [&]() { ++w3_notified; };

    for (const auto& weak_peer : peer_snapshots) {
      auto peer = weak_peer.lock();
      if (!peer) continue;
      peer->boosts.erase("a.example");
      if (peer->on_state_changed) peer->on_state_changed();
    }
    assert(w2_notified == 1);
    assert(w3_notified == 0);
    assert(registry.size() == 2);

    // 4) Failed ResetZaps / DeleteBoost write (ok=false) across all 4
    //    combinations: {Reset, Delete} x {reload-then-add, add-while-reloading}.
    //    All 4 must recover authoritative [".old"] and persist [".old", ".new"].
    for (bool is_delete : {false, true}) {
      for (bool add_before_reload_returns : {false, true}) {
        auto wa = make_win();
        auto wb = make_win();
        const std::vector<std::string> authoritative = {".old"};
        bool recovery_pending = false;
        struct PendingDeferredOp {
          std::string host;
          std::vector<ZapOp> ops;
          ZapEpochToken token;
          std::string pid;
        };
        std::vector<PendingDeferredOp> deferred;

        // wb optimistically mutates and broadcasts to peer wa.
        zan::BumpProfileMutationSeq(shared, "Default");
        InvalidateZapHostEpoch(shared, "Default", "a.example");
        if (is_delete) {
          wb->boosts.erase("a.example");
          wa->boosts.erase("a.example");
        } else {
          wb->boosts["a.example"].zapped_selectors.clear();
          wa->boosts["a.example"].zapped_selectors.clear();
        }
        ++wa->store_read_seq;

        // wb's OnWriteComplete receives ok=false -> schedules recovery reload
        // on peer wa (async read does NOT complete yet).
        recovery_pending = true;
        const uint64_t rseq = ++wa->store_read_seq;
        const uint64_t rmut = zan::ReadProfileMutationSeq(shared, "Default");

        auto apply_or_defer_add_new = [&]() {
          const ZapEpochToken tok = SnapshotZapEpoch(
              shared, wa->local_hosts, wa->local_prof, "Default", "a.example");
          if (recovery_pending) {
            deferred.push_back(
                {"a.example", {{ZapOp::Kind::kAdd, ".new"}}, tok, "Default"});
            return;
          }
          BoostConfig cfg = wa->boosts.count("a.example")
                                ? wa->boosts["a.example"]
                                : BoostConfig{};
          cfg.host = "a.example";
          assert(ApplyZapOps(cfg, {{ZapOp::Kind::kAdd, ".new"}}));
          wa->boosts["a.example"] = cfg;
        };

        if (add_before_reload_returns) {
          // Add ".new" while recovery reload is still in flight -> deferred!
          apply_or_defer_add_new();
          assert(deferred.size() == 1);
          // Authoritative read was NOT invalidated by premature write.
          assert(wa->store_read_seq == rseq);
        }

        // Now async recovery OnStoreRead returns with authoritative [".old"].
        deliver_store_read(*wa, rseq, rmut, authoritative);
        recovery_pending = false;
        auto to_replay = std::move(deferred);
        deferred.clear();
        for (const auto& item : to_replay) {
          if (!CanCommitZapEpoch(shared, wa->local_hosts, wa->local_prof,
                                 item.token, item.pid, wa->profile_id,
                                 item.host)) {
            continue;
          }
          BoostConfig cfg = wa->boosts.count(item.host) ? wa->boosts[item.host]
                                                        : BoostConfig{};
          cfg.host = item.host;
          assert(ApplyZapOps(cfg, item.ops));
          wa->boosts[item.host] = cfg;
        }

        if (!add_before_reload_returns) {
          assert(wa->boosts["a.example"].zapped_selectors ==
                 std::vector<std::string>({".old"}));
          apply_or_defer_add_new();
        }

        assert(wa->boosts["a.example"].zapped_selectors ==
               std::vector<std::string>({".old", ".new"}));
      }
    }

    // 5) Interleaved same-window Delete(B) while recovery_reload_pending_ is
    //    true for A: old read becomes stale, B's OnWriteComplete(ok) finishes
    //    recovery (or triggers a fresh reload), A persists [".old", ".new"],
    //    B stays deleted, and any pre-reset deferred op for a re-reset host is
    //    dropped by CanCommitZapEpoch.
    {
      auto wa = make_win();
      BoostConfig b;
      b.host = "b.example";
      b.zapped_selectors = {".b"};
      wa->boosts["b.example"] = b;

      bool recovery_pending = true;
      struct PendingDeferredOp {
        std::string host;
        std::vector<ZapOp> ops;
        ZapEpochToken token;
        std::string pid;
      };
      std::vector<PendingDeferredOp> deferred;

      // Optimistic reset cleared A, recovery read started at rseq1/rmut1.
      wa->boosts["a.example"].zapped_selectors.clear();
      const uint64_t rseq1 = ++wa->store_read_seq;
      const uint64_t rmut1 = zan::ReadProfileMutationSeq(shared, "Default");

      // A adds ".new" while recovery_pending is true -> queued.
      const ZapEpochToken tok_a = SnapshotZapEpoch(
          shared, wa->local_hosts, wa->local_prof, "Default", "a.example");
      deferred.push_back(
          {"a.example", {{ZapOp::Kind::kAdd, ".new"}}, tok_a, "Default"});

      // Also queue a stale op for c.example that will be invalidated by a
      // subsequent Reset(c.example) before recovery finishes.
      const ZapEpochToken tok_c = SnapshotZapEpoch(
          shared, wa->local_hosts, wa->local_prof, "Default", "c.example");
      deferred.push_back(
          {"c.example", {{ZapOp::Kind::kAdd, ".stale"}}, tok_c, "Default"});
      InvalidateZapHostEpoch(shared, "Default", "c.example");

      // Same window deletes B successfully -> bumps store_read_seq &
      // mutation_seq, superseding rseq1.
      wa->boosts.erase("b.example");
      const uint64_t wseq_b = ++wa->store_read_seq;
      zan::BumpProfileMutationSeq(shared, "Default");

      // Old recovery read rseq1 arrives and is ignored (superseded).
      deliver_store_read(*wa, rseq1, rmut1, {".old"});
      assert(recovery_pending);
      assert(deferred.size() == 2);

      // B's OnWriteComplete(ok=true) arrives with write_seq == store_read_seq_
      // and authoritative boosts list (A=[.old], B deleted) -> completes
      // recovery and flushes deferred ops!
      assert(wseq_b == wa->store_read_seq);
      wa->boosts.clear();
      BoostConfig auth_a;
      auth_a.host = "a.example";
      auth_a.zapped_selectors = {".old"};
      wa->boosts["a.example"] = auth_a;
      recovery_pending = false;
      auto replay = std::move(deferred);
      deferred.clear();
      for (const auto& item : replay) {
        if (!CanCommitZapEpoch(shared, wa->local_hosts, wa->local_prof,
                               item.token, item.pid, wa->profile_id,
                               item.host)) {
          continue;
        }
        BoostConfig cfg = wa->boosts.count(item.host) ? wa->boosts[item.host]
                                                      : BoostConfig{};
        cfg.host = item.host;
        assert(ApplyZapOps(cfg, item.ops));
        wa->boosts[item.host] = cfg;
      }

      assert(!recovery_pending);
      assert(deferred.empty());
      assert(wa->boosts["a.example"].zapped_selectors ==
             std::vector<std::string>({".old", ".new"}));
      assert(wa->boosts.find("b.example") == wa->boosts.end());
      assert(wa->boosts.find("c.example") == wa->boosts.end());
    }

    // 7. Full Reset invalidates in-flight OnZapStopDrainResult in both races:
    //    (a) Styled boost with 0 saved zaps: Done starts stop-drain, then full
    //        Reset emits resetBoostZaps before drain returns -> late ".pending"
    //        is rejected and zapped_selectors stays empty.
    //    (b) First Zap with NO saved boost record yet: ResetZaps bumps host
    //        epoch BEFORE boost_not_found early return, then SaveBoost creates
    //        blank record -> late ".pending" is rejected and list stays empty.
    {
      auto wa = make_win();

      // (a) Existing styled boost with empty zapped_selectors.
      BoostConfig styled;
      styled.host = "styled.example";
      styled.font_family = "serif";
      wa->boosts["styled.example"] = styled;
      const ZapEpochToken drain_tok_a = SnapshotZapEpoch(
          shared, wa->local_hosts, wa->local_prof, "Default", "styled.example");
      // Full Reset unconditionally calls ResetZaps -> bumps profile seq & host epoch.
      zan::BumpProfileMutationSeq(shared, "Default");
      InvalidateZapHostEpoch(shared, "Default", "styled.example");
      BoostConfig blank_a;
      blank_a.host = "styled.example";
      wa->boosts["styled.example"] = blank_a;
      assert(!CanCommitZapEpoch(shared, wa->local_hosts, wa->local_prof,
                                drain_tok_a, "Default", wa->profile_id,
                                "styled.example"));
      assert(wa->boosts["styled.example"].zapped_selectors.empty());

      // (b) First Zap on host with NO entry in boosts map yet.
      assert(wa->boosts.find("fresh.example") == wa->boosts.end());
      const ZapEpochToken drain_tok_b = SnapshotZapEpoch(
          shared, wa->local_hosts, wa->local_prof, "Default", "fresh.example");
      // ResetZaps invalidates host epoch BEFORE boost_not_found early return.
      zan::BumpProfileMutationSeq(shared, "Default");
      InvalidateZapHostEpoch(shared, "Default", "fresh.example");
      const bool found_before_save =
          wa->boosts.find("fresh.example") != wa->boosts.end();
      assert(!found_before_save);
      // Subsequent SaveBoost creates blank record for fresh.example.
      BoostConfig blank_b;
      blank_b.host = "fresh.example";
      wa->boosts["fresh.example"] = blank_b;
      // Late OnZapStopDrainResult carrying ".pending" must be rejected.
      assert(!CanCommitZapEpoch(shared, wa->local_hosts, wa->local_prof,
                                drain_tok_b, "Default", wa->profile_id,
                                "fresh.example"));
      assert(wa->boosts["fresh.example"].zapped_selectors.empty());
    }
  }
}

void TestBoostNameSaturationAndTwentyFonts() {
  // Name sanitization: trim, control-char rejection, UTF-8 safe truncation.
  assert(SanitizeBoostName("  My Reading Mode \t\n") == "My Reading Mode");
  assert(SanitizeBoostName("   ").empty());
  assert(SanitizeBoostName("Line1\nLine2").empty());
  assert(SanitizeBoostName("Tab\tInside").empty());
  assert(SanitizeBoostName(std::string("Null\0Byte", 9)).empty());
  assert(SanitizeBoostName("Ctrl\x01" "Char").empty());
  assert(SanitizeBoostName("Del\x7F" "Char").empty());
  {
    const std::string exact64(kMaxBoostNameBytes, 'x');
    assert(SanitizeBoostName(exact64) == exact64);
    assert(SanitizeBoostName(exact64 + "yyyy") == exact64);
    std::string utf8_cross(kMaxBoostNameBytes - 2, 'a');
    utf8_cross += "\xE4\xB8\xAD";  // 3-byte UTF-8 crossing 64 bytes
    const std::string cut = SanitizeBoostName(utf8_cross);
    assert(cut.size() == kMaxBoostNameBytes - 2);
    std::string utf8_exact(kMaxBoostNameBytes - 4, 'a');
    utf8_exact += "\xF0\x9F\x98\x80";  // 4-byte UTF-8 ending exactly at 64
    assert(SanitizeBoostName(utf8_exact).size() == kMaxBoostNameBytes);
  }

  // Name alone still counts as visually empty (no empty <style> injected).
  {
    BoostConfig named_only;
    named_only.host = "example.com";
    named_only.name = "Clean Reader";
    const BoostConfig s = SanitizeBoost(named_only);
    assert(s.name == "Clean Reader");
    assert(s.color_saturation == kBoostColorSaturationDefault);
    assert(IsBoostDefaultEmpty(s));
    assert(BuildBoostCss(s).empty());
  }

  // Saturation: clamp [0, 100], standalone CSS without color_hex, combined filter.
  {
    BoostConfig sat_only;
    sat_only.host = "example.com";
    sat_only.color_saturation = 40;
    const BoostConfig s = SanitizeBoost(sat_only);
    assert(!IsBoostDefaultEmpty(s));
    const std::string css = BuildBoostCss(s);
    assert(css.find("html { filter: saturate(40%) !important; }") !=
           std::string::npos);

    BoostConfig sat_clamp_lo;
    sat_clamp_lo.host = "example.com";
    sat_clamp_lo.color_saturation = -25;
    assert(SanitizeBoost(sat_clamp_lo).color_saturation == 0);
    assert(BuildBoostCss(sat_clamp_lo).find("saturate(0%)") != std::string::npos);

    BoostConfig sat_clamp_hi;
    sat_clamp_hi.host = "example.com";
    sat_clamp_hi.color_saturation = 180;
    assert(SanitizeBoost(sat_clamp_hi).color_saturation == 100);
    assert(IsBoostDefaultEmpty(SanitizeBoost(sat_clamp_hi)));

    BoostConfig combined;
    combined.host = "example.com";
    combined.invert = true;
    combined.color_hex = "#3b82f6";
    combined.color_contrast = 75;
    combined.color_saturation = 65;
    const std::string ccss = BuildBoostCss(combined);
    assert(ccss.find("html { filter: invert(1) hue-rotate(180deg) contrast(120%) saturate(65%) !important; }") !=
           std::string::npos);
  }

  // All 20 (5x4) font keys: "" plus 19 font stacks.
  assert(SanitizeBoostFontFamily("").empty());
  assert(SanitizeBoostFontFamily("unknown-font").empty());
  const std::vector<std::string> font_keys = {
      "sans",       "serif",     "mono",      "rounded",  "sans-bold",
      "sans-light", "serif-bold","mono-bold", "grotesk",  "editorial",
      "classic",    "typewriter","humanist",  "compact",  "display",
      "book",       "code",      "heavy",     "subtle",
  };
  assert(font_keys.size() == 19);
  for (const std::string& key : font_keys) {
    assert(SanitizeBoostFontFamily("  " + key + " ") == key);
    BoostConfig fc;
    fc.host = "example.com";
    fc.font_family = key;
    const std::string fcss = BuildBoostCss(fc);
    assert(!fcss.empty());
    assert(fcss.find("font-family:") != std::string::npos);
    assert(fcss.find("code, pre, kbd, samp, code *, pre * { font-family:") !=
           std::string::npos);
  }
}

}  // namespace

int main() {
  TestNormalizeBoostHost();
  TestSanitizeBoostAndDefaultEmpty();
  TestBoostCssSummaryAndOptionalUpdate();
  TestBuildBoostCss();
  TestBuildBoostInjectScriptAndEscaping();
  TestZapScripts();
  TestApplyZapOps();
  TestBoostNameSaturationAndTwentyFonts();
  std::cout << "BOOST_POLICY_TEST_OK\n";
  return 0;
}
