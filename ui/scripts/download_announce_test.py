#!/usr/bin/env python3
"""Compiles what decides who tells of a download, as it is, over fakes (Mock
host): NeedsBubble from 0015-download-bubble.patch for each state a download can
be in, its GetPartialView for one that ends soon after another's bubble, and the sidebar's CanAnnounceDownloads / AnnouncesDownloads /
OnDownloadStarted for the window that tells."""

import sys

from cpp_host_harness import REPO_ROOT, ZAN_DIR, compile_and_run, extract_slice

SIDEBAR = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
PATCH = (REPO_ROOT / "engine/patches/0015-download-bubble.patch").read_text(encoding="utf-8")
ADDED = "\n".join(l[1:] for l in PATCH.splitlines() if l.startswith("+") and not l.startswith("+++"))
AFTER = "\n".join(l[1:] for l in PATCH.splitlines() if l[:1] in (" ", "+") and not l.startswith("+++"))
SWITCHES = (ZAN_DIR / "zan_switches.cc").read_text(encoding="utf-8")


def take(start: str) -> str:
    return extract_slice(SIDEBAR, start, "\n}\n", include_end=True)


BUBBLE = r'''
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

static void Check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "DOWNLOAD_ANNOUNCE_FAIL: %s\n", what); std::exit(1); }
}

namespace base { using Time = int; }
namespace download {
enum DownloadDangerType { NOT_DANGEROUS, PROMPT_FOR_SCANNING, ASYNC_SCANNING, DANGEROUS_CONTENT };
struct DownloadItem {
  enum DownloadState { IN_PROGRESS, COMPLETE, CANCELLED, INTERRUPTED };
  enum class InsecureDownloadStatus { SAFE, BLOCK, SILENT_BLOCK };
};
}  // namespace download
namespace offline_items_collection {
enum class FailState { NO_FAILURE, FILE_BLOCKED, LOCAL_DOWNLOAD_BLOCKED, FILE_VIRUS_INFECTED, FILE_SECURITY_CHECK_FAILED, NETWORK_FAILED };
}
using offline_items_collection::FailState;
using Item = download::DownloadItem;
struct DownloadUIModel {
  Item::DownloadState state;
  bool held = false;
  FailState why = FailState::NO_FAILURE;
  Item::InsecureDownloadStatus insecure = Item::InsecureDownloadStatus::SAFE;
  bool actioned = false;  // (GetDownloadUIModels leaves these out)
  int id = 0;
  download::DownloadDangerType danger = download::NOT_DANGEROUS;
  Item::DownloadState GetState() const { return state; }
  FailState GetLastFailState() const { return why; }
  int GetContentId() const { return id; }
  download::DownloadDangerType GetDangerType() const { return danger; }
  void SetActionedOn(bool on) { actioned = on; }
  Item::InsecureDownloadStatus GetInsecureDownloadStatus() const { return insecure; }
};
using DownloadUIModelPtr = std::unique_ptr<DownloadUIModel>;
bool IsModelInProgress(const DownloadUIModel* m) { return m->state == Item::IN_PROGRESS && !m->held; }
''' + "namespace zan { bool WasDownloadBlocked(const DownloadUIModel* model); }\n" + extract_slice(ADDED, "bool zan::WasDownloadBlocked(", "\n}\n", include_end=True) + extract_slice(ADDED, "bool NeedsBubble(", "\n}\n", include_end=True) + r'''
static bool Needs(std::vector<DownloadUIModel> items) {
  std::vector<DownloadUIModelPtr> models;
  for (auto& i : items) if (!i.actioned) models.push_back(std::make_unique<DownloadUIModel>(i));
  return std::ranges::any_of(models, &NeedsBubble);
}

static void TestBubble() {
  const DownloadUIModel done{Item::COMPLETE}, going{Item::IN_PROGRESS}, held{Item::IN_PROGRESS, true};
  const DownloadUIModel blocked{Item::INTERRUPTED, false, FailState::FILE_BLOCKED};
  Check(!Needs({}) && !Needs({done}) && !Needs({going}) && !Needs({{Item::CANCELLED}}), "ordinary ends are Zan's to tell");
  Check(Needs({held}) && Needs({done, held}), "a warning waits for Keep or Discard, last to end or not");
  Check(Needs({blocked}) && Needs({done, blocked}) && Needs({blocked, done}), "a policy block is explained, last to end or not");
  DownloadUIModel told = blocked;
  told.actioned = true;
  Check(!Needs({told, done}) && Needs({told, blocked}), "once each: a second block after the first is told too");
  DownloadUIModel silent = blocked;
  silent.insecure = Item::InsecureDownloadStatus::SILENT_BLOCK;
  Check(!Needs({silent}) && Needs({silent, held}), "a silent block stays silent");
  for (FailState why : {FailState::LOCAL_DOWNLOAD_BLOCKED, FailState::FILE_VIRUS_INFECTED, FailState::FILE_SECURITY_CHECK_FAILED})
    Check(Needs({{Item::INTERRUPTED, false, why}}), "so is one a scan stopped");
  Check(!Needs({{Item::INTERRUPTED, false, FailState::NETWORK_FAILED}}), "a lost connection opens nothing");
}
'''

