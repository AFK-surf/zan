#include "chrome/browser/ui/zan/zan_standalone_web_contents_policy.h"

#include <cassert>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>

namespace {

void TestExternalSchemeAllowlist() {
  // Custom app & system schemes allowed.
  assert(zan::IsAllowedStandaloneExternalScheme("monoid"));
  assert(zan::IsAllowedStandaloneExternalScheme("MONOID"));
  assert(zan::IsAllowedStandaloneExternalScheme("mailto"));
  assert(zan::IsAllowedStandaloneExternalScheme("slack"));
  assert(zan::IsAllowedStandaloneExternalScheme("tel"));
  assert(zan::IsAllowedStandaloneExternalScheme("zoommtg"));
  assert(zan::IsAllowedStandaloneExternalScheme("custom+scheme"));
  assert(zan::IsAllowedStandaloneExternalScheme("my-app.v2"));
  assert(zan::IsAllowedStandaloneExternalScheme("x"));

  // Web, internal, and dangerous schemes rejected (case-insensitive).
  for (const char* blocked : {
           "http",
           "https",
           "HTTP",
           "HTTPS",
           "javascript",
           "JavaScript",
           "data",
           "blob",
           "file",
           "filesystem",
           "about",
           "chrome",
           "chrome-extension",
           "chrome-untrusted",
           "chrome-search",
           "devtools",
           "view-source",
           "ftp",
           "ws",
           "wss",
       }) {
    assert(!zan::IsAllowedStandaloneExternalScheme(blocked));
    assert(!zan::ShouldLaunchStandaloneExternalProtocol(blocked, true));
  }

  // Empty, invalid RFC 3986 syntax, and overlong schemes rejected.
  for (const char* invalid : {
           "",
           "1abc",
           "+abc",
           "-abc",
           ".abc",
           "monoid:",
           "monoid://",
           "monoid open",
           "monoid_app",
           "monoid/path",
           "monoid\n",
       }) {
    assert(!zan::IsValidExternalSchemeSyntax(invalid));
    assert(!zan::IsAllowedStandaloneExternalScheme(invalid));
    assert(!zan::ShouldLaunchStandaloneExternalProtocol(invalid, true));
  }

  const std::string max_len(zan::kStandaloneMaxExternalSchemeLength, 'a');
  assert(zan::IsAllowedStandaloneExternalScheme(max_len));
  const std::string too_long(zan::kStandaloneMaxExternalSchemeLength + 1, 'a');
  assert(!zan::IsAllowedStandaloneExternalScheme(too_long));
}

void TestUserGestureGate() {
  assert(zan::ShouldLaunchStandaloneExternalProtocol("monoid", true));
  assert(!zan::ShouldLaunchStandaloneExternalProtocol("monoid", false));
  assert(zan::ShouldLaunchStandaloneExternalProtocol("mailto", true));
  assert(!zan::ShouldLaunchStandaloneExternalProtocol("mailto", false));
  assert(!zan::ShouldLaunchStandaloneExternalProtocol("https", true));
  assert(!zan::ShouldLaunchStandaloneExternalProtocol("javascript", true));
}

void TestModalDialogSizingAndPositioning() {
  // Normal content area inside a Little Zan window (41 DIP top bar + 8 DIP inset).
  const zan::StandaloneModalRect host{0, 0, 1080, 760};
  const zan::StandaloneModalRect content{8, 41, 1064, 711};

  const zan::StandaloneModalSize max_sz =
      zan::ComputeStandaloneModalMaxSize(content);
  assert(max_sz.width ==
         1064 - 2 * zan::kStandaloneModalHorizontalMarginDip);
  assert(max_sz.height == 711 - zan::kStandaloneModalBottomMarginDip);

  // Centered horizontally over content, aligned to content top edge.
  const zan::StandaloneModalPoint pos =
      zan::ComputeStandaloneModalPosition(host, content, {440, 220});
  assert(pos.x == 8 + (1064 - 440) / 2);
  assert(pos.y == 41);

  // Dialog wider/taller than host clamps cleanly to host origin without
  // overflowing left/top edges.
  const zan::StandaloneModalPoint wide_pos =
      zan::ComputeStandaloneModalPosition(host, content, {1200, 900});
  assert(wide_pos.x == 0);
  assert(wide_pos.y == 0);

  // Tall dialog within host height clamps bottom inside host.
  const zan::StandaloneModalPoint tall_pos =
      zan::ComputeStandaloneModalPosition(host, content, {400, 740});
  assert(tall_pos.x == 8 + (1064 - 400) / 2);
  assert(tall_pos.y == 20);  // 760 - 740 = 20

  // Offset Peek card inside a larger browser content widget.
  const zan::StandaloneModalRect peek_host{0, 0, 1400, 900};
  const zan::StandaloneModalRect peek_card{140, 60, 1120, 780};
  const zan::StandaloneModalPoint peek_pos =
      zan::ComputeStandaloneModalPosition(peek_host, peek_card, {480, 200});
  assert(peek_pos.x == 140 + (1120 - 480) / 2);
  assert(peek_pos.y == 60);

  // Tiny / degenerate content bounds never produce negative dimensions.
  const zan::StandaloneModalSize tiny_max =
      zan::ComputeStandaloneModalMaxSize({0, 0, 20, 10});
  assert(tiny_max.width == 20);
  assert(tiny_max.height == 10);

  const zan::StandaloneModalSize zero_max =
      zan::ComputeStandaloneModalMaxSize({0, 0, -5, -10});
  assert(zero_max.width == 0);
  assert(zero_max.height == 0);
}

void TestPermissionRequestManagerResetPolicy() {
  // Idle Promote on a live WebContents where this host created the manager.
  assert(zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/true, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // Queued permission request not yet dequeued: must NOT remove UserData.
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/true, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/true));

