#include "chrome/browser/ui/zan/zan_media_control_policy.h"

#include <cstdio>
#include <cstdlib>

namespace {

void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

void TestComputeTabMediaControl() {
  using zan::ComputeTabMediaControl;
  using zan::MediaControlSnapshot;
  using zan::MediaSessionRawState;

  // No session -> not controllable, not playing.
  {
    MediaSessionRawState s{};
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = false,
                                    .is_playing = false}),
          "missing session hides play/pause");
  }

  // Active playing controllable session -> can_play_pause && is_playing.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = true,
        .is_inactive = false,
        .playback_playing = true,
        .is_discarded = false,
        .in_drm_container = false,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = true,
                                    .is_playing = true}),
          "active playing session");
  }

  // Suspended / paused controllable session -> can_play_pause && !is_playing.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = true,
        .is_inactive = false,
        .playback_playing = false,
        .is_discarded = false,
        .in_drm_container = false,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = true,
                                    .is_playing = false}),
          "suspended controllable session");
  }

  // Uncontrollable session (e.g. short sound effect) -> hidden.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = false,
        .is_inactive = false,
        .playback_playing = true,
        .is_discarded = false,
        .in_drm_container = false,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = false,
                                    .is_playing = false}),
          "uncontrollable session hides play/pause");
  }

  // Inactive session -> hidden even if is_controllable was stale.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = true,
        .is_inactive = true,
        .playback_playing = false,
        .is_discarded = false,
        .in_drm_container = false,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = false,
                                    .is_playing = false}),
          "inactive session hides play/pause");
  }

  // Discarded tab -> hidden.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = true,
        .is_inactive = false,
        .playback_playing = true,
        .is_discarded = true,
        .in_drm_container = false,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = false,
                                    .is_playing = false}),
          "discarded tab hides play/pause");
  }

  // DRM container tab does not route through Chromium MediaSession -> hidden.
  {
    MediaSessionRawState s{
        .has_session = true,
        .is_controllable = true,
        .is_inactive = false,
        .playback_playing = true,
        .is_discarded = false,
        .in_drm_container = true,
    };
    Check(ComputeTabMediaControl(s) ==
              (MediaControlSnapshot{.can_play_pause = false,
                                    .is_playing = false}),
          "DRM container tab hides play/pause");
  }
}

void TestDecideMediaToggleAction() {
  using zan::DecideMediaToggleAction;
  using zan::MediaControlAction;
  using zan::MediaControlSnapshot;

  const MediaControlSnapshot none{.can_play_pause = false, .is_playing = false};
  const MediaControlSnapshot playing{.can_play_pause = true, .is_playing = true};
  const MediaControlSnapshot paused{.can_play_pause = true, .is_playing = false};

  // Uncontrollable rejects both explicit and toggle requests.
  Check(DecideMediaToggleAction(none, std::nullopt) ==
            MediaControlAction::kNone,
        "uncontrollable toggle -> kNone");
  Check(DecideMediaToggleAction(none, true) == MediaControlAction::kNone,
        "uncontrollable play -> kNone");
  Check(DecideMediaToggleAction(none, false) == MediaControlAction::kNone,
        "uncontrollable pause -> kNone");

  // Implicit toggle flips current state.
  Check(DecideMediaToggleAction(playing, std::nullopt) ==
            MediaControlAction::kPause,
        "playing toggle -> kPause");
  Check(DecideMediaToggleAction(paused, std::nullopt) ==
            MediaControlAction::kPlay,
        "paused toggle -> kPlay");

  // Explicit requested_playing honors caller intent idempotently.
  Check(DecideMediaToggleAction(playing, false) == MediaControlAction::kPause,
        "playing explicit false -> kPause");
  Check(DecideMediaToggleAction(playing, true) == MediaControlAction::kPlay,
        "playing explicit true -> kPlay");
  Check(DecideMediaToggleAction(paused, true) == MediaControlAction::kPlay,
        "paused explicit true -> kPlay");
  Check(DecideMediaToggleAction(paused, false) == MediaControlAction::kPause,
        "paused explicit false -> kPause");
}

}  // namespace

int main() {
  TestComputeTabMediaControl();
  TestDecideMediaToggleAction();
  std::printf("media_control_policy_test: PASS\n");
  return 0;
}
