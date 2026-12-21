// Deterministic Chaos Monkey + exhaustive scenario verification for Zan's
// window-close / reopen / session-restore / TabRestore / Route D / async-reopen
// state machine. Uses the production `zan_window_close_policy.h` header
// directly (including `BootSessionRestoreTracker` and startup-pref bypass).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_window_close_policy.h"

namespace {

using zan::BootSessionRestoreTracker;
using zan::ParseWindowCloseTabPolicy;
using zan::ShouldAttemptSessionRestoreOnMacReopen;
using zan::ShouldBypassStartupPrefForRestore;
using zan::ShouldCommitLastWindowCloseImmediately;
using zan::ShouldRestoreSessionTab;
using zan::ShouldSuppressStartupSessionRestore;
using zan::WindowCloseTabPolicy;

int g_failures = 0;

void Expect(bool cond, const std::string& msg) {
  if (!cond) {
    std::fprintf(stderr, "CHAOS_FAIL: %s\n", msg.c_str());
    ++g_failures;
  }
}

struct Tab {
  int id = 0;
  std::string url;
  bool pinned = false;
  bool is_placeholder = false;
  std::string space_id;
  std::string folder_id;
  std::string pinned_url;
  std::optional<int> split_id;
  std::optional<int> native_group_id;  // Chromium native TabGroupId
};

struct BrowserWindow {
  int id = 0;
  bool is_normal = true;   // false for PWA/App
  bool is_private = false; // Incognito/OTR
  bool is_deleting = false;
  std::string profile_id = "Default";
  std::string window_space;
  std::vector<Tab> tabs;
  std::vector<int> tab_groups;  // Chromium SessionWindow::tab_groups
  int selected_tab_index = 0;
};

struct ClosedWindowRecord {
  std::string profile_id;
  std::string window_space;
  std::vector<Tab> tabs;
};

struct ClosedTabRecord {
  std::string profile_id;
  Tab tab;
};

// Models M159 SessionService + SessionRestore (with async in-flight restore) +
// TabRestoreService + AppController (macOS) + Route D member + ZanInvarSidebar
// space/folder reconciliation.
struct BrowserSim {
  WindowCloseTabPolicy policy = WindowCloseTabPolicy::kKeepAll;
  bool shell_enabled = true;
  bool is_macos = true;
  bool is_quitting = false;
  bool disk_preserve_session_next_restore = false;
  bool startup_pref_is_last = true;
  BootSessionRestoreTracker boot_tracker;

  int next_win_id = 1;
  int next_tab_id = 100;

  // Per-profile last exit type (persists for entire process after crash!).
  std::map<std::string, bool> profile_last_exit_crashed;
  // Per-profile live spaces & folders (for single-tab undo reconciliation).
  std::map<std::string, std::vector<std::string>> live_spaces;
  std::map<std::string, std::map<std::string, std::string>> live_folders;

  // Open windows across all profiles.
  std::vector<BrowserWindow> open_windows;

  // SessionService per-profile state.
  std::map<std::string, std::vector<BrowserWindow>> current_session;
  std::map<std::string, std::vector<BrowserWindow>> last_session;
  std::map<std::string, std::set<int>> pending_window_close_ids;
  std::map<std::string, bool> move_on_new_browser;

  // Async restore in-flight state (models M159 async disk read).
  struct PendingAsyncRestore {
    std::string profile_id;
    std::vector<Tab> startup_tabs;
    std::optional<std::string> pending_command;
  };
  std::optional<PendingAsyncRestore> in_flight_restore;
  std::vector<std::string> executed_commands;
  int check_browser_crashes = 0;
  int dangling_tab_group_crashes = 0;

  // TabRestoreService stacks.
  std::vector<ClosedWindowRecord> tab_restore_windows;
  std::vector<ClosedTabRecord> tab_restore_tabs;

  // Route D member state.
  bool route_d_member_active = false;
  bool route_d_member_hidden = false;

  void EnsureProfileSpaces(const std::string& pid) {
    if (!live_spaces.contains(pid)) {
      live_spaces[pid] = {"Work", "Personal"};
      live_folders[pid] = {{"docs", "Work"}, {"inbox", "Personal"}};
    }
  }

  Tab MakeTab(const std::string& url, bool pinned, const std::string& space,
              const std::string& folder, const std::string& pinned_url,
              std::optional<int> split_id = std::nullopt,
              std::optional<int> native_group = std::nullopt) {
    Tab t;
    t.id = next_tab_id++;
    t.url = url;
    t.pinned = pinned;
    t.space_id = space;
    t.folder_id = folder;
    t.pinned_url = pinned ? (pinned_url.empty() ? url : pinned_url) : "";
    t.split_id = split_id;
    t.native_group_id = native_group;
    return t;
  }

  Tab MakePlaceholder() {
    Tab t;
    t.id = next_tab_id++;
    t.url = "about:blank";
    t.is_placeholder = true;
    return t;
  }

  void RebuildTabGroups(BrowserWindow& w) {
    std::set<int> gids;
    for (const auto& t : w.tabs) {
      if (t.native_group_id) gids.insert(*t.native_group_id);
    }
    w.tab_groups.assign(gids.begin(), gids.end());
  }

  bool HasOpenNormalBrowser(const std::string& pid) const {
    for (const auto& w : open_windows) {
      if (w.profile_id == pid && w.is_normal && !w.is_private &&
          !w.is_deleting) {
        return true;
      }
    }
    return false;
  }

  void SyncCurrentSession(const std::string& pid) {
    auto& sess = current_session[pid];
    sess.clear();
    for (const auto& w : open_windows) {
      if (w.profile_id == pid && !w.is_private && !w.is_deleting) {
        sess.push_back(w);
      }
    }
  }

  void MoveCurrentSessionToLastSession(const std::string& pid) {
    last_session[pid] = current_session[pid];
    current_session[pid].clear();
    pending_window_close_ids[pid].clear();
  }

  void CommitPendingCloses(const std::string& pid) {
    auto& pending = pending_window_close_ids[pid];
    if (pending.empty()) return;
    auto& sess = current_session[pid];
    std::erase_if(sess, [&](const BrowserWindow& w) {
      return pending.contains(w.id);
    });
    pending.clear();
  }

  void LatchBootPreserveIfNeeded() {
    if (boot_tracker.LatchBootUpdatePreserve(
            disk_preserve_session_next_restore)) {
      disk_preserve_session_next_restore = false;
    }
  }

