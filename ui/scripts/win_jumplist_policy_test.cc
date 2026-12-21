#include "chrome/browser/ui/zan/zan_win_jumplist_policy.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

void TestAppIdAndUserDataDirIsolation() {
  EXPECT(zan::ResolveWinJumpListAppId(L"AFKSurf.Zan") == L"AFKSurf.Zan");
  EXPECT(zan::ResolveWinJumpListAppId(L"") == zan::kZanWinAppUserModelId);

  // Production ZanLauncher passes --user-data-dir="%LOCALAPPDATA%\Zan\User Data".
  const std::wstring zan_default =
      zan::ResolveZanDefaultUserDataDir(L"C:\\Users\\a\\AppData\\Local\\");
  EXPECT(zan_default == L"C:\\Users\\a\\AppData\\Local\\Zan\\User Data");
  EXPECT(zan::ResolveZanDefaultUserDataDir(L"").empty());

  // Default launch without --user-data-dir is allowed.
  EXPECT(zan::IsSharedJumpListAllowedForUserDataDir(false, L"", L""));
  // Production ZanLauncher --user-data-dir="%LOCALAPPDATA%\Zan\User Data" MUST
  // be allowed (case/slash normalized).
  EXPECT(zan::IsSharedJumpListAllowedForUserDataDir(
      true, L"c:/Users/a/AppData/Local/Zan/User Data/", zan_default));
  // Another custom --user-data-dir MUST be rejected so it cannot contend on
  // the shared AFKSurf.Zan Jump List.
  EXPECT(!zan::IsSharedJumpListAllowedForUserDataDir(
      true, L"D:\\ZanIsolatedProfile", zan_default));
  // Explicit --user-data-dir with missing/unresolved default fails closed.
  EXPECT(!zan::IsSharedJumpListAllowedForUserDataDir(
      true, L"D:\\ZanIsolatedProfile", L""));
}

void TestSingleProfileGuardAndFailClosed() {
  const std::wstring profile_default =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Default";
  const std::wstring profile_work =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Profile 1";

  EXPECT(zan::ShouldProfileUpdateSharedJumpList(
      profile_default, profile_default, true, true));
  EXPECT(zan::ShouldProfileUpdateSharedJumpList(
      L"c:/Users/alice/AppData/Local/Zan/User Data/Default/", profile_default,
      true, true));
  EXPECT(!zan::ShouldProfileUpdateSharedJumpList(profile_work, profile_default,
                                                 true, true));
  EXPECT(!zan::ShouldProfileUpdateSharedJumpList(profile_default,
                                                 profile_default, false, true));
  EXPECT(!zan::ShouldProfileUpdateSharedJumpList(profile_default,
                                                 profile_default, true, false));
  EXPECT(!zan::ShouldProfileUpdateSharedJumpList(profile_default, L"", true,
                                                 true));
}

void TestSharedOwnerSwitchingAndLateCommitRejection() {
  const std::wstring profile_a =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Default";
  const std::wstring profile_b =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Profile 1";
  constexpr uintptr_t kHostA = 0x1001;

  zan::WinJumpListOwnerState state;

  // Initial startup (kUnset): A matches last-used and claims generation 1.
  const uint64_t gen_a = zan::TryClaimSharedJumpListUpdate(
      state, profile_a, profile_a, true, true);
  EXPECT(gen_a == 1);
  EXPECT(state.mode == zan::WinJumpListOwnerMode::kRegular);
  EXPECT(zan::CanCommitSharedJumpListGeneration(gen_a, state.generation));
  EXPECT(zan::TryClaimSharedJumpListUpdate(state, profile_b, profile_a, true,
                                           true) == 0);

  // Foreground Host A activates with Profile B (no history change in B):
  // generation advances, B immediately refreshes, and A's late COM task is
  // rejected.
  const zan::WinJumpListOwnerTransition to_b = zan::AdvanceWinJumpListOwner(
      state, kHostA, /*is_host_activation=*/true, profile_b, true, true);
  EXPECT(to_b.changed);
  EXPECT(to_b.should_refresh_new_owner);
  EXPECT(!to_b.should_clear_shared_jumplist);
  EXPECT(to_b.generation == 2);
  EXPECT(!zan::CanCommitSharedJumpListGeneration(gen_a, state.generation));
  EXPECT(zan::CanCommitSharedJumpListGeneration(to_b.generation,
                                                state.generation));
  EXPECT(zan::TryClaimSharedJumpListUpdate(state, profile_b, profile_a, true,
                                           true) == 2);
  EXPECT(zan::TryClaimSharedJumpListUpdate(state, profile_a, profile_a, true,
                                           true) == 0);

  // Re-activating B on Host A is a no-op.
  const zan::WinJumpListOwnerTransition repeat_b = zan::AdvanceWinJumpListOwner(
      state, kHostA, /*is_host_activation=*/true, profile_b, true, true);
  EXPECT(!repeat_b.changed);
  EXPECT(repeat_b.generation == 2);

  // CRITICAL P1: After B completes commit at gen 2, A's deferred refresh that
  // captured gen 1 arrives -> MUST be rejected (never borrows B's gen 2 to
  // delete B's Jump List), while B's own gen 2 refresh is allowed.
  EXPECT(!zan::ShouldRunDeferredJumpListRefresh(gen_a, state.generation, state,
                                                profile_a));
  EXPECT(!zan::ShouldRunDeferredJumpListRefresh(state.generation,
                                                state.generation, state,
                                                profile_a));
  EXPECT(zan::ShouldRunDeferredJumpListRefresh(to_b.generation,
                                               state.generation, state,
                                               profile_b));
}

