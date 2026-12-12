// Offline C++20 unit test for the Peek entry-point policy
// (`zan_peek_policy.h`): which trusted input arms Alt/Option+click, how long an
// arm lasts, which renderer-initiated downloads are Alt+clicked links, and
// when an Alt+click intent turns stale (tab switch, navigation, close).
// Evidence tier: Mock host (event/request shapes mirror Real Chromium 160
// navigation_policy.cc, render_frame_impl.cc, anchor_element_utils.cc,
// frame_loader.cc request contexts and html_anchor_element.cc's delayed
// Alt+click navigation).

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_peek_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "PEEK_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

zan::PeekInputEvent Click(zan::PeekMouseButton button, int click_count) {
  zan::PeekInputEvent e;
  e.kind = zan::PeekInputKind::kMouseDown;
  e.button = button;
  e.click_count = click_count;
  e.alt = true;
  return e;
}

zan::PeekDownloadRequest AltClickRequest() {
  zan::PeekDownloadRequest r;
  r.scheme = "https";
  r.method = "GET";
  r.content_initiated = true;
  r.from_renderer = true;
  r.follows_cross_origin_redirects = true;
  r.has_suggested_name = false;
  r.is_hyperlink_navigation = true;
  return r;
}

void TestSchemes() {
  Check(zan::IsPeekEligibleScheme("http"), "http eligible");
  Check(zan::IsPeekEligibleScheme("https"), "https eligible");
  Check(!zan::IsPeekEligibleScheme("file"), "file rejected");
  Check(!zan::IsPeekEligibleScheme("chrome"), "chrome rejected");
  Check(!zan::IsPeekEligibleScheme("javascript"), "javascript rejected");
  Check(!zan::IsPeekEligibleScheme("blob"), "blob rejected");
  Check(!zan::IsPeekEligibleScheme("data"), "data rejected");
  Check(!zan::IsPeekEligibleScheme("HTTPS"), "GURL schemes are canonical lower case");
  Check(!zan::IsPeekEligibleScheme(""), "empty rejected");
}

void TestArmingInput() {
  using zan::PeekMouseButton;
  Check(zan::IsPeekArmingInput(Click(PeekMouseButton::kLeft, 1)),
        "Alt + primary click arms");
  Check(zan::IsPeekArmingInput(Click(PeekMouseButton::kLeft, 0)),
        "Alt + primary press without click count arms");
  Check(!zan::IsPeekArmingInput(Click(PeekMouseButton::kLeft, 2)),
        "double click (Blink cancels the delayed download) does not arm");
  Check(!zan::IsPeekArmingInput(Click(PeekMouseButton::kMiddle, 1)),
        "Alt + middle click (split view) does not arm");
  Check(!zan::IsPeekArmingInput(Click(PeekMouseButton::kRight, 1)),
        "Alt + right click does not arm");

  zan::PeekInputEvent e = Click(PeekMouseButton::kLeft, 1);
  e.shift = true;
  Check(!zan::IsPeekArmingInput(e), "Alt+Shift click (new window) does not arm");
  e = Click(PeekMouseButton::kLeft, 1);
  e.ctrl = true;
  Check(!zan::IsPeekArmingInput(e), "Ctrl+Alt / AltGr click does not arm");
  e = Click(PeekMouseButton::kLeft, 1);
  e.meta = true;
  Check(!zan::IsPeekArmingInput(e), "Cmd+Option click (mac split view) does not arm");
  e = Click(PeekMouseButton::kLeft, 1);
  e.alt = false;
  Check(!zan::IsPeekArmingInput(e), "plain click does not arm");

  zan::PeekInputEvent key;
  key.kind = zan::PeekInputKind::kRawKeyDown;
  key.is_return_key = true;
  key.alt = true;
  Check(zan::IsPeekArmingInput(key), "Alt+Return on a focused link arms");
  key.is_return_key = false;
  Check(!zan::IsPeekArmingInput(key), "Alt key alone does not arm");
  key.is_return_key = true;
  key.shift = true;
  Check(!zan::IsPeekArmingInput(key), "Alt+Shift+Return does not arm");

  zan::PeekInputEvent other;
  other.alt = true;
  Check(!zan::IsPeekArmingInput(other), "other event kinds never arm");
}