  // Active permission request in progress: must NOT remove UserData.
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/true, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/true,
      /*has_pending_requests=*/false));

  // Destroy / close / re-attach path (for_promote == false): must NOT remove.
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/true, /*for_promote=*/false,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // Manager already existed before Attach (created_by_host == false).
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/false, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // WebContents already being destroyed: let WebContentsDestroyed clean up.
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/true, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/true, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));
}

void TestPermissionRequestManagerOwnershipStateMachine() {
  // 1. Attach(A, exists=false) -> re-Attach(A, exists=true) -> idle Promote(A)
  // preserves ownership and removes exactly once.
  bool owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/false,
      /*manager_already_exists=*/false);
  assert(owned);
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/true, /*previously_owned_by_host=*/owned,
      /*manager_already_exists=*/true);
  assert(owned);
  assert(zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/owned, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // 2. External manager on A: Attach(A, exists=true) -> re-Attach(A) ->
  // idle Promote(A) keeps owned=false and never removes it.
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/false,
      /*manager_already_exists=*/true);
  assert(!owned);
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/true, /*previously_owned_by_host=*/owned,
      /*manager_already_exists=*/true);
  assert(!owned);
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/owned, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // 3. Switch to another WebContents B that already has an external manager:
  // Attach(A, owned=true) -> Attach(B, exists=true) -> owned=false.
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/false,
      /*manager_already_exists=*/false);
  assert(owned);
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/owned,
      /*manager_already_exists=*/true);
  assert(!owned);
  assert(!zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/owned, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));

  // 4. Switch to fresh WebContents B without a manager:
  // Attach(A) -> Attach(B, exists=false) -> idle Promote(B) -> owned=true.
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/false,
      /*manager_already_exists=*/false);
  assert(owned);
  owned = zan::ResolveStandalonePermissionManagerOwnershipOnAttach(
      /*same_web_contents=*/false, /*previously_owned_by_host=*/owned,
      /*manager_already_exists=*/false);
  assert(owned);
  assert(zan::ShouldResetStandalonePermissionRequestManagerOnDetach(
      /*created_by_host=*/owned, /*for_promote=*/true,
      /*web_contents_being_destroyed=*/false, /*request_in_progress=*/false,
      /*has_pending_requests=*/false));
}