void TestGuestClearLocksOutLastUsedReclaim() {
  const std::wstring profile_a =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Default";
  constexpr uintptr_t kHostA = 0x1001;
  constexpr uintptr_t kHostGuest = 0x2002;

  zan::WinJumpListOwnerState state;
  const uint64_t gen_a = zan::TryClaimSharedJumpListUpdate(
      state, profile_a, profile_a, true, true);
  EXPECT(gen_a == 1);

  // Switching foreground to Guest clears the shared Jump List and enters
  // kClearedByNonRegular.
  const zan::WinJumpListOwnerTransition to_guest = zan::AdvanceWinJumpListOwner(
      state, kHostGuest, /*is_host_activation=*/true, L"", true, false);
  EXPECT(to_guest.changed);
  EXPECT(!to_guest.should_refresh_new_owner);
  EXPECT(to_guest.should_clear_shared_jumplist);
  EXPECT(state.mode == zan::WinJumpListOwnerMode::kClearedByNonRegular);
  EXPECT(!zan::CanCommitSharedJumpListGeneration(gen_a, state.generation));

  // CRITICAL P1: Even though ProfileManager exists and profile_a matches
  // last-used, background updates from profile_a MUST be rejected while in
  // kClearedByNonRegular so Guest clear cannot be overwritten.
  EXPECT(zan::TryClaimSharedJumpListUpdate(state, profile_a, profile_a, true,
                                           true) == 0);
  EXPECT(state.mode == zan::WinJumpListOwnerMode::kClearedByNonRegular);
  EXPECT(zan::CanCommitSharedJumpListGeneration(to_guest.generation,
                                                state.generation));

  // Missing ProfileManager at activation entry also fails closed.
  const zan::WinJumpListOwnerTransition no_pm = zan::AdvanceWinJumpListOwner(
      state, kHostA, /*is_host_activation=*/true, profile_a, false, true);
  EXPECT(!no_pm.changed);
  EXPECT(state.mode == zan::WinJumpListOwnerMode::kClearedByNonRegular);

  // Only a genuine foreground activation of a regular profile with a valid
  // ProfileManager unlocks regular ownership again.
  const zan::WinJumpListOwnerTransition back_to_a =
      zan::AdvanceWinJumpListOwner(state, kHostA, /*is_host_activation=*/true,
                                   profile_a, true, true);
  EXPECT(back_to_a.changed);
  EXPECT(back_to_a.should_refresh_new_owner);
  EXPECT(!back_to_a.should_clear_shared_jumplist);
  EXPECT(state.mode == zan::WinJumpListOwnerMode::kRegular);
  EXPECT(zan::TryClaimSharedJumpListUpdate(state, profile_a, profile_a, true,
                                           true) == back_to_a.generation);
}