void TestArmFreshness() {
  Check(zan::IsPeekArmFresh(0), "arm is fresh immediately");
  Check(zan::IsPeekArmFresh(500), "arm covers Blink's 500 ms delay");
  Check(zan::IsPeekArmFresh(zan::kZanPeekArmWindowMs), "window is inclusive");
  Check(!zan::IsPeekArmFresh(zan::kZanPeekArmWindowMs + 1), "arm expires");
  Check(!zan::IsPeekArmFresh(-1), "clock going backwards never matches");
  Check(zan::kZanPeekArmWindowMs > 500 && zan::kZanPeekArmWindowMs <= 2000,
        "window covers the double-click delay but stays short");
}

void TestCandidateDownload() {
  Check(zan::IsPeekCandidateDownload(AltClickRequest()), "Alt+click https link");
  zan::PeekDownloadRequest r = AltClickRequest();
  r.scheme = "http";
  Check(zan::IsPeekCandidateDownload(r), "Alt+click http link");

  r = AltClickRequest();
  r.follows_cross_origin_redirects = false;
  Check(!zan::IsPeekCandidateDownload(r), "<a download> (kManual redirects)");
  r = AltClickRequest();
  r.has_suggested_name = true;
  Check(!zan::IsPeekCandidateDownload(r), "<a download=name>");
  r = AltClickRequest();
  r.method = "POST";
  Check(!zan::IsPeekCandidateDownload(r), "Alt+submitted POST form");
  r = AltClickRequest();
  r.scheme = "blob";
  Check(!zan::IsPeekCandidateDownload(r), "blob URL");
  r = AltClickRequest();
  r.scheme = "data";
  Check(!zan::IsPeekCandidateDownload(r), "data URL");
  r = AltClickRequest();
  r.content_initiated = false;
  Check(!zan::IsPeekCandidateDownload(r), "browser-initiated (Save link as...)");
  r = AltClickRequest();
  r.from_renderer = false;
  Check(!zan::IsPeekCandidateDownload(r), "extension / other download source");
}

// How each click reaches DownloadUrlParameters in M160 (+ the Zan
// is_hyperlink_navigation bit set from the request context in
// LocalFrame::DownloadURL).
void TestClickMatrix() {
  // Alt+click <a href>: NavigateToHyperlink -> RenderFrameImpl DOWNLOAD policy
  // -> DownloadURL(kFollow), request context HYPERLINK.
  zan::PeekDownloadRequest alt_link = AltClickRequest();
  Check(zan::IsPeekCandidateDownload(alt_link), "Alt+click link -> Peek");

  // Alt+click <a download>: Blink ignores the attribute for an Alt-click and
  // takes the same hyperlink path (owner-approved Peek).
  zan::PeekDownloadRequest alt_download_attr = AltClickRequest();
  Check(zan::IsPeekCandidateDownload(alt_download_attr),
        "Alt+click <a download> -> Peek");

  // Plain click <a download="x">: HandleDownloadAttribute, request context
  // DOWNLOAD, kManual redirects, suggested name.
  zan::PeekDownloadRequest plain_download_attr = AltClickRequest();
  plain_download_attr.is_hyperlink_navigation = false;
  plain_download_attr.follows_cross_origin_redirects = false;
  plain_download_attr.has_suggested_name = true;
  Check(!zan::IsPeekCandidateDownload(plain_download_attr),
        "plain click <a download> -> download");
  // Even with an empty download attribute (no suggested name).
  plain_download_attr.has_suggested_name = false;
  Check(!zan::IsPeekCandidateDownload(plain_download_attr),
        "plain click <a download=\"\"> -> download");

  // Alt+submitted GET form: same DownloadURL(kFollow) shape as a link; only
  // the request context (FORM) differs.
  zan::PeekDownloadRequest alt_get_form = AltClickRequest();
  alt_get_form.is_hyperlink_navigation = false;
  Check(!zan::IsPeekCandidateDownload(alt_get_form),
        "Alt+submitted GET form -> download");

  // Alt+submitted POST form: method and body are dropped by
  // LocalFrame::DownloadURL, so it arrives as GET (download_url_parameters.cc
  // default); the FORM context is the only tell.
  zan::PeekDownloadRequest alt_post_form = AltClickRequest();
  alt_post_form.is_hyperlink_navigation = false;
  alt_post_form.method = "GET";
  Check(!zan::IsPeekCandidateDownload(alt_post_form),
        "Alt+submitted POST form (GET after IPC) -> download");
}

