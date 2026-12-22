#include "chrome/browser/ui/zan/zan_standalone_web_contents_policy.h"

#include <cassert>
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

}  // namespace

int main() {
  TestExternalSchemeAllowlist();
  TestUserGestureGate();
  TestModalDialogSizingAndPositioning();
  TestPermissionRequestManagerResetPolicy();
  TestPermissionRequestManagerOwnershipStateMachine();
  return 0;
}