void TestBackgroundHostGroupSwitchCannotStealOwnership() {
  const std::wstring profile_a =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Default";
  const std::wstring profile_b =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Profile 1";
  const std::wstring profile_c =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Profile 2";
  constexpr uintptr_t kHostA = 0x1001;
  constexpr uintptr_t kHostB = 0x2002;

  zan::WinJumpListOwnerState state;

  // Foreground is Host A showing Profile A.
  const zan::WinJumpListOwnerTransition fg_a = zan::AdvanceWinJumpListOwner(
      state, kHostA, /*is_host_activation=*/true, profile_a, true, true);
  EXPECT(fg_a.changed);
  EXPECT(fg_a.should_refresh_new_owner);
  EXPECT(state.active_host_token == kHostA);

  // Background Host B switches/closes a member (Route D group switch): MUST be
  // ignored and must NOT steal Jump List ownership or invalidate Host A's gen.
  const zan::WinJumpListOwnerTransition bg_b = zan::AdvanceWinJumpListOwner(
      state, kHostB, /*is_host_activation=*/false, profile_b, true, true);
  EXPECT(!bg_b.changed);
  EXPECT(!bg_b.should_refresh_new_owner);
  EXPECT(!bg_b.should_clear_shared_jumplist);
  EXPECT(bg_b.generation == fg_a.generation);
  EXPECT(state.active_profile_path == profile_a);
  EXPECT(state.active_host_token == kHostA);

  // Foreground Host A switching its own Route D group to Profile C IS adopted.
  const zan::WinJumpListOwnerTransition fg_a_to_c =
      zan::AdvanceWinJumpListOwner(state, kHostA, /*is_host_activation=*/false,
                                   profile_c, true, true);
  EXPECT(fg_a_to_c.changed);
  EXPECT(fg_a_to_c.should_refresh_new_owner);
  EXPECT(state.active_profile_path == profile_c);

  // Bringing Host B to foreground updates active_host_token and switches owner.
  const zan::WinJumpListOwnerTransition fg_b = zan::AdvanceWinJumpListOwner(
      state, kHostB, /*is_host_activation=*/true, profile_b, true, true);
  EXPECT(fg_b.changed);
  EXPECT(fg_b.should_refresh_new_owner);
  EXPECT(state.active_host_token == kHostB);
  EXPECT(state.active_profile_path == profile_b);
}

void TestExecutableAndTaskResolution() {
  const std::wstring installed_exe =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\app-0.5.14\\chrome.exe";
  const std::wstring expected_launcher =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\ZanLauncher.exe";
  const std::wstring expected_ico =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\zan.ico";

  EXPECT(zan::ResolveWinJumpListExecutablePath(installed_exe, true) ==
         expected_launcher);
  EXPECT(zan::ResolveWinJumpListExecutablePath(installed_exe, false) ==
         installed_exe);

  const auto tasks = zan::BuildWinJumpListTasks(
      installed_exe, true, zan::WinJumpListIncognitoPolicy::kEnabled,
      zan::WinJumpListIncognitoKind::kStandard);
  EXPECT(tasks.size() == 3);
  EXPECT(tasks[0].kind == zan::WinJumpListTaskKind::kNewTab);
  EXPECT(tasks[0].cli_switch == "zan-new-tab");
  EXPECT(tasks[0].icon.path == expected_ico && tasks[0].icon.index == 0);
  EXPECT(tasks[1].kind == zan::WinJumpListTaskKind::kNewWindow);
  EXPECT(tasks[1].cli_switch == "new-window");
  EXPECT(tasks[2].kind == zan::WinJumpListTaskKind::kNewIncognitoWindow);
  EXPECT(tasks[2].cli_switch == "incognito");
  EXPECT(tasks[2].icon.path == installed_exe && tasks[2].icon.index == 2);

  const auto disabled = zan::BuildWinJumpListTasks(
      installed_exe, false, zan::WinJumpListIncognitoPolicy::kDisabled,
      zan::WinJumpListIncognitoKind::kNone);
  EXPECT(disabled.size() == 2);
  EXPECT(disabled[0].icon.path == installed_exe && disabled[0].icon.index == 0);

  const auto forced_ent = zan::BuildWinJumpListTasks(
      installed_exe, true, zan::WinJumpListIncognitoPolicy::kForced,
      zan::WinJumpListIncognitoKind::kEnterprise);
  EXPECT(forced_ent.size() == 1);
  EXPECT(forced_ent[0].kind == zan::WinJumpListTaskKind::kNewIsolatedWindow);
  EXPECT(forced_ent[0].icon.index == 5);
}