bool IsPeek(const zan::PeekClaim& c) {
  return c.kind == zan::PeekClaimKind::kPeek;
}
bool IsSwallow(const zan::PeekClaim& c) {
  return c.kind == zan::PeekClaimKind::kSwallow;
}
bool IsNone(const zan::PeekClaim& c) {
  return c.kind == zan::PeekClaimKind::kNone;
}

constexpr int64_t Us(int64_t ms) {
  return ms * 1000;
}

void TestIntentTracker() {
  // Live: Alt press at 0, its click (input start) at 30, download at 530.
  zan::PeekIntentTracker t;
  t.OnInput(Us(0), /*alt_arming=*/true);
  zan::PeekClaim claim = t.Claim(Us(30), Us(530), /*source_active=*/true);
  Check(IsPeek(claim), "own live Alt press opens Peek");
  Check(t.IsCurrent(claim.token, true), "posted open still current");
  Check(IsNone(t.Claim(Us(30), Us(531), true)), "one press, one download");

  // No press / plain press / expired / no input start -> default download.
  zan::PeekIntentTracker none;
  Check(IsNone(none.Claim(Us(30), Us(500), true)), "no press");
  zan::PeekIntentTracker plain;
  plain.OnInput(Us(0), false);
  Check(IsNone(plain.Claim(Us(30), Us(500), true)), "plain press");
  zan::PeekIntentTracker expired;
  expired.OnInput(Us(0), true);
  Check(IsNone(expired.Claim(Us(30), Us(30 + zan::kZanPeekArmWindowMs + 1),
                             true)),
        "expired press");
  zan::PeekIntentTracker no_start;
  no_start.OnInput(Us(0), true);
  Check(IsNone(no_start.Claim(0, Us(500), true)), "no input start");
  zan::PeekIntentTracker before;
  before.OnInput(Us(100), true);
  Check(IsNone(before.Claim(Us(30), Us(500), true)),
        "a press after the input start is not its own");

  // A plain click after the Alt press: the old request is denied, no Peek.
  zan::PeekIntentTracker superseded;
  superseded.OnInput(Us(0), true);
  superseded.OnInput(Us(100), false);
  Check(IsSwallow(superseded.Claim(Us(30), Us(530), true)),
        "plain click after Alt press: deny only");

  // Source inactive at claim time: deny only.
  zan::PeekIntentTracker inactive;
  inactive.OnInput(Us(0), true);
  Check(IsSwallow(inactive.Claim(Us(30), Us(530), false)), "inactive source");

  // A->B->A, then an Alt press on empty space: the old request is denied and
  // the new press stays live for its own click.
  zan::PeekIntentTracker aba;
  aba.OnInput(Us(0), true);
  aba.Invalidate();
  aba.OnInput(Us(300), true);
  Check(IsSwallow(aba.Claim(Us(30), Us(530), true)), "A->B->A old request");
  Check(IsPeek(aba.Claim(Us(330), Us(830), true)), "new press unaffected");

  // preventDefault'ed Alt press sends nothing; the next real Alt link works.
  zan::PeekIntentTracker prevented;
  prevented.OnInput(Us(0), true);
  prevented.OnInput(Us(400), true);
  Check(IsPeek(prevented.Claim(Us(430), Us(930), true)),
        "after a prevented Alt click the next Alt link opens Peek");

  // Invalidated and expired: default download.
  zan::PeekIntentTracker stale;
  stale.OnInput(Us(0), true);
  stale.Invalidate();
  Check(IsNone(stale.Claim(Us(30), Us(30 + zan::kZanPeekArmWindowMs + 1),
                           true)),
        "expired invalidated press");

  // Slow Alt+left-click: holding the mouse button >1 s before release +
  // Blink's 500 ms delay still opens Peek instead of falling back to download.
  zan::PeekIntentTracker slow_hold;
  slow_hold.OnInput(Us(3000), true);
  Check(IsPeek(slow_hold.Claim(Us(4100), Us(4600), true)),
        "hold 1.1s + 500ms Blink delay opens Peek");

  // Holding up to kZanPeekMaxHoldMs still opens Peek; holding past it expires.
  zan::PeekIntentTracker max_hold;
  max_hold.OnInput(Us(1000), true);
  Check(IsPeek(max_hold.Claim(Us(1000 + zan::kZanPeekMaxHoldMs),
                              Us(1000 + zan::kZanPeekMaxHoldMs + 500), true)),
        "hold at max boundary + 500ms delay opens Peek");
  zan::PeekIntentTracker over_hold;
  over_hold.OnInput(Us(1000), true);
  Check(IsNone(over_hold.Claim(Us(1000 + zan::kZanPeekMaxHoldMs + 1),
                               Us(1000 + zan::kZanPeekMaxHoldMs + 501), true)),
        "hold past max boundary expires");

  // Slow Alt+click invalidated during Blink's 500 ms delay is swallowed.
  zan::PeekIntentTracker slow_invalidated;
  slow_invalidated.OnInput(Us(3000), true);
  slow_invalidated.Invalidate();
  Check(IsSwallow(slow_invalidated.Claim(Us(4100), Us(4600), true)),
        "slow Alt+click invalidated before download is swallowed");

  // Slow Alt+click whose post-click delay exceeds kZanPeekArmWindowMs expires.
  zan::PeekIntentTracker slow_expired;
  slow_expired.OnInput(Us(3000), true);
  Check(IsNone(slow_expired.Claim(Us(4100),
                                  Us(4100 + zan::kZanPeekArmWindowMs + 1),
                                  true)),
        "slow Alt+click expired post-click");

  // Clock backwards relative to input_start is rejected.
  zan::PeekIntentTracker backwards;
  backwards.OnInput(Us(1000), true);
  Check(IsNone(backwards.Claim(Us(1100), Us(1099), true)),
        "now before input_start rejected");

  // Rounding tolerance: press timestamp up to kZanPeekInputMatchToleranceUs
  // after input_start still matches.
  zan::PeekIntentTracker rounded;
  rounded.OnInput(Us(1000) + zan::kZanPeekInputMatchToleranceUs, true);
  Check(IsPeek(rounded.Claim(Us(1000), Us(1500), true)),
        "press within rounding tolerance after input_start opens Peek");

  // Non-arming press boundary: an earlier Alt press on blank space at 1s
  // followed by a plain press at 4s (then Alt held before release at 4.1s)
  // must NOT swallow the new 4.1s request; conversely, an old Alt click
  // released at 3.9s before the 4s plain press and arriving at 4.6s is still
  // swallowed.
  zan::PeekIntentTracker after_plain;
  after_plain.OnInput(Us(1000), true);
  after_plain.OnInput(Us(4000), false);
  Check(IsNone(after_plain.Claim(Us(4100), Us(4600), true)),
        "click after plain press is not swallowed by earlier Alt press");

  zan::PeekIntentTracker before_plain;
  before_plain.OnInput(Us(1000), true);
  before_plain.OnInput(Us(4000), false);
  Check(IsSwallow(before_plain.Claim(Us(3900), Us(4600), true)),
        "old Alt click released before plain press is still swallowed");

  // Claimed for Peek, then invalidated before the posted open runs.
  zan::PeekIntentTracker posted;
  posted.OnInput(Us(0), true);
  zan::PeekClaim posted_claim = posted.Claim(Us(30), Us(530), true);
  Check(!posted.IsCurrent(posted_claim.token, false), "inactive at open time");
  posted.Invalidate();
  Check(!posted.IsCurrent(posted_claim.token, true), "invalidated at open time");
}