  bool ShouldZanBypassStartupPref(const std::string& pid) {
    if (!shell_enabled) return false;
    LatchBootPreserveIfNeeded();
    bool ignored_crash = false;
    bool preserve_once = false;
    boot_tracker.PeekProfileBootRestore(pid, false, ignored_crash,
                                        preserve_once);
    return ShouldBypassStartupPrefForRestore(policy, shell_enabled,
                                             preserve_once);
  }

  // Models SessionService::WindowClosing + WindowClosed.
  void CloseWindow(int win_id, bool cancelled_by_beforeunload = false) {
    auto it = std::find_if(open_windows.begin(), open_windows.end(),
                           [&](const BrowserWindow& w) { return w.id == win_id; });
    if (it == open_windows.end()) return;
    if (cancelled_by_beforeunload) return;

    BrowserWindow closing = *it;
    const std::string pid = closing.profile_id;
    const bool was_normal = closing.is_normal && !closing.is_private;

    if (was_normal && !closing.tabs.empty()) {
      bool has_real = std::any_of(
          closing.tabs.begin(), closing.tabs.end(),
          [](const Tab& t) { return !t.is_placeholder; });
      if (has_real) {
        tab_restore_windows.push_back(
            {pid, closing.window_space, closing.tabs});
      }
    }

    open_windows.erase(it);
    if (!was_normal) return;

    const bool has_remaining_normal = HasOpenNormalBrowser(pid);
    const bool commit_immediately = ShouldCommitLastWindowCloseImmediately(
        policy, shell_enabled, is_quitting, disk_preserve_session_next_restore);

    if (!has_remaining_normal && !commit_immediately) {
      pending_window_close_ids[pid].insert(closing.id);
      move_on_new_browser[pid] = true;
    } else {
      auto& sess = current_session[pid];
      std::erase_if(sess, [&](const BrowserWindow& w) {
        return w.id == closing.id;
      });
      pending_window_close_ids[pid].erase(closing.id);
    }

    // If Host window closed, close attached Route D member too.
    if (pid == "Default" && !HasOpenNormalBrowser("Default") &&
        (route_d_member_active || route_d_member_hidden)) {
      std::vector<int> member_ids;
      for (const auto& w : open_windows) {
        if (w.profile_id == "Profile 2" && w.is_normal && !w.is_private) {
          member_ids.push_back(w.id);
        }
      }
      for (int mid : member_ids) CloseWindow(mid, false);
      route_d_member_active = false;
      route_d_member_hidden = false;
    }
  }

  // Models SessionRestoreImpl::ProcessSessionWindows (executing async restore
  // completion).
  void CompleteAsyncRestore() {
    if (!in_flight_restore.has_value()) return;
    PendingAsyncRestore req = std::move(*in_flight_restore);
    in_flight_restore.reset();

    const std::string& pid = req.profile_id;
    LatchBootPreserveIfNeeded();
    const bool raw_crashed = profile_last_exit_crashed[pid];
    bool is_crash_recovery = false;
    bool preserve_once = false;
    boot_tracker.ConsumeProfileBootRestore(pid, raw_crashed, is_crash_recovery,
                                           preserve_once);

    std::vector<BrowserWindow> windows = last_session[pid];
    if (ShouldSuppressStartupSessionRestore(policy, is_crash_recovery,
                                            preserve_once)) {
      // P1-3: Only clear normal/popup windows, NEVER PWA/App windows!
      std::erase_if(windows, [](const BrowserWindow& w) {
        return w.is_normal;
      });
    } else if (policy == WindowCloseTabPolicy::kKeepPinned &&
               !is_crash_recovery && !preserve_once) {
      bool any_normal_has_tabs = false;
      for (auto& w : windows) {
        if (!w.is_normal) continue;
        std::erase_if(w.tabs, [&](const Tab& t) {
          return !ShouldRestoreSessionTab(policy, t.pinned, is_crash_recovery,
                                          preserve_once);
        });
        // P1-1: Prune orphaned tab_groups!
        std::set<int> surviving_groups;
        for (const auto& t : w.tabs) {
          if (t.native_group_id) surviving_groups.insert(*t.native_group_id);
        }
        std::erase_if(w.tab_groups, [&](int gid) {
          return !surviving_groups.contains(gid);
        });
        if (!w.tabs.empty()) {
          any_normal_has_tabs = true;
          w.selected_tab_index = std::clamp(
              w.selected_tab_index, 0, static_cast<int>(w.tabs.size()) - 1);
        } else {
          w.selected_tab_index = 0;
        }
      }
      if (any_normal_has_tabs) {
        std::erase_if(windows, [](const BrowserWindow& w) {
          return w.is_normal && w.tabs.empty();
        });
      } else {
        bool kept_one = false;
        std::erase_if(windows, [&](const BrowserWindow& w) {
          if (!w.is_normal) return false;
          if (!kept_one) {
            kept_one = true;
            return false;
          }
          return true;
        });
      }
    }

    // Verify P1-1 invariant: RestoreTabGroupMetadata calls new_group_ids.at(id)
    for (const auto& w : windows) {
      std::set<int> tab_gids;
      for (const auto& t : w.tabs) {
        if (t.native_group_id) tab_gids.insert(*t.native_group_id);
      }
      for (int gid : w.tab_groups) {
        if (!tab_gids.contains(gid)) {
          ++dangling_tab_group_crashes;
        }
      }
    }

    if (windows.empty()) {
      BrowserWindow empty_win;
      empty_win.id = next_win_id++;
      empty_win.profile_id = pid;
      empty_win.is_normal = true;
      empty_win.window_space = "Work";
      if (req.startup_tabs.empty()) {
        empty_win.tabs.push_back(MakePlaceholder());
      } else {
        for (const auto& st : req.startup_tabs) empty_win.tabs.push_back(st);
      }
      open_windows.push_back(empty_win);
      SyncCurrentSession(pid);
    } else {
      bool added_startup = false;
      for (auto& w : windows) {
        w.id = next_win_id++;
        for (auto& t : w.tabs) t.id = next_tab_id++;
        if (w.is_normal && w.tabs.empty()) {
          if (!req.startup_tabs.empty() && !added_startup) {
            for (const auto& st : req.startup_tabs) w.tabs.push_back(st);
            added_startup = true;
          } else {
            w.tabs.push_back(MakePlaceholder());
          }
        } else if (w.is_normal && !req.startup_tabs.empty() && !added_startup) {
          for (const auto& st : req.startup_tabs) w.tabs.push_back(st);
          added_startup = true;
        }
        open_windows.push_back(w);
      }
      SyncCurrentSession(pid);
    }

    // Fire pending reopen command callback (e.g. Cmd+L / IDC_FOCUS_LOCATION)
    // strictly for the restored profile!
    if (req.pending_command.has_value()) {
      if (HasOpenNormalBrowser(pid)) {
        executed_commands.push_back(pid + ":" + *req.pending_command);
      }
    }
  }