MISSED = r'''
struct BrowserWindowInterface {};
struct Profile { BrowserWindowInterface* front; };
struct ProfileBrowserCollection {
  Profile* p;
  static ProfileBrowserCollection* GetForProfile(Profile* p) { static ProfileBrowserCollection c; c.p = p; return &c; }
  BrowserWindowInterface* GetLastActiveBrowser() { return p->front; }
};
static bool g_announces = true;
static int g_now = 100;
namespace zan { bool AnnouncesDownloads(BrowserWindowInterface*) { return g_announces; } }
namespace download { using namespace ::download; bool IsDownloadBubblePartialViewEnabled(Profile*) { return true; } }
struct Clock { static int Now() { return g_now; } };
constexpr int kShowPartialViewMinInterval = 15;
''' + extract_slice(ADDED, "auto NeedOf(", "\n}\n", include_end=True) + r'''
struct DownloadBubbleUIController {
  DownloadBubbleUIController(BrowserWindowInterface* b, Profile* p) : browser_(b), profile_{p} {}
  // DownloadDisplayController and the toolbar's ShowDetails, OnBubbleClosing.
  struct Display {
    DownloadBubbleUIController* c;
    std::vector<int> up{};
    void OnUpdatedItem(bool, bool may_show_details) {
      if (!may_show_details || !up.empty()) return;
      for (auto& m : c->GetPartialView()) up.push_back(m->id);
    }
    void Close() { up.clear(); c->ShowMissedDownloads(); }
  } display{this}, *display_controller_ = &display;
  BrowserWindowInterface* browser_;
  struct Ptr { Profile* p; Profile* get() const { return p; } operator Profile*() const { return p; } } profile_;
  std::vector<DownloadUIModel> all{};
  bool last_primary_view_was_partial_ = false;
  std::optional<base::Time> last_partial_view_shown_time_;
  std::set<std::tuple<int, Item::DownloadState, download::DownloadDangerType, Item::InsecureDownloadStatus>> last_partial_view_needs_{};
  std::vector<DownloadUIModelPtr> GetDownloadUIModels(bool) {
    std::vector<DownloadUIModelPtr> out;
    for (auto& m : all) if (!m.actioned) out.push_back(std::make_unique<DownloadUIModel>(m));
    return out;
  }
  std::vector<DownloadUIModelPtr> GetPartialView();
  bool HasMissedDownloads();
  void ShowMissedDownloads();
  // As OnDownloadItemUpdated does.
  void Ends(DownloadUIModel m) {
    std::erase_if(all, [&](const auto& o) { return o.id == m.id; });
    all.push_back(m);
    const DownloadUIModel& model = m;
    const bool is_done = !IsModelInProgress(&m);
''' + extract_slice(AFTER, "  if (!is_done) {", "\n  }\n", include_end=True) + r'''
    display.OnUpdatedItem(is_done, is_done && std::ranges::any_of(GetDownloadUIModels(false), &NeedsBubble));
  }
};
''' + "".join(extract_slice(AFTER, s, "\n}\n", include_end=True) for s in (
    "std::vector<DownloadUIModelPtr> DownloadBubbleUIController::GetPartialView() {",
    "bool DownloadBubbleUIController::HasMissedDownloads() {",
    "void DownloadBubbleUIController::ShowMissedDownloads() {",
)).replace("base::Time::Now()", "Clock::Now()") + r'''
static DownloadUIModel Of(int id, DownloadUIModel m) { m.id = id; return m; }
static DownloadUIModel Warns(download::DownloadDangerType why, bool held = true) {
  DownloadUIModel m{Item::IN_PROGRESS, held};
  m.id = 1;
  m.danger = why;
  return m;
}
static void TestWarnings() {
  using namespace download;
  BrowserWindowInterface a;
  Profile p{&a};
  DownloadBubbleUIController c(&a, &p);
  c.Ends(Warns(PROMPT_FOR_SCANNING));
  c.display.Close();
  g_now += 4;
  c.Ends(Warns(ASYNC_SCANNING, false));
  Check(c.display.up.empty(), "a scan under way opens nothing");
  c.Ends(Warns(DANGEROUS_CONTENT));
  Check(c.display.up.size() == 1, "the scan's warning is shown, 4 seconds after its prompt");
  c.display.Close();
  c.Ends(Warns(DANGEROUS_CONTENT));
  Check(c.display.up.empty(), "the same warning, updated, is not shown again");
  c.Ends(Warns(PROMPT_FOR_SCANNING));
  Check(c.display.up.size() == 1, "another warning is, with no scan in between");
  c.display.Close();
  c.Ends(Warns(ASYNC_SCANNING, false));
  c.Ends(Warns(PROMPT_FOR_SCANNING));
  Check(c.display.up.size() == 1, "so is the same prompt once a scan has run");
  c.display.Close();
  DownloadUIModel insecure = Warns(PROMPT_FOR_SCANNING);
  insecure.insecure = Item::InsecureDownloadStatus::BLOCK;
  c.Ends(insecure);
  Check(c.display.up.size() == 1, "and a warning about how it was sent");
  g_now += 100;
}
static void TestMissed() {
  const DownloadUIModel done{Item::COMPLETE}, going{Item::IN_PROGRESS}, held{Item::IN_PROGRESS, true};
  const DownloadUIModel blocked{Item::INTERRUPTED, false, FailState::FILE_BLOCKED};
  using Ids = std::vector<int>;
  BrowserWindowInterface a, b;
  Profile p{&a};
  {
    DownloadBubbleUIController c(&a, &p);
    c.Ends(Of(1, held));
    Check(c.display.up == Ids{1}, "the first is shown");
    c.Ends(Of(2, held));
    Check(c.display.up == Ids{1}, "a second one waits for the bubble that is up");
    c.display.Close();
    Check(c.display.up == Ids({1, 2}), "and is shown once it closes");
    c.display.Close();
    Check(c.display.up.empty(), "which brings nothing up a third time");
    g_now += 7;
    c.Ends(Of(3, done));
    Check(c.display.up.empty(), "nor does an ordinary download, within Chromium's 15 seconds");
    c.Ends(Of(4, blocked));
    Check(c.display.up == Ids({1, 2, 3, 4}), "a block in that time is shown at once");
    c.display.Close();
    c.Ends(Of(1, blocked));
    Check(c.display.up.size() == 4, "so is one the user kept, and a scan then blocked");
    c.display.Close();
    Check(c.display.up.empty(), "once");
    g_now += 15;
    c.Ends(Of(5, done));
    Check(!c.display.up.empty(), "after the 15 seconds, as before");
  }
  {
    DownloadBubbleUIController c(&a, &p);
    c.all = {Of(2, going)};
    c.Ends(Of(1, held));
    c.display.Close();
    c.Ends(Of(2, held));
    Check(c.display.up == Ids({1, 2}), "one that was still downloading in the last bubble was not told of there");
    c.Ends(Of(3, blocked));
    p.front = &b;
    c.display.Close();
    Check(c.display.up.empty(), "a window behind another opens none");
    p.front = &a;
    g_announces = false;
    c.display.Close();
    c.Ends(Of(4, blocked));
    Check(c.display.up.empty(), "where Zan does not tell, Chromium's 15 seconds stand");
    g_announces = true;
  }
}
'''

