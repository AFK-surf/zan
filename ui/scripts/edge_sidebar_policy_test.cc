#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_edge_sidebar_policy.h"

namespace {

using zan::AddEdgeSidebarApp;
using zan::ClampEdgeSidebarPanelWidth;
using zan::ComputeEdgeSidebarReservedWidth;
using zan::DeriveEdgeSidebarTitle;
using zan::EdgeSidebarApp;
using zan::EdgeSidebarLruSlot;
using zan::HasUnreadBadgeInTitle;
using zan::IsAllowedEdgeSidebarPopupTargetUrl;
using zan::IsAllowedEdgeSidebarUrl;
using zan::IsEdgeSidebarRailMethod;
using zan::kEdgeSidebarDefaultPanelWidthDip;
using zan::kEdgeSidebarMaxPanelWidthDip;
using zan::kEdgeSidebarMinPanelWidthDip;
using zan::kEdgeSidebarRailWidthDip;
using zan::kMaxEdgeSidebarApps;
using zan::kMaxEdgeSidebarUrlBytes;
using zan::kMaxLiveEdgeSidebarApps;
using zan::NormalizeEdgeSidebarApps;
using zan::NormalizeEdgeSidebarUrl;
using zan::RemoveEdgeSidebarApp;
using zan::RemoveEdgeSidebarLruSlot;
using zan::ReorderEdgeSidebarApps;
using zan::ResolveEdgeSidebarUnreadState;
using zan::SelectEdgeSidebarEvictions;
using zan::TouchEdgeSidebarLru;

void TestUrlValidationAndNormalization() {
  assert(NormalizeEdgeSidebarUrl("https://Example.COM/app?x=1#top") ==
         "https://example.com/app?x=1#top");
  assert(NormalizeEdgeSidebarUrl("  HTTP://Localhost:3000/chat  ") ==
         "http://localhost:3000/chat");
  assert(NormalizeEdgeSidebarUrl("https://[::1]:8443/panel") ==
         "https://[::1]:8443/panel");
  assert(IsAllowedEdgeSidebarUrl("https://example.com"));
  assert(IsAllowedEdgeSidebarUrl("http://127.0.0.1:8080/"));

  // Dangerous schemes and malformed inputs must be rejected.
  assert(NormalizeEdgeSidebarUrl("").empty());
  assert(NormalizeEdgeSidebarUrl("   \t\r\n  ").empty());
  assert(NormalizeEdgeSidebarUrl("javascript:alert(1)").empty());
  assert(NormalizeEdgeSidebarUrl("JAVASCRIPT://example.com/%0aalert(1)").empty());
  assert(NormalizeEdgeSidebarUrl("file:///etc/passwd").empty());
  assert(NormalizeEdgeSidebarUrl("chrome://settings").empty());
  assert(NormalizeEdgeSidebarUrl("chrome-extension://abcdef/popup.html").empty());
  assert(NormalizeEdgeSidebarUrl("about:blank").empty());
  assert(NormalizeEdgeSidebarUrl("data:text/html,<h1>hi</h1>").empty());
  assert(NormalizeEdgeSidebarUrl("blob:https://example.com/123").empty());
  assert(NormalizeEdgeSidebarUrl("ftp://example.com/file").empty());
  assert(NormalizeEdgeSidebarUrl("https://").empty());
  assert(NormalizeEdgeSidebarUrl("https:///path").empty());
  assert(NormalizeEdgeSidebarUrl("https://user:pass@example.com").empty());
  assert(NormalizeEdgeSidebarUrl("https://bad host.com").empty());
  assert(NormalizeEdgeSidebarUrl("https://bad\nhost.com").empty());
  assert(NormalizeEdgeSidebarUrl("https://example..com").empty());
  assert(NormalizeEdgeSidebarUrl("https://-bad.example.com").empty());
  assert(NormalizeEdgeSidebarUrl("https://example.com:0").empty());
  assert(NormalizeEdgeSidebarUrl("https://example.com:99999").empty());
  assert(NormalizeEdgeSidebarUrl("https://example.com:abc").empty());
  assert(NormalizeEdgeSidebarUrl("https://example.com/" +
                                 std::string(kMaxEdgeSidebarUrlBytes, 'a'))
             .empty());
  assert(!IsAllowedEdgeSidebarUrl("javascript:void(0)"));
  assert(!IsAllowedEdgeSidebarUrl("file:///tmp/test.html"));
  assert(!IsAllowedEdgeSidebarUrl("chrome://flags"));

  // P2-6: OAuth/SSO user-gesture popups allow empty or about:blank targets
  // while continuing to block dangerous schemes.
  assert(IsAllowedEdgeSidebarPopupTargetUrl(""));
  assert(IsAllowedEdgeSidebarPopupTargetUrl("   "));
  assert(IsAllowedEdgeSidebarPopupTargetUrl("about:blank"));
  assert(IsAllowedEdgeSidebarPopupTargetUrl("https://oauth.example.com/login"));
  assert(IsAllowedEdgeSidebarPopupTargetUrl("http://localhost:3000/callback"));
  assert(!IsAllowedEdgeSidebarPopupTargetUrl("javascript:alert(1)"));
  assert(!IsAllowedEdgeSidebarPopupTargetUrl("file:///etc/passwd"));
  assert(!IsAllowedEdgeSidebarPopupTargetUrl("chrome://settings"));
  assert(!IsAllowedEdgeSidebarPopupTargetUrl("data:text/html,hi"));
}

void TestAppCrudAndLimits() {
  std::vector<EdgeSidebarApp> apps;
  std::string err;

  auto a1 = AddEdgeSidebarApp(apps, "HTTPS://Chat.Example.com/team", "Chat", "", &err);
  assert(a1.has_value());
  assert(a1->id == "app-1");
  assert(a1->url == "https://chat.example.com/team");
  assert(a1->title == "Chat");

  // Duplicate normalized URL rejected.
  err.clear();
  auto dup = AddEdgeSidebarApp(apps, "https://chat.example.com/team", "Dup", "", &err);
  assert(!dup.has_value());
  assert(err == "duplicate_url");

  // Invalid URL rejected.
  err.clear();
  auto bad = AddEdgeSidebarApp(apps, "javascript:alert(1)", "Bad", "", &err);
  assert(!bad.has_value());
  assert(err == "invalid_url");

  // Empty title derives host.
  auto a2 = AddEdgeSidebarApp(apps, "https://docs.example.com/home", "  \n ", "", &err);
  assert(a2.has_value());
  assert(a2->title == "docs.example.com");
  assert(DeriveEdgeSidebarTitle("https://mail.example.com/inbox", "") ==
         "mail.example.com");

  auto a3 = AddEdgeSidebarApp(apps, "https://notes.example.com", "Notes", "", &err);
  assert(a3.has_value());

  // Reorder subset: requested IDs come first, unmentioned stay in relative order.
  assert(ReorderEdgeSidebarApps(apps, {a3->id, a1->id, a3->id, "unknown"}));
  assert(apps.size() == 3);
  assert(apps[0].id == a3->id);
  assert(apps[1].id == a1->id);
  assert(apps[2].id == a2->id);
  assert(!ReorderEdgeSidebarApps(apps, {}));
  assert(!ReorderEdgeSidebarApps(apps, {"does-not-exist"}));

  // Remove existing and missing.
  assert(RemoveEdgeSidebarApp(apps, a2->id));
  assert(!RemoveEdgeSidebarApp(apps, a2->id));
  assert(apps.size() == 2);

  // Fill up to kMaxEdgeSidebarApps (24) and verify 25th is rejected.
  for (size_t i = apps.size(); i < kMaxEdgeSidebarApps; ++i) {
    auto added = AddEdgeSidebarApp(
        apps, "https://app" + std::to_string(i) + ".example.com", "", "", &err);
    assert(added.has_value());
  }
  assert(apps.size() == kMaxEdgeSidebarApps);
  err.clear();
  auto overflow =
      AddEdgeSidebarApp(apps, "https://overflow.example.com", "Over", "", &err);
  assert(!overflow.has_value());
  assert(err == "max_apps_reached");

  // NormalizeEdgeSidebarApps deduplicates, filters invalid, and caps at 24.
  std::vector<EdgeSidebarApp> raw;
  raw.push_back(EdgeSidebarApp{"", "javascript:alert(1)", "Bad", "", false});
  raw.push_back(EdgeSidebarApp{"custom_1", "https://A.example.com", "A", "", false});
  raw.push_back(EdgeSidebarApp{"custom_2", "https://a.example.com", "DupA", "", false});
  for (size_t i = 0; i < 30; ++i) {
    raw.push_back(EdgeSidebarApp{
        "", "https://s" + std::to_string(i) + ".example.com", "", "", false});
  }
  auto clean = NormalizeEdgeSidebarApps(raw);
  assert(clean.size() == kMaxEdgeSidebarApps);
  assert(clean[0].id == "custom_1");
  assert(clean[0].url == "https://a.example.com");
}

void TestLruEvictionPolicy() {
  assert(kMaxLiveEdgeSidebarApps == 4);
  std::vector<EdgeSidebarLruSlot> slots;
  uint64_t seq = 0;

  TouchEdgeSidebarLru(slots, "app-1", ++seq);
  TouchEdgeSidebarLru(slots, "app-2", ++seq);
  TouchEdgeSidebarLru(slots, "app-3", ++seq);
  TouchEdgeSidebarLru(slots, "app-4", ++seq);
  assert(SelectEdgeSidebarEvictions(slots, "app-4").empty());

  // 5th live app evicts oldest ("app-1").
  TouchEdgeSidebarLru(slots, "app-5", ++seq);
  auto evict = SelectEdgeSidebarEvictions(slots, "app-5");
  assert(evict.size() == 1);
  assert(evict[0] == "app-1");
  RemoveEdgeSidebarLruSlot(slots, evict[0]);

  // Re-touch app-2 so app-3 becomes oldest, then add app-6.
  TouchEdgeSidebarLru(slots, "app-2", ++seq);
  TouchEdgeSidebarLru(slots, "app-6", ++seq);
  evict = SelectEdgeSidebarEvictions(slots, "app-6");
  assert(evict.size() == 1);
  assert(evict[0] == "app-3");
  RemoveEdgeSidebarLruSlot(slots, evict[0]);

  // Active app is never evicted even if its seq is oldest.
  slots.clear();
  TouchEdgeSidebarLru(slots, "active-old", 1);
  TouchEdgeSidebarLru(slots, "bg-2", 2);
  TouchEdgeSidebarLru(slots, "bg-3", 3);
  TouchEdgeSidebarLru(slots, "bg-4", 4);
  TouchEdgeSidebarLru(slots, "bg-5", 5);
  evict = SelectEdgeSidebarEvictions(slots, "active-old");
  assert(evict.size() == 1);
  assert(evict[0] == "bg-2");
}

void TestUnreadBadgeDetection() {
  assert(HasUnreadBadgeInTitle("(3) Chat"));
  assert(HasUnreadBadgeInTitle("  (99+) Mail"));
  assert(HasUnreadBadgeInTitle("[1] Alerts"));
  assert(HasUnreadBadgeInTitle("* Workspace"));
  assert(HasUnreadBadgeInTitle("\xE2\x80\xA2 Direct Messages"));
  assert(HasUnreadBadgeInTitle("\xE2\x97\x8F Notifications"));
  assert(HasUnreadBadgeInTitle("\xF0\x9F\x94\xB4 Urgent"));
  assert(HasUnreadBadgeInTitle("\xF0\x9F\x94\xB5 Mention"));

  assert(!HasUnreadBadgeInTitle(""));
  assert(!HasUnreadBadgeInTitle("   "));
  assert(!HasUnreadBadgeInTitle("(0) Chat"));
  assert(!HasUnreadBadgeInTitle("(00) Chat"));
  assert(!HasUnreadBadgeInTitle("(Beta) Linear"));
  assert(!HasUnreadBadgeInTitle("Workspace | General"));

  // Background app gets unread badge on title change.
  assert(ResolveEdgeSidebarUnreadState(false, false, "Chat", "(3) Chat"));
  // Opening the panel for that app clears unread badge immediately.
  assert(!ResolveEdgeSidebarUnreadState(true, true, "(3) Chat", "(3) Chat"));
  // Background app read elsewhere (title drops badge) clears unread.
  assert(!ResolveEdgeSidebarUnreadState(true, false, "(3) Chat", "Chat"));
  // Unrelated non-badge title preserves existing unread state.
  assert(ResolveEdgeSidebarUnreadState(true, false, "Chat", "Chat - General"));
}

void TestPanelWidthAndDisabledZeroLayout() {
  assert(kEdgeSidebarRailWidthDip == 46);
  assert(kEdgeSidebarDefaultPanelWidthDip == 400);
  assert(kEdgeSidebarMinPanelWidthDip == 320);
  assert(kEdgeSidebarMaxPanelWidthDip == 640);

  // Standard wide window (1600 DIP): max = min(640, 720) = 640.
  assert(ClampEdgeSidebarPanelWidth(400, 1600) == 400);
  assert(ClampEdgeSidebarPanelWidth(100, 1600) == 320);
  assert(ClampEdgeSidebarPanelWidth(900, 1600) == 640);

  // Medium window (1000 DIP): max = min(640, 450) = 450.
  assert(ClampEdgeSidebarPanelWidth(500, 1000) == 450);
  assert(ClampEdgeSidebarPanelWidth(300, 1000) == 320);

  // Narrow window (600 DIP): max = floor(600 * 0.45) = 270.
  assert(ClampEdgeSidebarPanelWidth(400, 600) == 270);

  // Unknown window width (0): clamps to [320, 640] (used for pref persistence
  // so narrow windows do not permanently shrink wide-window width preference).
  assert(ClampEdgeSidebarPanelWidth(200, 0) == 320);
  assert(ClampEdgeSidebarPanelWidth(520, 0) == 520);
  assert(ClampEdgeSidebarPanelWidth(800, 0) == 640);
  // Same 520 DIP pref clamps dynamically to 450 DIP on a 1000 DIP window.
  assert(ClampEdgeSidebarPanelWidth(520, 1000) == 450);

  // Disabled state MUST always reserve 0 DIP regardless of panel state.
  assert(ComputeEdgeSidebarReservedWidth(false, false, 400, 1440) == 0);
  assert(ComputeEdgeSidebarReservedWidth(false, true, 400, 1440) == 0);
  assert(ComputeEdgeSidebarReservedWidth(false, true, 640, 1600) == 0);

  // Enabled with collapsed panel reserves rail width only (46 DIP).
  assert(ComputeEdgeSidebarReservedWidth(true, false, 400, 1440) == 46);

  // Enabled with open panel reserves rail + clamped panel width.
  assert(ComputeEdgeSidebarReservedWidth(true, true, 400, 1440) == 446);
  assert(ComputeEdgeSidebarReservedWidth(true, true, 900, 1000) == 46 + 450);
}

void TestRailMethodAllowlist() {
  // The rail surface may only make the Edge sidebar's own calls.
  for (const char* m : {"addEdgeSidebarApp", "removeEdgeSidebarApp",
                        "reorderEdgeSidebarApps", "toggleEdgeSidebarApp", "closeEdgeSidebarPanel",
                        "resizeEdgeSidebarPanel", "reloadEdgeSidebarApp", "openEdgeSidebarAppInTab"}) {
    assert(IsEdgeSidebarRailMethod(m));
  }
  // Turning the sidebar off is Settings' alone (it would detach the rail inside its own press).
  assert(!IsEdgeSidebarRailMethod("setEdgeSidebarEnabled"));
  assert(!IsEdgeSidebarRailMethod("closeTab"));
  assert(!IsEdgeSidebarRailMethod("setFrameColor"));
  assert(!IsEdgeSidebarRailMethod("navigate"));
  assert(!IsEdgeSidebarRailMethod(""));
  assert(!IsEdgeSidebarRailMethod("toggleEdgeSidebarAppX"));
}

}  // namespace

int main() {
  TestUrlValidationAndNormalization();
  TestAppCrudAndLimits();
  TestLruEvictionPolicy();
  TestUnreadBadgeDetection();
  TestPanelWidthAndDisabledZeroLayout();
  TestRailMethodAllowlist();
  std::cout << "EDGE_SIDEBAR_POLICY_TEST_OK\n";
  return 0;
}