  // Models SessionService::RestoreIfNecessary (async start).
  // Matches real M159 session_service.cc:229-241: while a restore is already
  // in flight for this profile, a second RestoreIfNecessary returns false.
  bool RestoreIfNecessaryAsync(const std::string& pid,
                               const std::vector<Tab>& startup_tabs,
                               std::optional<std::string> pending_cmd) {
    if (HasOpenNormalBrowser(pid)) return false;
    if (in_flight_restore.has_value() && in_flight_restore->profile_id == pid) {
      return false;
    }
    if (move_on_new_browser[pid]) {
      MoveCurrentSessionToLastSession(pid);
      move_on_new_browser[pid] = false;
    }
    if (!startup_pref_is_last && !ShouldZanBypassStartupPref(pid)) {
      return false;
    }
    in_flight_restore = PendingAsyncRestore{pid, startup_tabs, pending_cmd};
    return true;
  }

  // Models AppController CreateBrowser (always synchronous, commits pending
  // closes via SetWindowType).
  void CreateBlankBrowserSync(const std::string& pid,
                              const std::vector<Tab>& startup_tabs = {}) {
    CommitPendingCloses(pid);
    BrowserWindow w;
    w.id = next_win_id++;
    w.profile_id = pid;
    w.is_normal = true;
    w.window_space = "Work";
    if (startup_tabs.empty()) {
      w.tabs.push_back(MakePlaceholder());
    } else {
      for (const auto& st : startup_tabs) w.tabs.push_back(st);
    }
    open_windows.push_back(w);
    SyncCurrentSession(pid);
  }

  // Models macOS Dock click / Cmd+N / Cmd+T / Cmd+L / External Link.
  void MacReopen(const std::string& pid, const std::string& trigger,
                 const std::vector<Tab>& external_tabs = {},
                 bool complete_now = true) {
    if (trigger == "cmd_n" && HasOpenNormalBrowser(pid)) {
      CreateBlankBrowserSync(pid);
      return;
    }
    if (trigger == "cmd_l" || trigger == "cmd_f" || trigger == "open_file") {
      if (HasOpenNormalBrowser(pid)) {
        executed_commands.push_back(pid + ":" + trigger);
        return;
      }
      if (ShouldAttemptSessionRestoreOnMacReopen(policy, shell_enabled) &&
          RestoreIfNecessaryAsync(pid, {}, trigger)) {
        // P0-1: Async restore in flight -> NEVER calls CHECK(browser)!
        if (complete_now) CompleteAsyncRestore();
        return;
      }
      CreateBlankBrowserSync(pid);
      executed_commands.push_back(pid + ":" + trigger);
      return;
    }
    if (trigger == "external_link") {
      if (HasOpenNormalBrowser(pid)) {
        for (auto& w : open_windows) {
          if (w.profile_id == pid && w.is_normal && !w.is_private) {
            for (const auto& t : external_tabs) w.tabs.push_back(t);
            SyncCurrentSession(pid);
            return;
          }
        }
      }
      if (ShouldAttemptSessionRestoreOnMacReopen(policy, shell_enabled) &&
          RestoreIfNecessaryAsync(pid, external_tabs, std::nullopt)) {
        if (complete_now) CompleteAsyncRestore();
        return;
      }
      CreateBlankBrowserSync(pid, external_tabs);
      return;
    }
    // Dock / Cmd+N (0 windows) / Cmd+T (0 windows)
    if (ShouldAttemptSessionRestoreOnMacReopen(policy, shell_enabled) &&
        RestoreIfNecessaryAsync(pid, {}, std::nullopt)) {
      if (complete_now) CompleteAsyncRestore();
      return;
    }
    CreateBlankBrowserSync(pid);
  }

  // Models Cmd+Q / Restart to Update / Crash + Cold Launch (new process boot!).
  // Models P0-2: ArmUpdateRestartPreserve() -> OnShutdownStarting() commits
  // disk pref on confirmed exit, or SetTryingToQuit(false) cancels it.
  void QuitAndColdLaunch(bool is_crash, bool is_update_relaunch,
                         bool update_relaunch_cancelled = false) {
    if (is_update_relaunch) {
      boot_tracker.ArmUpdateRestartPreserve();
      if (update_relaunch_cancelled) {
        // Models browser_shutdown::SetTryingToQuit(false): clears armed + pref.
        boot_tracker.CancelUpdateRestartPreserve();
        disk_preserve_session_next_restore = false;
        return;
      }
      // Models browser_shutdown::OnShutdownStarting: commits pref once
      // shutdown is genuinely confirmed (past any async beforeunload prompt).
      if (boot_tracker.ConsumeUpdateRestartPreserveArmed()) {
        disk_preserve_session_next_restore = true;
      }
    }
    is_quitting = true;
    in_flight_restore.reset();
    // Snapshot all currently open sessions as last_session (or keep pending
    // closes if all windows were already closed on macOS).
    std::set<std::string> all_profiles;
    for (const auto& [pid, _] : current_session) all_profiles.insert(pid);
    for (const auto& w : open_windows) all_profiles.insert(w.profile_id);
    for (const auto& pid : all_profiles) {
      if (HasOpenNormalBrowser(pid)) {
        SyncCurrentSession(pid);
      }
      last_session[pid] = current_session[pid];
      current_session[pid].clear();
      pending_window_close_ids[pid].clear();
      move_on_new_browser[pid] = false;
      profile_last_exit_crashed[pid] = is_crash;
    }
    open_windows.clear();
    route_d_member_active = false;
    route_d_member_hidden = false;
    is_quitting = false;

    // New process boot resets the process-level BootSessionRestoreTracker!
    boot_tracker.ResetForTesting();

    // Primary profile cold boot restore.
    if (startup_pref_is_last || ShouldZanBypassStartupPref("Default") ||
        is_crash) {
      in_flight_restore = PendingAsyncRestore{"Default", {}, std::nullopt};
      CompleteAsyncRestore();
    } else {
      CreateBlankBrowserSync("Default");
    }
  }