void TestNewTabSwitchAndDispatch() {
  EXPECT(zan::IsZanNewTabSwitchArg("--zan-new-tab"));
  EXPECT(zan::IsZanNewTabSwitchArg("/ZAN-NEW-TAB"));
  EXPECT(!zan::IsZanNewTabSwitchArg("--new-window"));
  EXPECT(zan::HasZanNewTabSwitchInArgs({"--profile-directory=Default",
                                        "--zan-new-tab"}));
  EXPECT(!zan::HasZanNewTabSwitchInArgs({"--", "--zan-new-tab"}));
  EXPECT(!zan::HasZanNewTabSwitchInArgs({"--single-argument", "--zan-new-tab"}));

  EXPECT(zan::PlanWinNewTabLaunch(true, false, false, true, false) ==
         zan::WinNewTabLaunchAction::kReuseExistingWindow);
  EXPECT(zan::PlanWinNewTabLaunch(true, true, false, true, false) ==
         zan::WinNewTabLaunchAction::kNormalStartup);
  EXPECT(zan::PlanWinNewTabLaunch(true, false, false, true, true) ==
         zan::WinNewTabLaunchAction::kNormalStartup);

  // Host self or aligned Route D member accepted by shell -> dispatched.
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(true, true, true, true) ==
         zan::WinJumpListNewTabStep::kDispatchedToShell);
  // Both alive + aligned + shell declined -> fallback AddTabAt.
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(true, true, true, false) ==
         zan::WinJumpListNewTabStep::kFallbackAddTab);
  // CRITICAL P1: Alignment failed (e.g. ShowProfile rejected / profile
  // deleting) -> MUST abort, NEVER AddTabAt on hidden member.
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(true, true, false, false) ==
         zan::WinJumpListNewTabStep::kAbort);
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(true, true, false, true) ==
         zan::WinJumpListNewTabStep::kAbort);
  // Host destroyed across Show() even if member still alive -> MUST abort.
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(false, true, true, false) ==
         zan::WinJumpListNewTabStep::kAbort);
  // Target destroyed across Show() -> MUST abort.
  EXPECT(zan::ResolveWinJumpListNewTabDispatch(true, false, true, false) ==
         zan::WinJumpListNewTabStep::kAbort);
}

