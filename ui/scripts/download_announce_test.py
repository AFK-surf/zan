#!/usr/bin/env python3
"""Compiles what decides who tells of a download, as it is, over fakes (Mock
host): the sidebar's ListsDownloads / AnnouncesDownloads / OnDownloadStarted, for
the windows whose downloads Chromium's own bubble leaves to Zan."""

import sys

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice

SIDEBAR = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SWITCHES = (ZAN_DIR / "zan_switches.cc").read_text(encoding="utf-8")


def take(start: str) -> str:
    return extract_slice(SIDEBAR, start, "\n}\n", include_end=True)


SIDE = r'''
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <string>
#include <vector>

static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "DOWNLOAD_ANNOUNCE_FAIL: %s\n", what); std::exit(1); }
}

struct Profile {};
struct BrowserWindowInterface {
  Profile* profile;
  bool toolbar_hidden = true;
  Profile* GetProfile() const { return profile; }
};
static bool IsViewsToolbarHiddenForBrowser(const BrowserWindowInterface* b) { return b->toolbar_hidden; }
struct ZanDownloadFlightWidget {
  static inline bool available = true;
  static bool IsAvailable() { return available; }
};
struct PrefService {
  std::string section = "bookmarks";
  void SetString(const char*, const char* v) { section = v; }
};
constexpr char kLibrarySectionPref[] = "";
static PrefService g_prefs;
static PrefService* TopToolbarPrefsFor(Profile*) { return &g_prefs; }
namespace views { struct View { bool IsDrawn() const { return true; } }; }
struct Shell {
  bool flyout_layout_active() const { return false; }
  int CollapsedRailWidthDip() const { return 0; }
};
struct State { bool collapsed = false; bool IsCollapsed() const { return collapsed; } };

struct ZanInvarSidebar {
  ZanInvarSidebar(BrowserWindowInterface* host, BrowserWindowInterface* active) : browser_(host), active_(active) {}
  BrowserWindowInterface* browser_;
  BrowserWindowInterface* active_;
  bool in_use = true;
  int surface_id_ = 1;
  int host_ui_action_seq_ = 0, docked = 0;
  std::string host_ui_action_;
  views::View view;
  Shell shell; Shell* shell_view_ = &shell;
  State state; State* state_controller_ = &state;
  BrowserWindowInterface* GetActiveBrowser() const { return active_; }
  bool IsActiveHostWindow() const { return in_use; }
  views::View* ActiveSidebarHostView() { return &view; }
  void FlyDownload(std::nullopt_t) { if (in_use) ++docked; }  // (it asks IsActiveHostWindow itself)
  bool ListsDownloads() const;
  void OnDownloadStarted();
};
static std::map<const BrowserWindowInterface*, ZanInvarSidebar*> g_live;
static const std::map<const BrowserWindowInterface*, ZanInvarSidebar*>& LiveSidebarsByHost() { return g_live; }
static std::map<const BrowserWindowInterface*, const BrowserWindowInterface*> g_hosts;
static const BrowserWindowInterface* GetHostForMemberBrowser(const BrowserWindowInterface* b) {
  auto it = g_hosts.find(b);
  return it == g_hosts.end() ? nullptr : it->second;
}
''' + "\n".join(
    take(s)
    for s in (
        "bool ZanInvarSidebar::ListsDownloads() const {",
        "bool AnnouncesDownloads(BrowserWindowInterface* browser) {",
        "void ZanInvarSidebar::OnDownloadStarted() {",
    )
) + r'''
static void TestSidebar() {
  Profile p, q;
  BrowserWindowInterface a{&p}, b{&p}, member{&q}, bare{&p};
  ZanInvarSidebar one{&a, &a}, two{&b, &b};
  two.in_use = false;
  g_live = {{&a, &one}, {&b, &two}};
  Check(AnnouncesDownloads(&a) && AnnouncesDownloads(&b), "in use or behind another app: never Chromium's bubble");
  Check(!AnnouncesDownloads(&bare) && !AnnouncesDownloads(nullptr), "a window with no sidebar keeps it");
  one.state.collapsed = two.state.collapsed = true;
  one.OnDownloadStarted();
  Check(one.host_ui_action_seq_ == 1 && one.host_ui_action_ == "downloadStarted" && g_prefs.section == "downloads" &&
            one.docked == 1, "a start turns the Library to Downloads, and with the sidebar away the button comes out");
  g_prefs.section = "bookmarks";
  two.OnDownloadStarted();
  Check(g_prefs.section == "downloads" && two.docked == 0, "behind another app the Library turns too, and nothing flies");
  one.state.collapsed = false;
  one.OnDownloadStarted();
  Check(one.docked == 1, "with the sidebar up no button comes out");

  // Where Zan cannot tell, neither half acts.
  const auto stays = [&](const char* what) {
    const int seq = one.host_ui_action_seq_;
    one.OnDownloadStarted();
    Check(!AnnouncesDownloads(&a) && one.host_ui_action_seq_ == seq, what);
  };
  ZanDownloadFlightWidget::available = false;
  stays("an older UI library, or Windows without its switch: Chromium's bubble");
  ZanDownloadFlightWidget::available = true;
  one.surface_id_ = -1;
  stays("no sidebar up: Chromium's bubble");
  one.surface_id_ = 1;
  a.toolbar_hidden = false;
  stays("the toolbar on show: its own button's bubble");
  a.toolbar_hidden = true;

  // Another Profile's window inside this one.
  g_hosts[&member] = &a;
  Check(AnnouncesDownloads(&member) && AnnouncesDownloads(&a), "the Profile not on show is no reason for the bubble");
  one.active_ = &member;
  Check(AnnouncesDownloads(&member) && AnnouncesDownloads(&a), "nor the one behind it");
}
'''

SWITCH = r'''
#include <set>
#include <string>
namespace sw {
inline constexpr char kZanWinDownloadFlightSwitch[] = "zan-win-download-flight";
static std::set<std::string> g_line;
namespace base { struct CommandLine {
  static CommandLine* ForCurrentProcess() { static CommandLine c; return &c; }
  bool HasSwitch(const char* s) const { return g_line.contains(s); }
}; }
static bool IsInvarUiEnabled() { return !g_line.contains("disable-zan-shell"); }
#define BUILDFLAG(x) BUILDFLAG_##x
''' + extract_slice(SWITCHES, "bool IsDownloadFlightEnabled() {", "\n}\n", include_end=True) + r'''
}  // namespace sw
static void TestSwitch() {
  Check(sw::IsDownloadFlightEnabled() == !BUILDFLAG(IS_WIN), "on for macOS, off for Windows");
  sw::g_line = {"zan-win-download-flight"};
  Check(sw::IsDownloadFlightEnabled(), "Windows with its switch");
  sw::g_line.insert("disable-zan-shell");
  Check(!sw::IsDownloadFlightEnabled(), "never without the shell");
}
int main() {
  TestSidebar();
  TestSwitch();
  std::printf("DOWNLOAD_ANNOUNCE_TEST_OK\n");
}
'''


def main() -> int:
    for win in (0, 1):
        compile_and_run(f"#define BUILDFLAG_IS_WIN {win}\n" + SIDE + SWITCH, "download_announce_test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