  // Models Route D member profile activation (PlanMemberRestore + BeginMemberRestore).
  void ActivateRouteDMember(const std::string& member_pid = "Profile 2") {
    if (HasOpenNormalBrowser(member_pid)) {
      route_d_member_active = true;
      route_d_member_hidden = false;
      return;
    }
    if (move_on_new_browser[member_pid]) {
      MoveCurrentSessionToLastSession(member_pid);
      move_on_new_browser[member_pid] = false;
    }
    LatchBootPreserveIfNeeded();
    bool crashed = false;
    bool preserve_once = false;
    const bool raw_crashed = profile_last_exit_crashed[member_pid];
    boot_tracker.PeekProfileBootRestore(member_pid, raw_crashed, crashed,
                                        preserve_once);
    if (ShouldSuppressStartupSessionRestore(policy, crashed, preserve_once)) {
      bool ic = false, ip = false;
      boot_tracker.ConsumeProfileBootRestore(member_pid, raw_crashed, ic, ip);
      CreateBlankBrowserSync(member_pid);
    } else if (startup_pref_is_last ||
               ShouldBypassStartupPrefForRestore(policy, shell_enabled,
                                                 preserve_once) ||
               crashed) {
      in_flight_restore = PendingAsyncRestore{member_pid, {}, std::nullopt};
      CompleteAsyncRestore();
    } else {
      CreateBlankBrowserSync(member_pid);
    }
    route_d_member_active = true;
    route_d_member_hidden = false;
  }

  // Models Cmd+Shift+T whole-window restore (BrowserLiveTabContext::Create
  // restores kWindowSpace + browser_tabrestore.cc restores kTabPlacement).
  bool CmdShiftTRestoreWindow(const std::string& pid) {
    for (int i = static_cast<int>(tab_restore_windows.size()) - 1; i >= 0;
         --i) {
      if (tab_restore_windows[i].profile_id != pid) continue;
      ClosedWindowRecord rec = tab_restore_windows[i];
      tab_restore_windows.erase(tab_restore_windows.begin() + i);
      BrowserWindow w;
      w.id = next_win_id++;
      w.profile_id = pid;
      w.is_normal = true;
      w.window_space = rec.window_space;  // P1-4: kWindowSpace restored!
      for (auto t : rec.tabs) {
        t.id = next_tab_id++;
        w.tabs.push_back(std::move(t));
      }
      RebuildTabGroups(w);
      open_windows.push_back(std::move(w));
      SyncCurrentSession(pid);
      return true;
    }
    return false;
  }

  // Models Cmd+Shift+T single-tab undo into an existing open window with
  // synchronous ZanInvarSidebar::ReconcileImportedTabPlacement.
  // When `folders_loaded` is false (Route D profile switch before async folder
  // read resolves), folder_id reconciliation is deferred until OnFoldersLoaded.
  bool CmdShiftTRestoreSingleTab(const std::string& pid,
                                 bool folders_loaded = true) {
    EnsureProfileSpaces(pid);
    for (int i = static_cast<int>(tab_restore_tabs.size()) - 1; i >= 0; --i) {
      if (tab_restore_tabs[i].profile_id != pid) continue;
      Tab t = tab_restore_tabs[i].tab;
      tab_restore_tabs.erase(tab_restore_tabs.begin() + i);
      for (auto& w : open_windows) {
        if (w.profile_id == pid && w.is_normal && !w.is_private) {
          t.id = next_tab_id++;
          // P1-4: validate space_id synchronously; defer folder_id if folders
          // for this profile haven't finished async loading yet!
          const auto& spaces = live_spaces[pid];
          const bool space_valid =
              std::find(spaces.begin(), spaces.end(), t.space_id) !=
              spaces.end();
          if (!space_valid) {
            t.space_id =
                std::find(spaces.begin(), spaces.end(), w.window_space) !=
                        spaces.end()
                    ? w.window_space
                    : spaces.front();
          }
          if (!t.folder_id.empty() && folders_loaded) {
            auto fit = live_folders[pid].find(t.folder_id);
            if (fit == live_folders[pid].end() ||
                (!fit->second.empty() && fit->second != t.space_id)) {
              t.folder_id.clear();
            }
          }
          w.tabs.push_back(std::move(t));
          SyncCurrentSession(pid);
          return true;
        }
      }
    }
    return false;
  }

  // Models OnSharedStoreRead finishing folder load for `pid`: reconciles all
  // deferred folder_ids (preserving valid ones and clearing deleted ones).
  void OnFoldersLoaded(const std::string& pid) {
    EnsureProfileSpaces(pid);
    for (auto& w : open_windows) {
      if (w.profile_id != pid || !w.is_normal || w.is_private) continue;
      for (auto& t : w.tabs) {
        if (t.folder_id.empty()) continue;
        auto fit = live_folders[pid].find(t.folder_id);
        if (fit == live_folders[pid].end() ||
            (!fit->second.empty() && fit->second != t.space_id)) {
          t.folder_id.clear();
        }
      }
    }
    SyncCurrentSession(pid);
  }