// Mock host: two tabs of one window, Blink's delayed Alt+click download
// carrying its click time, the download manager's synchronous claim+deny and
// a posted Peek open. Mirrors zan_peek_entry_points.cc: ZanPeekTabArming
// invalidates the tab switched away from, PrimaryPageChanged invalidates, a
// destroyed tab drops its arm, and only Alt+click hyperlink downloads
// (IsPeekCandidateDownload) are offered to the tracker.
struct MockTab {
  std::string name;
  zan::PeekIntentTracker tracker;
  bool alive = true;
};

enum class Request { kAltLink, kPlainDownloadAttr, kAltGetForm, kAltPostForm };

zan::PeekDownloadRequest RequestFor(Request kind) {
  zan::PeekDownloadRequest r = AltClickRequest();
  switch (kind) {
    case Request::kAltLink:
      break;
    case Request::kPlainDownloadAttr:
      r.is_hyperlink_navigation = false;
      r.follows_cross_origin_redirects = false;
      r.has_suggested_name = true;
      break;
    case Request::kAltGetForm:
    case Request::kAltPostForm:  // GET after IPC.
      r.is_hyperlink_navigation = false;
      break;
  }
  return r;
}

struct MockWindow {
  std::vector<MockTab> tabs;
  size_t active = 0;
  std::vector<std::string> opened;     // Peek opens, by source tab.
  std::vector<std::string> downloads;  // Downloads let through.
  std::vector<std::function<void()>> posted;
  int64_t now = 0;  // ms