SHOWN = r'''
namespace viz { struct FrameTimingDetails {}; }
struct Rect {
  int y = 0, h = 0;
  bool IsEmpty() const { return h <= 0; }
  bool operator==(const Rect&) const = default;
};
namespace rows {
struct Widget { bool closed = false; bool IsClosed() const { return closed; } };
struct View {
  Widget* widget = nullptr;
  const Widget* GetWidget() const { return widget; }
  std::vector<View*> kids;
  int top = 0, height = 0;
  static inline int viewport = 450;
  virtual ~View() = default;
  const std::vector<View*>& children() const { return kids; }
  Rect GetLocalBounds() const { return {0, height}; }
  Rect GetVisibleBounds() const { return {0, std::clamp(viewport - top, 0, height)}; }
};
}  // namespace rows
struct DownloadBubblePrimaryView : rows::View {
  std::map<int, rows::View> list;
  rows::View* GetRow(int id) { auto it = list.find(id); return it == list.end() ? nullptr : &it->second; }
};
struct RowInfo { DownloadUIModel* m; DownloadUIModel* model() const { return m; } };
struct ListInfo { std::vector<RowInfo> r; const std::vector<RowInfo>& rows() const { return r; } };
struct ContentsInfo { ListInfo l; const ListInfo& row_list_view_info() const { return l; } };
struct DownloadBubbleContentsView : rows::View {
  ContentsInfo i;
  ContentsInfo& info() { return i; }
};
namespace views {
using View = rows::View;
using Widget = rows::Widget;
struct ViewTracker { View* v; View* view() { return v; } };
template <typename T> T* AsViewClass(View* v) { return dynamic_cast<T*>(v); }
''' + extract_slice(ADDED, "void SettleShownBlocks(", "\n}\n", include_end=True) + r'''
}  // namespace views

static void TestShown() {
  // Seven rows whose long names wrap: the bubble is as tall as 7.5 plain ones.
  std::vector<DownloadUIModel> items;
  for (int id = 0; id < 7; ++id) {
    items.push_back({Item::INTERRUPTED, false, FailState::FILE_BLOCKED});
    items.back().id = id;
  }
  items[1] = {Item::COMPLETE};
  items[1].id = 1;
  items[2] = {Item::IN_PROGRESS, true};
  items[2].id = 2;
  DownloadBubblePrimaryView primary;
  rows::View security;
  DownloadBubbleContentsView contents;
  contents.kids = {&security, &primary};
  for (auto& m : items) {
    auto& row = primary.list[m.id];
    row.height = 80;
    row.top = 80 * m.id;
    contents.i.l.r.push_back({&m});
  }
  views::SettleShownBlocks(std::make_unique<views::ViewTracker>(views::ViewTracker{nullptr}), {});
  rows::Widget bubble{true};
  contents.widget = &bubble;
  views::SettleShownBlocks(std::make_unique<views::ViewTracker>(views::ViewTracker{&contents}), {});
  Check(!items[0].actioned, "closed, or closing, before its first frame: nothing was shown");
  bubble.closed = false;
  views::SettleShownBlocks(std::make_unique<views::ViewTracker>(views::ViewTracker{&contents}), {});
  Check(items[0].actioned && items[3].actioned && items[4].actioned, "a block shown whole is explained");
  Check(!items[1].actioned && !items[2].actioned, "a finished one, or one held for a decision, is left alone");
  Check(!items[5].actioned && !items[6].actioned, "one cut off by the bubble's edge, or under it, is not");
  Check(Needs({items[0], items[6]}) && !Needs({items[0], items[3]}), "so a later download brings up those alone");
}
'''