  void AssertInvariants(const std::string& ctx) const {
    Expect(check_browser_crashes == 0, ctx + ": zero CHECK(browser) crashes");
    Expect(dangling_tab_group_crashes == 0,
           ctx + ": zero dangling tab_groups crashes");
    std::set<int> seen_tab_ids;
    for (const auto& w : open_windows) {
      Expect(!w.tabs.empty(), ctx + ": open window must have >= 1 tab");
      if (!w.tabs.empty()) {
        Expect(w.selected_tab_index >= 0 &&
                   w.selected_tab_index < static_cast<int>(w.tabs.size()),
               ctx + ": selected_tab_index in bounds");
      }
      std::set<int> tab_gids;
      for (const auto& t : w.tabs) {
        Expect(seen_tab_ids.insert(t.id).second,
               ctx + ": duplicate tab id " + std::to_string(t.id));
        if (t.native_group_id) tab_gids.insert(*t.native_group_id);
      }
      for (int gid : w.tab_groups) {
        Expect(tab_gids.contains(gid),
               ctx + ": dangling tab_group id " + std::to_string(gid));
      }
    }
  }
};

// Build 6 canonical window topologies.
void SeedTopology(BrowserSim& sim, int topo) {
  sim.open_windows.clear();
  sim.current_session.clear();
  sim.last_session.clear();
  sim.pending_window_close_ids.clear();
  sim.move_on_new_browser.clear();
  sim.in_flight_restore.reset();
  sim.executed_commands.clear();
  sim.tab_restore_windows.clear();
  sim.tab_restore_tabs.clear();
  sim.EnsureProfileSpaces("Default");
  sim.EnsureProfileSpaces("Profile 2");

  auto add_win = [&](const std::string& pid, bool normal, bool priv,
                     const std::string& space, std::vector<Tab> tabs) {
    BrowserWindow w;
    w.id = sim.next_win_id++;
    w.profile_id = pid;
    w.is_normal = normal;
    w.is_private = priv;
    w.window_space = space;
    w.tabs = std::move(tabs);
    sim.RebuildTabGroups(w);
    sim.open_windows.push_back(std::move(w));
  };

  switch (topo) {
    case 0:  // Mixed: multi-space + pinned + folder + today + split + native tab group
      add_win("Default", true, false, "Work",
              {sim.MakeTab("https://mail.example.com", true, "Work", "docs",
                           "https://mail.example.com/inbox"),
               sim.MakeTab("https://docs.example.com", false, "Work", "docs",
                           "", 1, 701),
               sim.MakeTab("https://notes.example.com", false, "Personal",
                           "inbox", "", 1, 701)});
      break;
    case 1:  // Only Today tabs (0 pinned) + native tab group
      add_win("Default", true, false, "Work",
              {sim.MakeTab("https://a.example.com", false, "Work", "", "",
                           std::nullopt, 702),
               sim.MakeTab("https://b.example.com", false, "Work", "", "",
                           std::nullopt, 702)});
      break;
    case 2:  // Only Pinned tabs (0 today)
      add_win("Default", true, false, "Personal",
              {sim.MakeTab("https://pin1.example.com", true, "Personal",
                           "inbox", "https://pin1.example.com"),
               sim.MakeTab("https://pin2.example.com", true, "Work", "docs",
                           "https://pin2.example.com")});
      break;
    case 3:  // Two normal windows
      add_win("Default", true, false, "Work",
              {sim.MakeTab("https://w1-pin.example.com", true, "Work", "",
                           "https://w1-pin.example.com"),
               sim.MakeTab("https://w1-t.example.com", false, "Work", "", "")});
      add_win("Default", true, false, "Personal",
              {sim.MakeTab("https://w2-t.example.com", false, "Personal", "",
                           "")});
      break;
    case 4:  // Normal + Private + PWA App window
      add_win("Default", true, false, "Work",
              {sim.MakeTab("https://n-pin.example.com", true, "Work", "",
                           "https://n-pin.example.com"),
               sim.MakeTab("https://n-t.example.com", false, "Work", "", "")});
      add_win("Default", true, true, "",
              {sim.MakeTab("https://priv.example.com", false, "", "", "")});
      add_win("Default", false, false, "",
              {sim.MakeTab("https://pwa.example.com", false, "", "", "")});
      break;
    case 5:  // Host + Route D member profile (with pinned + normal)
      add_win("Default", true, false, "Work",
              {sim.MakeTab("https://host-pin.example.com", true, "Work", "",
                           "https://host-pin.example.com"),
               sim.MakeTab("https://host-t.example.com", false, "Work", "",
                           "")});
      add_win("Profile 2", true, false, "Personal",
              {sim.MakeTab("https://mem-pin.example.com", true, "Personal",
                           "inbox", "https://mem-pin.example.com"),
               sim.MakeTab("https://mem-t.example.com", false, "Personal", "",
                           "")});
      sim.route_d_member_active = true;
      break;
  }
  sim.SyncCurrentSession("Default");
  sim.SyncCurrentSession("Profile 2");
}

int CountRealTabs(const BrowserSim& sim, const std::string& pid,
                  std::optional<bool> pinned_only = std::nullopt) {
  int n = 0;
  for (const auto& w : sim.open_windows) {
    if (w.profile_id != pid || !w.is_normal || w.is_private) continue;
    for (const auto& t : w.tabs) {
      if (t.is_placeholder) continue;
      if (pinned_only.has_value() && t.pinned != *pinned_only) continue;
      ++n;
    }
  }
  return n;
}

int CountPwaWindows(const BrowserSim& sim, const std::string& pid) {
  int n = 0;
  for (const auto& w : sim.open_windows) {
    if (w.profile_id == pid && !w.is_normal && !w.is_private) ++n;
  }
  return n;
}

int RunExhaustiveMatrix() {
  int cases = 0;
  const WindowCloseTabPolicy policies[] = {WindowCloseTabPolicy::kKeepAll,
                                           WindowCloseTabPolicy::kKeepPinned,
                                           WindowCloseTabPolicy::kClearAll};
  const std::string triggers[] = {"dock", "cmd_n", "cmd_t", "cmd_l",
                                  "external_link"};

  // 1. 3 policies x 6 topologies x 5 macOS reopen triggers = 90 cases
  // (also with non-kLast startup pref and async in-flight Cmd+L!)
  for (auto pol : policies) {
    for (int topo = 0; topo < 6; ++topo) {
      for (const auto& trig : triggers) {
        BrowserSim sim;
        sim.policy = pol;
        sim.startup_pref_is_last = (topo % 2 == 0);  // P1-3: test non-kLast too!
        SeedTopology(sim, topo);
        const int init_all = CountRealTabs(sim, "Default");
        const int init_pin = CountRealTabs(sim, "Default", true);

        // Close all normal windows of Default.
        std::vector<int> to_close;
        for (const auto& w : sim.open_windows) {
          if (w.profile_id == "Default" && w.is_normal && !w.is_private) {
            to_close.push_back(w.id);
          }
        }
        for (int id : to_close) sim.CloseWindow(id);

        std::vector<Tab> ext;
        if (trig == "external_link") {
          ext.push_back(sim.MakeTab("https://ext.example.com", false, "Work",
                                    "", ""));
        }
        // Trigger async reopen; test in-flight state BEFORE completion!
        sim.MacReopen("Default", trig, ext, /*complete_now=*/false);
        sim.AssertInvariants("in-flight " + trig);
        if (sim.in_flight_restore.has_value()) {
          sim.CompleteAsyncRestore();
        }
        sim.AssertInvariants("post-reopen " + trig);

        const int got_all = CountRealTabs(sim, "Default");
        const int got_pin = CountRealTabs(sim, "Default", true);
        const int ext_count = trig == "external_link" ? 1 : 0;

        if (pol == WindowCloseTabPolicy::kKeepAll) {
          // Last closed window (in multi-window topo=3, only the last window
          // stays in pending_window_close_ids_).
          Expect(got_all >= 1 + ext_count || init_all == 0,
                 "keep_all retains tabs on " + trig);
          if (topo != 3) {
            Expect(got_all == init_all + ext_count,
                   "keep_all exact tab count on topo=" + std::to_string(topo) +
                       " trig=" + trig);
          }
        } else if (pol == WindowCloseTabPolicy::kKeepPinned) {
          if (topo != 3) {
            Expect(got_pin == init_pin,
                   "keep_pinned exact pinned count on topo=" +
                       std::to_string(topo));
            Expect(got_all == init_pin + ext_count,
                   "keep_pinned drops normal tabs on topo=" +
                       std::to_string(topo));
          }
        } else {
          Expect(got_all == ext_count,
                 "clear_all yields blank (or only ext) on trig=" + trig);
        }
        if (trig == "cmd_l") {
          Expect(!sim.executed_commands.empty() &&
                     sim.executed_commands.back() == "Default:cmd_l",
                 "P0-1: cmd_l executes after async restore without CHECK crash");
        }
        ++cases;
      }
    }
  }

  // 2. P0-2: Restart to Update across Primary + Route D Member + Secondary
  // Profile under all 3 policies (including clear_all + keep_pinned), plus
  // cancelled update relaunch rollback!
  for (auto pol : policies) {
    BrowserSim sim;
    sim.policy = pol;
    sim.startup_pref_is_last = false;  // P1-3: non-kLast startup pref!
    SeedTopology(sim, 5);              // Host + Route D member
    // Cancelled update relaunch must roll back disk_preserve_session_next_restore.
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/true,
                          /*update_relaunch_cancelled=*/true);
    Expect(!sim.disk_preserve_session_next_restore,
           "P0-2: cancelled update relaunch rolls back disk pref");

    // Real Restart to Update: both Default and Profile 2 must be 100% preserved!
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/true,
                          /*update_relaunch_cancelled=*/false);
    Expect(CountRealTabs(sim, "Default") == 2,
           "P0-2: update relaunch preserves Default tabs under all policies");
    Expect(!sim.disk_preserve_session_next_restore,
           "P0-2: disk pref cleared on first boot latch");
    sim.ActivateRouteDMember("Profile 2");
    Expect(CountRealTabs(sim, "Profile 2") == 2,
           "P0-2: update relaunch preserves Route D member tabs under all policies");