  void Activate(size_t index) {
    if (index != active) {
      tabs[active].tracker.Invalidate();
      active = index;
    }
  }
  void AltPress(size_t index) { tabs[index].tracker.OnInput(Us(now), true); }
  void PlainPress(size_t index) {
    tabs[index].tracker.OnInput(Us(now), false);
  }
  void Navigate(size_t index) { tabs[index].tracker.Invalidate(); }
  void Destroy(size_t index) { tabs[index].alive = false; }
  bool IsActive(size_t index) const {
    return tabs[index].alive && index == active;
  }

  // SanitizeDownloadParameters + CheckDownloadAllowed in one call stack, for
  // a request whose click happened at `input_start` ms.
  void DownloadArrives(size_t index,
                       int64_t input_start,
                       Request kind = Request::kAltLink) {
    MockTab& tab = tabs[index];
    if (!zan::IsPeekCandidateDownload(RequestFor(kind))) {
      downloads.push_back(tab.name);
      return;
    }
    const zan::PeekClaim claim =
        tab.tracker.Claim(Us(input_start), Us(now), IsActive(index));
    if (IsNone(claim)) {
      downloads.push_back(tab.name);
      return;
    }
    // Claimed (Peek or swallow): denied from here on.
    if (IsPeek(claim) && tab.tracker.IsCurrent(claim.token, IsActive(index))) {
      posted.push_back([this, index, token = claim.token] {
        if (!tabs[index].alive ||
            !tabs[index].tracker.IsCurrent(token, IsActive(index))) {
          return;
        }
        opened.push_back(tabs[index].name);
      });
    }
  }
  void RunPosted() {
    std::vector<std::function<void()>> tasks;
    tasks.swap(posted);
    for (auto& task : tasks) {
      task();
    }
  }
  bool Nothing() const { return opened.empty() && downloads.empty(); }
};