void TestForcedRebuildSurvivesFirstTabCloseAndRejectsStaleDeferredA() {
  const std::wstring profile_a =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Default";
  const std::wstring profile_b =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\User Data\\Profile 1";
  const std::wstring exe =
      L"C:\\Users\\alice\\AppData\\Local\\Zan\\app-0.5.14\\chrome.exe";
  constexpr uintptr_t kHostA = 0x1001;

  struct FakeTaskbarJumpList {
    std::vector<std::string> ops;
    std::wstring owner_profile;
    std::vector<zan::WinJumpListTaskSpec> tasks;
    std::vector<std::string> recently_closed;

    void Clear(uint64_t gen, uint64_t cur_gen) {
      if (!zan::CanCommitSharedJumpListGeneration(gen, cur_gen)) return;
      ops.push_back("clear:" + std::to_string(gen));
      owner_profile.clear();
      tasks.clear();
      recently_closed.clear();
    }

    void Commit(uint64_t gen, uint64_t cur_gen, std::wstring owner,
                std::vector<zan::WinJumpListTaskSpec> t,
                std::vector<std::string> rc) {
      if (!zan::CanCommitSharedJumpListGeneration(gen, cur_gen)) return;
      ops.push_back("commit:" + std::to_string(gen));
      owner_profile = std::move(owner);
      tasks = std::move(t);
      recently_closed = std::move(rc);
    }
  };

  zan::WinJumpListOwnerState state;
  FakeTaskbarJumpList taskbar;

  // Profile A claims gen 1 and commits.
  const uint64_t gen_a =
      zan::TryClaimSharedJumpListUpdate(state, profile_a, profile_a, true, true);
  EXPECT(gen_a == 1);
  taskbar.Commit(
      gen_a, state.generation, profile_a,
      zan::BuildWinJumpListTasks(exe, true,
                                 zan::WinJumpListIncognitoPolicy::kEnabled,
                                 zan::WinJumpListIncognitoKind::kStandard),
      {"https://a.example/"});
  const uint64_t a_deferred_gen = gen_a;

  // Switch foreground to Profile B -> single clear at gen 2, B enters forced
  // rebuild (active_refresh_gen == 2) before favicon commit finishes.
  const zan::WinJumpListOwnerTransition to_b = zan::AdvanceWinJumpListOwner(
      state, kHostA, /*is_host_activation=*/true, profile_b, true, true);
  EXPECT(to_b.changed && to_b.should_refresh_new_owner && to_b.generation == 2);
  taskbar.Clear(to_b.generation, state.generation);
  EXPECT(taskbar.tasks.empty());

  // Scenario 1: While B's forced rebuild is in flight, first tab close arrives
  // with updates_to_skip > 0, !has_tab_closed (SyncWithHistory), unchanged
  // TopSites history, and NO further events. ProcessNotifications MUST bypass
  // early-returns when ShouldContinueForcedJumpListRebuild is true and commit
  // B's full Jump List (Tasks + Recently closed).
  const uint64_t b_active_refresh_gen = to_b.generation;
  int updates_to_skip = 1;
  bool has_tab_closed = false;
  bool sync_with_history_called = false;
  const bool force_b = zan::ShouldContinueForcedJumpListRebuild(
      b_active_refresh_gen, state.generation);
  EXPECT(force_b);
  if (updates_to_skip > 0 && !force_b) {
    --updates_to_skip;
  } else {
    if (!has_tab_closed) {
      has_tab_closed = true;
      sync_with_history_called = true;
      // Must NOT early-return here when force_b is true.
    }
    const uint64_t claim_b = zan::TryClaimSharedJumpListUpdate(
        state, profile_b, profile_a, true, true);
    EXPECT(claim_b == 2);
    taskbar.Commit(
        claim_b, state.generation, profile_b,
        zan::BuildWinJumpListTasks(exe, true,
                                   zan::WinJumpListIncognitoPolicy::kEnabled,
                                   zan::WinJumpListIncognitoKind::kStandard),
        {"https://b-closed.example/"});
  }
  EXPECT(sync_with_history_called);
  EXPECT(taskbar.owner_profile == profile_b);
  EXPECT(taskbar.tasks.size() == 3);
  EXPECT(taskbar.tasks[0].kind == zan::WinJumpListTaskKind::kNewTab);
  EXPECT(taskbar.recently_closed.size() == 1 &&
         taskbar.recently_closed[0] == "https://b-closed.example/");

  // Scenario 2: After B commits, stale deferred refresh from A (captured at
  // gen 1) arrives -> rejected, MUST NOT clear or overwrite B.
  if (zan::ShouldRunDeferredJumpListRefresh(a_deferred_gen, state.generation,
                                            state, profile_a)) {
    taskbar.Clear(state.generation, state.generation);
  }
  EXPECT(taskbar.ops.size() == 3);
  EXPECT(taskbar.ops[0] == "commit:1");
  EXPECT(taskbar.ops[1] == "clear:2");
  EXPECT(taskbar.ops[2] == "commit:2");
  EXPECT(taskbar.owner_profile == profile_b);
  EXPECT(taskbar.tasks.size() == 3);
  EXPECT(taskbar.recently_closed.size() == 1 &&
         taskbar.recently_closed[0] == "https://b-closed.example/");
}

}  // namespace

int main() {
  TestAppIdAndUserDataDirIsolation();
  TestSingleProfileGuardAndFailClosed();
  TestSharedOwnerSwitchingAndLateCommitRejection();
  TestGuestClearLocksOutLastUsedReclaim();
  TestBackgroundHostGroupSwitchCannotStealOwnership();
  TestExecutableAndTaskResolution();
  TestNewTabSwitchAndDispatch();
  TestForcedRebuildSurvivesFirstTabCloseAndRejectsStaleDeferredA();

  if (g_failures != 0) {
    std::cerr << "win_jumplist_policy_test: " << g_failures << " failure(s)\n";
    return EXIT_FAILURE;
  }
  std::cout << "win_jumplist_policy_test: OK\n";
  return EXIT_SUCCESS;
}