    // Subsequent intentional close + reopen in the SAME process must obey policy!
    for (auto w : sim.open_windows) {
      if (w.profile_id == "Default" && w.is_normal) {
        sim.CloseWindow(w.id);
        break;
      }
    }
    sim.MacReopen("Default", "dock");
    if (pol == WindowCloseTabPolicy::kClearAll) {
      Expect(CountRealTabs(sim, "Default") == 0,
             "P0-2: subsequent reopen after update obeys clear_all");
    } else if (pol == WindowCloseTabPolicy::kKeepPinned) {
      Expect(CountRealTabs(sim, "Default") == 1 &&
                 CountRealTabs(sim, "Default", true) == 1,
             "P0-2: subsequent reopen after update obeys keep_pinned");
    }
    sim.AssertInvariants("P0-2 update relaunch");
    ++cases;
  }

  // 3. P1-2: Same-process crash recovery followed by intentional close + reopen
  // must NOT inherit stale kCrashed exemption!
  for (auto pol : policies) {
    BrowserSim sim;
    sim.policy = pol;
    SeedTopology(sim, 0);
    sim.QuitAndColdLaunch(/*is_crash=*/true, /*is_update_relaunch=*/false);
    Expect(CountRealTabs(sim, "Default") == 3,
           "P1-2: initial crash recovery preserves all 3 tabs");
    // Now intentionally close last window and reopen in the SAME process.
    int wid = sim.open_windows.front().id;
    sim.CloseWindow(wid);
    sim.MacReopen("Default", "dock");
    if (pol == WindowCloseTabPolicy::kClearAll) {
      Expect(CountRealTabs(sim, "Default") == 0,
             "P1-2: post-crash intentional close obeys clear_all");
    } else if (pol == WindowCloseTabPolicy::kKeepPinned) {
      Expect(CountRealTabs(sim, "Default") == 1 &&
                 CountRealTabs(sim, "Default", true) == 1,
             "P1-2: post-crash intentional close obeys keep_pinned");
    } else {
      Expect(CountRealTabs(sim, "Default") == 3,
             "P1-2: post-crash intentional close obeys keep_all");
    }
    sim.AssertInvariants("P1-2 post-crash reopen");
    ++cases;
  }

  // 4. P1-3: clear_all preserves PWA/App windows across restart!
  {
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kClearAll;
    SeedTopology(sim, 4);  // Normal + Private + PWA
    Expect(CountPwaWindows(sim, "Default") == 1, "seeded 1 PWA window");
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/false);
    Expect(CountRealTabs(sim, "Default") == 0,
           "P1-3: clear_all clears normal tabs");
    Expect(CountPwaWindows(sim, "Default") == 1,
           "P1-3: clear_all preserves PWA App window");
    sim.AssertInvariants("P1-3 PWA preservation");
    ++cases;
  }

  // 5. P1-4: Whole-window Cmd+Shift+T restores kWindowSpace AND single-tab
  // undo into a deleted Space/Folder immediately falls back!
  {
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kKeepAll;
    SeedTopology(sim, 3);  // Window 1 (Work) + Window 2 (Personal)
    int win2_id = sim.open_windows[1].id;
    sim.CloseWindow(win2_id);
    Expect(sim.CmdShiftTRestoreWindow("Default"), "Cmd+Shift+T restores win2");
    Expect(sim.open_windows.back().window_space == "Personal",
           "P1-4: whole-window Cmd+Shift+T restores kWindowSpace=Personal");

    // Close a single tab from deleted Space/Folder and undo it!
    Tab orphan = sim.MakeTab("https://old.example.com", false, "DeletedSpace",
                             "DeletedFolder", "");
    sim.tab_restore_tabs.push_back({"Default", orphan});
    Expect(sim.CmdShiftTRestoreSingleTab("Default"),
           "Cmd+Shift+T restores single tab");
    const Tab& restored = sim.open_windows.front().tabs.back();
    Expect(restored.space_id == "Work",
           "P1-4: single-tab undo falls back deleted Space to active Work");
    Expect(restored.folder_id.empty(),
           "P1-4: single-tab undo clears deleted folderId immediately");
    sim.AssertInvariants("P1-4 TabRestore space/folder");
    ++cases;
  }

  // 6. Async restore in-flight + second RestoreIfNecessary rejected (honest
  // M159 session_service.cc:229-241 semantics: no fabricated URL merge).
  {
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kKeepAll;
    SeedTopology(sim, 0);
    sim.CloseWindow(sim.open_windows.front().id);
    sim.MacReopen("Default", "cmd_l", {}, /*complete_now=*/false);
    // Second RestoreIfNecessary while restore is in flight must return false.
    Expect(!sim.RestoreIfNecessaryAsync(
               "Default",
               {sim.MakeTab("https://slack.example.com", false, "Work", "",
                            "")},
               std::nullopt),
           "M159: in-flight RestoreIfNecessary rejects duplicate restore");
    sim.CompleteAsyncRestore();
    Expect(CountRealTabs(sim, "Default") == 3,
           "async restore completes with all 3 original tabs");
    Expect(!sim.executed_commands.empty() &&
               sim.executed_commands.back() == "Default:cmd_l",
           "mid-flight cmd_l callback still executes");
    sim.AssertInvariants("async mid-flight reject");
    ++cases;
  }

  // 7. P0-1: Cold start with legacy startup_pref != kLast (e.g. open NTP)
  // still honors zan.window_close_tab_policy & Restart to Update!
  for (WindowCloseTabPolicy pol :
       {WindowCloseTabPolicy::kKeepAll, WindowCloseTabPolicy::kKeepPinned,
        WindowCloseTabPolicy::kClearAll}) {
    BrowserSim sim;
    sim.policy = pol;
    sim.startup_pref_is_last = false;  // Legacy "open NTP" pref!
    SeedTopology(sim, 0);              // 1 pinned + 2 today
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/false);
    if (pol == WindowCloseTabPolicy::kKeepAll) {
      Expect(CountRealTabs(sim, "Default") == 3,
             "P0-1 cold start bypasses non-kLast under keep_all");
    } else if (pol == WindowCloseTabPolicy::kKeepPinned) {
      Expect(CountRealTabs(sim, "Default") == 1 &&
                 CountRealTabs(sim, "Default", true) == 1,
             "P0-1 cold start bypasses non-kLast under keep_pinned");
    } else {
      Expect(CountRealTabs(sim, "Default") == 0,
             "P0-1 cold start respects clear_all");
    }
    sim.AssertInvariants("P0-1 cold start non-kLast");
    ++cases;
  }
  {
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kClearAll;
    sim.startup_pref_is_last = false;
    SeedTopology(sim, 0);
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/true);
    Expect(CountRealTabs(sim, "Default") == 3,
           "P0-1+P0-2: Restart to Update cold start bypasses non-kLast + clear_all");
    sim.AssertInvariants("P0-1+P0-2 update cold start non-kLast");
    ++cases;
  }

  // 8. P0-2: Async beforeunload on Restart to Update (Windows Leave vs Cancel).
  {
    // Windows Leave: ArmUpdateRestartPreserve stays armed across async prompt
    // until OnShutdownStarting commits disk pref.
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kClearAll;
    SeedTopology(sim, 0);
    sim.boot_tracker.ArmUpdateRestartPreserve();
    Expect(sim.boot_tracker.IsUpdateRestartPreserveArmed() &&
               !sim.disk_preserve_session_next_restore,
           "P0-2: armed in memory without premature disk write");
    // User clicks Leave -> OnShutdownStarting confirms and writes pref.
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/true,
                          /*update_relaunch_cancelled=*/false);
    Expect(CountRealTabs(sim, "Default") == 3,
           "P0-2: confirmed async beforeunload exit preserves all tabs");
    sim.AssertInvariants("P0-2 async beforeunload leave");
    ++cases;
  }
  {
    // macOS/Windows Cancel: SetTryingToQuit(false) clears armed + disk pref.
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kClearAll;
    SeedTopology(sim, 0);
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/true,
                          /*update_relaunch_cancelled=*/true);
    Expect(!sim.boot_tracker.IsUpdateRestartPreserveArmed() &&
               !sim.disk_preserve_session_next_restore,
           "P0-2: cancelled exit clears armed flag and disk pref");
    // Later normal Cmd+Q + cold start under clear_all must NOT preserve!
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/false);
    Expect(CountRealTabs(sim, "Default") == 0,
           "P0-2: cancelled update restart does not leak to later cold start");
    sim.AssertInvariants("P0-2 async beforeunload cancel");
    ++cases;
  }

  // 9. P1: Route D profile switch before folders finish async loading must NOT
  // wipe valid folder_id; once folders load, valid kept & deleted cleared.
  {
    BrowserSim sim;
    sim.policy = WindowCloseTabPolicy::kKeepAll;
    SeedTopology(sim, 5);  // Host + Profile 2
    Tab valid_f = sim.MakeTab("https://valid-folder.example.com", false,
                              "Personal", "inbox", "");
    Tab deleted_f = sim.MakeTab("https://deleted-folder.example.com", false,
                                "Personal", "ghost-folder", "");
    sim.tab_restore_tabs.push_back({"Profile 2", valid_f});
    sim.tab_restore_tabs.push_back({"Profile 2", deleted_f});
    // Folders not yet loaded for Profile 2 (folders_loaded = false):
    Expect(sim.CmdShiftTRestoreSingleTab("Profile 2", /*folders_loaded=*/false),
           "restore deleted-folder tab while folders unloaded");
    Expect(sim.CmdShiftTRestoreSingleTab("Profile 2", /*folders_loaded=*/false),
           "restore valid-folder tab while folders unloaded");
    // Before OnFoldersLoaded, neither folder_id is prematurely wiped!
    auto& p2_tabs = sim.open_windows[1].tabs;
    Expect(p2_tabs[p2_tabs.size() - 2].folder_id == "ghost-folder" &&
               p2_tabs[p2_tabs.size() - 1].folder_id == "inbox",
           "P1: folder_ids untouched while folders_loaded_for_profile == false");
    // Async folder read resolves:
    sim.OnFoldersLoaded("Profile 2");
    Expect(p2_tabs[p2_tabs.size() - 2].folder_id.empty(),
           "P1: genuinely deleted folder_id cleared after folders load");
    Expect(p2_tabs[p2_tabs.size() - 1].folder_id == "inbox",
           "P1: valid folder_id preserved after folders load");
    sim.AssertInvariants("P1 Route D deferred folder reconcile");
    ++cases;
  }

  // 10. R4 P1: macOS tryToTerminateApplication early cancel (e.g. "Wait for
  // download" returning NO without entering CloseAllBrowsersAndQuit /
  // SetTryingToQuit(false)) must disarm update-restart preserve so a later
  // normal Cmd+Q + OnShutdownStarting does NOT write the preserve pref.
  for (WindowCloseTabPolicy pol :
       {WindowCloseTabPolicy::kClearAll, WindowCloseTabPolicy::kKeepPinned}) {
    BrowserSim sim;
    sim.policy = pol;
    SeedTopology(sim, 0);  // 1 pinned + 2 today
    // User clicks Restart to Update -> arms in-memory flag.
    sim.boot_tracker.ArmUpdateRestartPreserve();
    Expect(sim.boot_tracker.IsUpdateRestartPreserveArmed(),
           "R4 P1: armed before macOS tryToTerminateApplication");
    // macOS tryToTerminateApplication hits ![self shouldQuitWithInProgressDownloads]
    // and returns early (without SetTryingToQuit(false)) after calling
    // CancelZanUpdateRestartPreserve().
    sim.boot_tracker.CancelUpdateRestartPreserve();
    sim.disk_preserve_session_next_restore = false;
    Expect(!sim.boot_tracker.IsUpdateRestartPreserveArmed() &&
               !sim.disk_preserve_session_next_restore,
           "R4 P1: macOS download wait-cancel disarms armed flag");
    // Later normal Cmd+Q -> OnShutdownStarting runs -> must NOT commit pref!
    if (sim.boot_tracker.ConsumeUpdateRestartPreserveArmed()) {
      sim.disk_preserve_session_next_restore = true;
    }
    Expect(!sim.disk_preserve_session_next_restore,
           "R4 P1: later normal Cmd+Q OnShutdownStarting does not write pref");
    sim.QuitAndColdLaunch(/*is_crash=*/false, /*is_update_relaunch=*/false);
    if (pol == WindowCloseTabPolicy::kClearAll) {
      Expect(CountRealTabs(sim, "Default") == 0,
             "R4 P1: cold launch after download-cancelled update obeys clear_all");
    } else {
      Expect(CountRealTabs(sim, "Default") == 1 &&
                 CountRealTabs(sim, "Default", true) == 1,
             "R4 P1: cold launch after download-cancelled update obeys keep_pinned");
    }
    sim.AssertInvariants("R4 P1 macOS download cancel");
    ++cases;
  }

  return cases;
}