MockWindow TwoTabs() {
  MockWindow w;
  w.tabs.push_back({.name = "A", .tracker = {}});
  w.tabs.push_back({.name = "B", .tracker = {}});
  return w;
}

// Each scenario: Alt press on a link at 0, its click at 30, Blink's delayed
// download at 530, with something in between.
void TestMockHostStaleIntents() {
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.opened == std::vector<std::string>{"A"} && w.downloads.empty(),
          "mock: control Alt+click opens Peek");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 100;
    w.PlainPress(0);  // empty page space
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: plain click after Alt link denies, no Peek");
    w.now = 600;
    w.PlainPress(0);  // a plain <a download> click
    w.DownloadArrives(0, 630, Request::kPlainDownloadAttr);
    Check(w.opened.empty() && w.downloads == std::vector<std::string>{"A"},
          "mock: a following plain <a download> downloads normally");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 100;
    w.Activate(1);
    w.now = 200;
    w.Activate(0);
    w.now = 300;
    w.AltPress(0);  // empty space: sends nothing
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: A->B->A + Alt empty space: old denied, no Peek");
    w.now = 700;
    w.DownloadArrives(0, 330);
    w.RunPosted();
    Check(w.opened == std::vector<std::string>{"A"},
          "mock: the new Alt press keeps its own request");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);  // preventDefault'ed: no request
    w.now = 400;
    w.AltPress(0);  // real Alt link
    w.now = 930;
    w.DownloadArrives(0, 430);
    w.RunPosted();
    Check(w.opened == std::vector<std::string>{"A"} && w.downloads.empty(),
          "mock: prevented Alt click does not swallow the next Alt link");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 200;
    w.Activate(1);
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: A->B neither opens Peek nor downloads");
  }
  for (int variant = 0; variant < 3; ++variant) {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 530;
    w.DownloadArrives(0, 30);
    if (variant == 0) {
      w.Activate(1);
    } else if (variant == 1) {
      w.Destroy(0);
    } else {
      w.Navigate(0);
    }
    w.RunPosted();
    Check(w.Nothing(), "mock: posted-then-switched/closed/navigated is denied");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 200;
    w.Activate(1);
    w.now = 30 + zan::kZanPeekArmWindowMs + 1;
    w.DownloadArrives(0, 30);
    Check(w.opened.empty() && w.downloads == std::vector<std::string>{"A"},
          "mock: expired invalidated press downloads as usual");
  }
  {
    MockWindow w = TwoTabs();
    w.now = 3000;
    w.AltPress(0);
    w.now = 4600;
    w.DownloadArrives(0, 4100);
    w.RunPosted();
    Check(w.opened == std::vector<std::string>{"A"} && w.downloads.empty(),
          "mock: slow Alt+click (1.1s hold + 500ms delay) opens Peek");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 100;
    w.DownloadArrives(0, 30, Request::kAltGetForm);
    w.DownloadArrives(0, 30, Request::kAltPostForm);
    w.Activate(1);
    w.DownloadArrives(0, 30, Request::kPlainDownloadAttr);
    Check(w.opened.empty() && w.downloads.size() == 3,
          "mock: forms and <a download> always download");
  }
  // Plain presses take no Alt slot: however many follow, the old Alt request
  // is still denied while fresh.
  for (int plain : {7, 8}) {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    for (int j = 0; j < plain; ++j) {
      w.now = 60 + j * 60;
      w.PlainPress(0);
    }
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: many plain presses keep the deny");
  }
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    for (int j = 0; j < 8; ++j) {
      w.now = 80 + j * 120;
      w.PlainPress(0);
    }
    w.now = 1100;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: deny holds across plain presses for the window");
  }
  // A plain press 1 ms after the click is not the click's own press.
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 31;
    w.PlainPress(0);
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.RunPosted();
    Check(w.Nothing(), "mock: a later plain press does not take the request");
  }
  // A plain press after the claim cancels the posted open.
  {
    MockWindow w = TwoTabs();
    w.AltPress(0);
    w.now = 530;
    w.DownloadArrives(0, 30);
    w.now = 531;
    w.PlainPress(0);
    w.RunPosted();
    Check(w.Nothing(), "mock: plain press after the claim cancels the open");
  }
}