void TestDownloadObservationAndAutoClosePolicy() {
  // Only observe non-transient, non-SavePackage downloads belonging to this
  // standalone WebContents while auto-close is armed.
  assert(zan::ShouldObserveStandaloneDownloadItem(
      /*download_auto_close_armed=*/true, /*web_contents_matches=*/true,
      /*is_transient=*/false, /*is_save_package_download=*/false));
  assert(!zan::ShouldObserveStandaloneDownloadItem(
      /*download_auto_close_armed=*/false, /*web_contents_matches=*/true,
      /*is_transient=*/false, /*is_save_package_download=*/false));
  assert(!zan::ShouldObserveStandaloneDownloadItem(
      /*download_auto_close_armed=*/true, /*web_contents_matches=*/false,
      /*is_transient=*/false, /*is_save_package_download=*/false));
  assert(!zan::ShouldObserveStandaloneDownloadItem(
      /*download_auto_close_armed=*/true, /*web_contents_matches=*/true,
      /*is_transient=*/true, /*is_save_package_download=*/false));
  assert(!zan::ShouldObserveStandaloneDownloadItem(
      /*download_auto_close_armed=*/true, /*web_contents_matches=*/true,
      /*is_transient=*/false, /*is_save_package_download=*/true));

  // Only the active primary main-frame cross-document navigation finishing as
  // an uncommitted download may arm auto-close.
  assert(zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/false,
      /*navigation_id_matches=*/true, /*is_download=*/true,
      /*has_committed=*/false));
  assert(!zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/false, /*is_same_document=*/false,
      /*navigation_id_matches=*/true, /*is_download=*/true,
      /*has_committed=*/false));
  assert(!zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/true,
      /*navigation_id_matches=*/true, /*is_download=*/true,
      /*has_committed=*/false));
  assert(!zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/false,
      /*navigation_id_matches=*/false, /*is_download=*/true,
      /*has_committed=*/false));
  assert(!zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/false,
      /*navigation_id_matches=*/true, /*is_download=*/false,
      /*has_committed=*/false));
  assert(!zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/false,
      /*navigation_id_matches=*/true, /*is_download=*/true,
      /*has_committed=*/true));

  auto base_state = []() {
    zan::StandaloneDownloadAutoCloseState s;
    s.download_auto_close_armed = true;
    s.web_contents_matches = true;
    s.detaching = false;
    s.close_scheduled = false;
    s.is_initial_navigation = true;
    s.is_save_package_download = false;
    s.is_transient = false;
    s.is_modal_dialog_active = false;
    s.target_path_determined = false;
    s.is_cancelled = false;
    s.is_blocked_with_notification = false;
    s.expected_navigation_generation = 1;
    s.current_navigation_generation = 1;
    return s;
  };

  // Waiting for Save As / target path determination: must NOT close yet.
  assert(!zan::ShouldAutoCloseStandaloneOnDownload(base_state()));

  // Silent FILE_BLOCKED (target path empty, not cancelled, no notification):
  // must NOT close.
  {
    auto s = base_state();
    s.is_blocked_with_notification = false;
    assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
  }

  // Three Chromium DownloadUIController decision points that close an empty
  // standalone window: target path determined, cancelled, or non-silently
  // FILE_BLOCKED.
  {
    auto s = base_state();
    s.target_path_determined = true;
    assert(zan::ShouldAutoCloseStandaloneOnDownload(s));
  }
  {
    auto s = base_state();
    s.is_cancelled = true;
    assert(zan::ShouldAutoCloseStandaloneOnDownload(s));
  }
  {
    auto s = base_state();
    s.is_blocked_with_notification = true;
    assert(zan::ShouldAutoCloseStandaloneOnDownload(s));
  }

  // Every guard independently blocks auto-close across all three decision
  // points.
  for (int trigger = 0; trigger < 3; ++trigger) {
    auto ready = [&]() {
      auto s = base_state();
      if (trigger == 0) {
        s.target_path_determined = true;
      } else if (trigger == 1) {
        s.is_cancelled = true;
      } else {
        s.is_blocked_with_notification = true;
      }
      return s;
    };

    // Already committed a real page: clicking a download link must keep window.
    {
      auto s = ready();
      s.is_initial_navigation = false;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // SavePackage download: must not close.
    {
      auto s = ready();
      s.is_save_package_download = true;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Transient download: must not close.
    {
      auto s = ready();
      s.is_transient = true;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Modal dialog open on the standalone WebContents: must not close.
    {
      auto s = ready();
      s.is_modal_dialog_active = true;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Download belongs to another WebContents: ignore.
    {
      auto s = ready();
      s.web_contents_matches = false;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Close already scheduled: deduplicate.
    {
      auto s = ready();
      s.close_scheduled = true;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Detaching / promoting into Browser TabStripModel: must not close.
    {
      auto s = ready();
      s.detaching = true;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Stale navigation generation (new primary main-frame navigation started):
    // must not close even while IsInitialNavigation() is still true.
    {
      auto s = ready();
      s.current_navigation_generation = s.expected_navigation_generation + 1;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
    // Auto-close not armed by an active primary main-frame download navigation:
    // must not close.
    {
      auto s = ready();
      s.download_auto_close_armed = false;
      assert(!zan::ShouldAutoCloseStandaloneOnDownload(s));
    }
  }

  // Navigation invalidation predicate: only primary main-frame cross-document
  // navigations invalidate pending auto-close.
  assert(zan::ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/false));
  assert(!zan::ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
      /*is_in_primary_main_frame=*/true, /*is_same_document=*/true));
  assert(!zan::ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
      /*is_in_primary_main_frame=*/false, /*is_same_document=*/false));
  assert(!zan::ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
      /*is_in_primary_main_frame=*/false, /*is_same_document=*/true));
}

void TestDownloadAutoCloseNavigationGenerationStateMachine() {
  // Simulates ZanStandaloneWebContentsHost's navigation ID arming + generation
  // + observation + queued async close lifecycle to verify R2 & R3 P1 races,
  // Peek same-WebContents re-Attach reuse, and HTTP redirect / subframe /
  // same-document control cases.
  struct SimHost {
    std::optional<int64_t> active_nav_id;
    bool download_auto_close_armed = false;
    uint64_t nav_generation = 0;
    bool observing_download = false;
    bool close_scheduled = false;
    bool is_initial_navigation = true;
    int close_calls = 0;
    std::deque<std::function<void()>> queued_tasks;

    void InvalidatePending() {
      queued_tasks.clear();
      close_scheduled = false;
      observing_download = false;
    }

    void OnDidStartNavigation(int64_t nav_id,
                              bool primary_main_frame,
                              bool same_document) {
      if (zan::ShouldInvalidateStandaloneDownloadAutoCloseOnNavigation(
              primary_main_frame, same_document)) {
        active_nav_id = nav_id;
        download_auto_close_armed = false;
        ++nav_generation;
        InvalidatePending();
      }
    }

    void OnDidFinishNavigation(int64_t nav_id,
                               bool primary_main_frame,
                               bool same_document,
                               bool is_download,
                               bool has_committed) {
      if (!primary_main_frame || same_document) {
        return;
      }
      const bool id_matches =
          active_nav_id.has_value() && nav_id == *active_nav_id;
      if (!id_matches) {
        return;
      }
      download_auto_close_armed =
          zan::ShouldArmStandaloneDownloadAutoCloseOnNavigationFinish(
              primary_main_frame, same_document, id_matches, is_download,
              has_committed);
    }

    void OnReattachSameWebContents() {
      active_nav_id.reset();
      download_auto_close_armed = false;
      ++nav_generation;
      InvalidatePending();
    }

    void OnDownloadCreated(bool target_path_determined, bool cancelled) {
      if (!zan::ShouldObserveStandaloneDownloadItem(
              download_auto_close_armed, /*web_contents_matches=*/true,
              /*is_transient=*/false, /*is_save_package_download=*/false)) {
        return;
      }
      observing_download = true;
      MaybeAutoClose(target_path_determined, cancelled);
    }

    void OnDownloadUpdated(bool target_path_determined, bool cancelled) {
      if (!observing_download) {
        return;
      }
      MaybeAutoClose(target_path_determined, cancelled);
    }

    void MaybeAutoClose(bool target_path_determined, bool cancelled) {
      const uint64_t expected_gen = nav_generation;
      const zan::StandaloneDownloadAutoCloseState state{
          .download_auto_close_armed = download_auto_close_armed,
          .web_contents_matches = true,
          .detaching = false,
          .close_scheduled = close_scheduled,
          .is_initial_navigation = is_initial_navigation,
          .is_save_package_download = false,
          .is_transient = false,
          .is_modal_dialog_active = false,
          .target_path_determined = target_path_determined,
          .is_cancelled = cancelled,
          .is_blocked_with_notification = false,
          .expected_navigation_generation = expected_gen,
          .current_navigation_generation = nav_generation,
      };
      if (!zan::ShouldAutoCloseStandaloneOnDownload(state)) {
        return;
      }
      close_scheduled = true;
      observing_download = false;
      queued_tasks.push_back([this, expected_gen]() {
        if (!download_auto_close_armed || expected_gen != nav_generation ||
            !is_initial_navigation) {
          close_scheduled = false;
          return;
        }
        ++close_calls;
      });
    }

    void RunTasks() {
      while (!queued_tasks.empty()) {
        auto fn = std::move(queued_tasks.front());
        queued_tasks.pop_front();
        fn();
      }
    }
  };

  // Race 1 (R2): Download A created (waiting for target path / Save As) -> user
  // starts new primary main-frame navigation B (still uncommitted, so
  // IsInitialNavigation() remains true) -> A updates with target path or
  // cancellation -> must close 0 times.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/1, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/1, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    h.OnDownloadCreated(/*target_path_determined=*/false, /*cancelled=*/false);
    assert(h.observing_download);
    h.OnDidStartNavigation(/*nav_id=*/2, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    assert(!h.observing_download && !h.download_auto_close_armed);
    h.OnDownloadUpdated(/*target_path_determined=*/true, /*cancelled=*/false);
    h.OnDownloadUpdated(/*target_path_determined=*/false, /*cancelled=*/true);
    h.RunTasks();
    assert(h.close_calls == 0);
  }

  // Race 2 (R2): Download A determines target path and enqueues PostTask -> new
  // primary main-frame navigation B starts before the queued task runs (still
  // uncommitted, IsInitialNavigation() == true) -> task runs -> closes 0 times.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/1, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/1, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    h.OnDownloadCreated(/*target_path_determined=*/true, /*cancelled=*/false);
    assert(h.close_scheduled && h.queued_tasks.size() == 1);
    h.OnDidStartNavigation(/*nav_id=*/2, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    assert(!h.close_scheduled && !h.download_auto_close_armed &&
           h.queued_tasks.empty());
    h.RunTasks();
    assert(h.close_calls == 0);
  }

  // Race 3a (R3): DidStartNavigation(A) -> DidFinishNavigation(A, download) ->
  // DidStartNavigation(B, uncommitted) -> late cross-thread OnDownloadCreated(A)
  // (immediate path, deferred path update, or cancel) -> must close 0 times.
  for (int mode = 0; mode < 3; ++mode) {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/10, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/10, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    assert(h.download_auto_close_armed);
    h.OnDidStartNavigation(/*nav_id=*/11, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    assert(!h.download_auto_close_armed);
    if (mode == 0) {
      h.OnDownloadCreated(/*target_path_determined=*/true, /*cancelled=*/false);
    } else if (mode == 1) {
      h.OnDownloadCreated(/*target_path_determined=*/false,
                          /*cancelled=*/false);
      h.OnDownloadUpdated(/*target_path_determined=*/true, /*cancelled=*/false);
    } else {
      h.OnDownloadCreated(/*target_path_determined=*/false, /*cancelled=*/true);
    }
    h.RunTasks();
    assert(!h.observing_download && h.close_calls == 0);
  }

  // Race 3a-Peek (R3): Peek reuses same WebContents via fast-path Attach()
  // after DidFinishNavigation(A, download) and before late OnDownloadCreated(A)
  // -> must close 0 times.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/20, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/20, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    assert(h.download_auto_close_armed);
    h.OnReattachSameWebContents();
    assert(!h.download_auto_close_armed && !h.active_nav_id.has_value());
    h.OnDownloadCreated(/*target_path_determined=*/true, /*cancelled=*/false);
    h.RunTasks();
    assert(!h.observing_download && h.close_calls == 0);
  }

  // Race 3b (R3): DidStartNavigation(A) -> DidStartNavigation(B) ->
  // DidFinishNavigation(A, is_download=true) with mismatched nav_id ->
  // must NOT arm and late OnDownloadCreated(A) closes 0 times.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/30, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidStartNavigation(/*nav_id=*/31, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/30, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    assert(!h.download_auto_close_armed);
    h.OnDownloadCreated(/*target_path_determined=*/true, /*cancelled=*/false);
    h.RunTasks();
    assert(!h.observing_download && h.close_calls == 0);
  }

  // Peek reuse path (R2): same-WebContents Attach() fast-path invalidates prior
  // download observations and queued close tasks -> closes 0 times.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/40, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/40, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    h.OnDownloadCreated(/*target_path_determined=*/true, /*cancelled=*/false);
    assert(h.close_scheduled && h.queued_tasks.size() == 1);
    h.OnReattachSameWebContents();
    assert(!h.observing_download && !h.close_scheduled &&
           !h.download_auto_close_armed && h.queued_tasks.empty());
    h.RunTasks();
    assert(h.close_calls == 0);
  }

  // Control: normal direct download (DidStartNavigation(A) ->
  // DidFinishNavigation(A, is_download=true, has_committed=false) ->
  // OnDownloadCreated(A) -> OnDownloadUpdated target path), with HTTP redirect
  // (no DidStartNavigation) and subframe / same-document navigations ->
  // still closes once.
  {
    SimHost h;
    h.OnDidStartNavigation(/*nav_id=*/50, /*primary_main_frame=*/true,
                           /*same_document=*/false);
    const uint64_t gen_after_start = h.nav_generation;
    // Subframe and same-document navigations before and after finish must not
    // disturb active_nav_id, armed state, or generation.
    h.OnDidStartNavigation(/*nav_id=*/51, /*primary_main_frame=*/false,
                           /*same_document=*/false);
    h.OnDidFinishNavigation(/*nav_id=*/51, /*primary_main_frame=*/false,
                            /*same_document=*/false, /*is_download=*/false,
                            /*has_committed=*/true);
    h.OnDidFinishNavigation(/*nav_id=*/50, /*primary_main_frame=*/true,
                            /*same_document=*/false, /*is_download=*/true,
                            /*has_committed=*/false);
    assert(h.download_auto_close_armed && h.nav_generation == gen_after_start);
    h.OnDownloadCreated(/*target_path_determined=*/false, /*cancelled=*/false);
    h.OnDidStartNavigation(/*nav_id=*/52, /*primary_main_frame=*/true,
                           /*same_document=*/true);
    h.OnDidFinishNavigation(/*nav_id=*/52, /*primary_main_frame=*/true,
                            /*same_document=*/true, /*is_download=*/false,
                            /*has_committed=*/true);
    assert(h.nav_generation == gen_after_start && h.download_auto_close_armed &&
           h.observing_download);
    h.OnDownloadUpdated(/*target_path_determined=*/true, /*cancelled=*/false);
    h.RunTasks();
    assert(h.close_calls == 1);
  }
}

}  // namespace

int main() {
  TestExternalSchemeAllowlist();
  TestUserGestureGate();
  TestModalDialogSizingAndPositioning();
  TestPermissionRequestManagerResetPolicy();
  TestPermissionRequestManagerOwnershipStateMachine();
  TestDownloadObservationAndAutoClosePolicy();
  TestDownloadAutoCloseNavigationGenerationStateMachine();
  return 0;
}