SIDE = r'''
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
  void FlyDownload(std::nullopt_t) { ++docked; }
  bool CanAnnounceDownloads() const;
  void OnDownloadStarted();
};
static std::vector<ZanInvarSidebar*> g_sidebars;
static ZanInvarSidebar* FindSidebarForBrowser(BrowserWindowInterface* b) {
  for (auto* s : g_sidebars) if (b && (s->browser_ == b || s->active_ == b)) return s;
  return nullptr;
}
''' + "\n".join(
    take(s)
    for s in (
        "bool ZanInvarSidebar::CanAnnounceDownloads() const {",
        "bool AnnouncesDownloads(BrowserWindowInterface* browser) {",
        "void ZanInvarSidebar::OnDownloadStarted() {",
    )
) + r'''
static void TestSidebar() {
  Profile p, q;
  BrowserWindowInterface a{&p}, b{&p}, member{&q}, bare{&p};
  ZanInvarSidebar one{&a, &a}, two{&b, &b};
  two.in_use = false;
  g_sidebars = {&one, &two};
  Check(AnnouncesDownloads(&a) && !AnnouncesDownloads(&b) && !AnnouncesDownloads(&bare), "the window in use tells, alone");
  one.OnDownloadStarted();
  two.OnDownloadStarted();
  Check(one.host_ui_action_seq_ == 1 && one.host_ui_action_ == "downloadStarted" && two.host_ui_action_seq_ == 0 &&
            g_prefs.section == "downloads" && one.docked == 0, "one start, one window");
  one.state.collapsed = true;
  one.OnDownloadStarted();
  Check(one.docked == 1, "with the sidebar away, the button comes out");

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
  one.in_use = false;
  stays("another app in front: Chromium's bubble, over the window it is in");
  one.in_use = true;

  // Another Profile's window inside this one.
  one.active_ = &member;
  Check(AnnouncesDownloads(&member) && !AnnouncesDownloads(&a), "the Profile on show, and not the one behind it");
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
  TestBubble();
  missed::TestMissed();
  missed::TestWarnings();
  TestShown();
  TestSidebar();
  TestSwitch();
  std::printf("DOWNLOAD_ANNOUNCE_TEST_OK\n");
}
'''


# In a namespace of its own: the sidebar's half has another Profile and window.
MISSED_NS = "namespace missed {\n" + MISSED + "}  // namespace missed\n"


def main() -> int:
    for win in (0, 1):
        compile_and_run(f"#define BUILDFLAG_IS_WIN {win}\n" + BUBBLE + MISSED_NS + SHOWN + SIDE.replace('namespace views { struct View {', 'namespace side { struct View {').replace('views::View', 'side::View') + SWITCH, "download_announce_test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