void TestCommandId() {
  // chrome_command_ids.h (M160): OPENLINKBOOKMARKAPP 50109, OPENLINKSPLITVIEW
  // 50111; 50110 is the unused slot between them.
  Check(zan::kZanOpenLinkInPeekCommandId == 50110, "Peek command id");
}

// Mirrors ZanPeekWidget::RequestClose() beforeunload promotion: closing the
// promoted WebContents by WeakPtr + GetIndexOfWebContents + CloseWebContentsAt
// never touches another active or multi-selected tab, and becomes a no-op if
// the promoted tab was already closed or moved to another window.
void TestRequestCloseTargetIsolation() {
  constexpr int kNoTab = -1;
  struct MockContents {
    int id = 0;
    bool alive = true;
  };
  struct MockTabStrip {
    std::vector<MockContents*> tabs;
    int active = -1;
    std::vector<int> selected;
    std::vector<int> closed_ids;

    int GetIndexOfWebContents(const MockContents* wc) const {
      for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i] == wc) {
          return static_cast<int>(i);
        }
      }
      return -1;
    }
    void CloseWebContentsAt(int index) {
      closed_ids.push_back(tabs[static_cast<size_t>(index)]->id);
      tabs.erase(tabs.begin() + index);
    }
  };

  auto run_posted_close = [](MockTabStrip& model, MockContents* promoted) {
    if (!promoted || !promoted->alive) {
      return;
    }
    const int index = model.GetIndexOfWebContents(promoted);
    if (index == kNoTab) {
      return;
    }
    model.CloseWebContentsAt(index);
  };

  // 1. User switches active tab from promoted B to A before posted task runs.
  {
    MockContents a{.id = 10}, b{.id = 20};
    MockTabStrip model;
    model.tabs = {&a, &b};
    model.active = 0;
    model.selected = {0};
    run_posted_close(model, &b);
    Check(model.closed_ids == std::vector<int>{20} &&
              model.tabs == std::vector<MockContents*>{&a},
          "RequestClose: switch to A closes only promoted B");
  }
  // 2. User multi-selects A + C before posted task runs.
  {
    MockContents a{.id = 10}, c{.id = 30}, b{.id = 20};
    MockTabStrip model;
    model.tabs = {&a, &c, &b};
    model.active = 0;
    model.selected = {0, 1};
    run_posted_close(model, &b);
    Check(model.closed_ids == std::vector<int>{20} &&
              model.tabs == std::vector<MockContents*>{&a, &c},
          "RequestClose: multi-select A+C closes only promoted B");
  }
  // 3. Promoted B already closed before posted task runs.
  {
    MockContents a{.id = 10}, b{.id = 20};
    MockTabStrip model;
    model.tabs = {&a};
    model.active = 0;
    b.alive = false;
    run_posted_close(model, &b);
    Check(model.closed_ids.empty() &&
              model.tabs == std::vector<MockContents*>{&a},
          "RequestClose: B already closed closes nothing");
  }
  // 4. Promoted B moved to another window before posted task runs.
  {
    MockContents a{.id = 10}, b{.id = 20};
    MockTabStrip model;
    model.tabs = {&a};
    model.active = 0;
    run_posted_close(model, &b);
    Check(model.closed_ids.empty() &&
              model.tabs == std::vector<MockContents*>{&a},
          "RequestClose: B moved to another window closes nothing");
  }
}

}  // namespace

int main() {
  TestSchemes();
  TestArmingInput();
  TestArmFreshness();
  TestCandidateDownload();
  TestClickMatrix();
  TestIntentTracker();
  TestMockHostStaleIntents();
  TestCommandId();
  TestRequestCloseTargetIsolation();
  std::printf("peek_policy_test: PASS (%d checks)\n", g_checks);
  return 0;
}
