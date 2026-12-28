#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MEDIA_CONTROL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MEDIA_CONTROL_POLICY_H_

#include <optional>

namespace zan {

struct MediaSessionRawState {
  bool has_session = false;
  bool is_controllable = false;
  bool is_inactive = true;
  bool playback_playing = false;
  bool is_discarded = false;
  bool in_drm_container = false;
};

struct MediaControlSnapshot {
  bool can_play_pause = false;
  bool is_playing = false;

  bool operator==(const MediaControlSnapshot&) const = default;
};

enum class MediaControlAction {
  kNone,
  kPause,
  kPlay,
};

inline MediaControlSnapshot ComputeTabMediaControl(
    const MediaSessionRawState& raw) {
  if (raw.is_discarded || raw.in_drm_container || !raw.has_session ||
      !raw.is_controllable || raw.is_inactive) {
    return MediaControlSnapshot{};
  }
  return MediaControlSnapshot{
      .can_play_pause = true,
      .is_playing = raw.playback_playing,
  };
}

inline MediaControlAction DecideMediaToggleAction(
    const MediaControlSnapshot& snap,
    std::optional<bool> requested_playing) {
  if (!snap.can_play_pause) {
    return MediaControlAction::kNone;
  }
  const bool want_playing =
      requested_playing.has_value() ? *requested_playing : !snap.is_playing;
  return want_playing ? MediaControlAction::kPlay : MediaControlAction::kPause;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MEDIA_CONTROL_POLICY_H_