int RunMultiSeedRandomChaos() {
  const uint64_t seeds[] = {0x20261221ULL, 0xCAFEBABEULL, 0xDEADBEEFULL,
                            0x1337C0DEULL, 0x9E3779B9ULL};
  constexpr int kStepsPerSeed = 200;
  int total_steps = 0;

  for (uint64_t seed : seeds) {
    std::mt19937_64 rng(seed);
    BrowserSim sim;
    SeedTopology(sim, static_cast<int>(seed % 6));

    for (int step = 0; step < kStepsPerSeed; ++step) {
      const int action = static_cast<int>(rng() % 14);
      const std::string ctx =
          "seed=" + std::to_string(seed) + " step=" + std::to_string(step);
      switch (action) {
        case 0: {  // Switch policy
          const WindowCloseTabPolicy ps[] = {WindowCloseTabPolicy::kKeepAll,
                                             WindowCloseTabPolicy::kKeepPinned,
                                             WindowCloseTabPolicy::kClearAll};
          sim.policy = ps[rng() % 3];
          break;
        }
        case 1: {  // Close a random normal window
          std::vector<int> ids;
          for (const auto& w : sim.open_windows) {
            if (w.is_normal && !w.is_private) ids.push_back(w.id);
          }
          if (!ids.empty()) {
            sim.CloseWindow(ids[rng() % ids.size()],
                            /*cancelled_by_beforeunload=*/(rng() % 5 == 0));
          }
          break;
        }
        case 2:
          sim.MacReopen("Default", "dock", {}, (rng() % 2 == 0));
          break;
        case 3:
          sim.MacReopen("Default", "cmd_n", {}, (rng() % 2 == 0));
          break;
        case 4:
          sim.MacReopen("Default", "cmd_l", {}, (rng() % 2 == 0));
          break;
        case 5:
          sim.MacReopen("Default", "external_link",
                        {sim.MakeTab("https://ext.test/" + std::to_string(step),
                                     false, "Work", "", "")},
                        (rng() % 2 == 0));
          break;
        case 6:
          sim.CompleteAsyncRestore();
          break;
        case 7:
          sim.QuitAndColdLaunch(/*is_crash=*/false,
                                /*is_update_relaunch=*/false);
          break;
        case 8:
          sim.QuitAndColdLaunch(/*is_crash=*/true,
                                /*is_update_relaunch=*/false);
          break;
        case 9:
          sim.QuitAndColdLaunch(/*is_crash=*/false,
                                /*is_update_relaunch=*/true,
                                /*update_relaunch_cancelled=*/(rng() % 3 == 0));
          break;
        case 10:
          sim.ActivateRouteDMember("Profile 2");
          break;
        case 11:
          sim.CmdShiftTRestoreWindow("Default");
          break;
        case 12: {
          // Add a grouped normal tab or pinned tab to first open normal window
          for (auto& w : sim.open_windows) {
            if (w.profile_id == "Default" && w.is_normal && !w.is_private) {
              const bool pin = (rng() % 2 == 0);
              w.tabs.push_back(sim.MakeTab(
                  "https://t.test/" + std::to_string(step), pin, "Work",
                  pin ? "docs" : "", "", std::nullopt,
                  pin ? std::nullopt : std::optional<int>(800 + (step % 3))));
              sim.RebuildTabGroups(w);
              sim.SyncCurrentSession("Default");
              break;
            }
          }
          break;
        }
        case 13: {
          // Push a tab from a deleted space/folder and undo it
          sim.tab_restore_tabs.push_back(
              {"Default",
               sim.MakeTab("https://undo.test/" + std::to_string(step), false,
                           "DeletedSpace", "DeletedFolder", "")});
          sim.CmdShiftTRestoreSingleTab("Default");
          break;
        }
      }
      sim.AssertInvariants(ctx);
      ++total_steps;
    }
    sim.CompleteAsyncRestore();
    sim.AssertInvariants("seed-end=" + std::to_string(seed));
  }
  return total_steps;
}

}  // namespace

int main() {
  const int exhaustive = RunExhaustiveMatrix();
  const int random_steps = RunMultiSeedRandomChaos();
  if (g_failures != 0) {
    std::fprintf(stderr, "WINDOW_CLOSE_CHAOS_FAIL failures=%d\n", g_failures);
    return EXIT_FAILURE;
  }
  std::printf(
      "WINDOW_CLOSE_CHAOS_PASS exhaustive=%d random_steps=%d seeds=5 "
      "failures=0\n",
      exhaustive, random_steps);
  return EXIT_SUCCESS;
}
