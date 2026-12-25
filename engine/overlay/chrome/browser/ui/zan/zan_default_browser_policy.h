#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace zan {

inline constexpr std::string_view kDefaultBrowserStateDefault = "default";
inline constexpr std::string_view kDefaultBrowserStateNotDefault = "not_default";
inline constexpr std::string_view kDefaultBrowserStateUnavailable = "unavailable";

// Windows installer registration identity (`updater/pion/src/setup_integration.pion`).
inline constexpr wchar_t kZanWinRegisteredAppName[] = L"Zan";
inline constexpr wchar_t kZanWinBrowserProgId[] = L"ZanHTML";

enum class DefaultBrowserProbeResult {
  kUnknown,
  kNotDefault,
  kIsDefault,
  kOtherModeIsDefault,
};

enum class DefaultBrowserState {
  kUnknown,
  kNotDefault,
  kDefault,
  kUnavailable,
};

enum class WinDefaultBrowserRegistration {
  kUnregistered,
  kPerUser,
  kPerMachine,
};

struct WinProtocolAssociationProbe {
  bool com_ready = false;
  bool http_ok = false;
  std::wstring_view http_prog_id;
  bool https_ok = false;
  std::wstring_view https_prog_id;
  std::wstring_view expected_http_prog_id;
  std::wstring_view expected_https_prog_id;
};

struct DefaultBrowserSetOutcome {
  DefaultBrowserState state = DefaultBrowserState::kUnknown;
  bool ok = false;
  bool is_default = false;
  std::string_view error;
};

constexpr bool EqualsAsciiCaseInsensitive(std::wstring_view a,
                                          std::wstring_view b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    wchar_t ca = a[i];
    wchar_t cb = b[i];
    if (ca >= L'A' && ca <= L'Z') {
      ca = static_cast<wchar_t>(ca + (L'a' - L'A'));
    }
    if (cb >= L'A' && cb <= L'Z') {
      cb = static_cast<wchar_t>(cb + (L'a' - L'A'));
    }
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

constexpr WinDefaultBrowserRegistration ResolveWinDefaultBrowserRegistration(
    bool hkcu_registered,
    bool hklm_registered) {
  if (hkcu_registered) {
    return WinDefaultBrowserRegistration::kPerUser;
  }
  if (hklm_registered) {
    return WinDefaultBrowserRegistration::kPerMachine;
  }
  return WinDefaultBrowserRegistration::kUnregistered;
}

constexpr bool IsZanWinBrowserProgId(std::wstring_view prog_id) {
  return EqualsAsciiCaseInsensitive(prog_id, kZanWinBrowserProgId);
}

constexpr bool IsValidZanWinUrlAssociations(std::wstring_view http_prog_id,
                                            std::wstring_view https_prog_id) {
  return IsZanWinBrowserProgId(http_prog_id) &&
         IsZanWinBrowserProgId(https_prog_id);
}

// Evaluates Windows effective HTTP + HTTPS protocol handlers against Zan's
// installer-registered ProgID (`ZanHTML`), rejecting split handlers, non-Zan
// registrations (`ChromiumHTM*`, `ChromeHTML`), and unregistered installs.
constexpr DefaultBrowserProbeResult ClassifyWinDefaultBrowserProgIds(
    const WinProtocolAssociationProbe& probe) {
  if (!probe.com_ready) {
    return DefaultBrowserProbeResult::kUnknown;
  }
  if (!IsValidZanWinUrlAssociations(probe.expected_http_prog_id,
                                    probe.expected_https_prog_id)) {
    return DefaultBrowserProbeResult::kNotDefault;
  }
  if (!probe.http_ok || !probe.https_ok) {
    return DefaultBrowserProbeResult::kNotDefault;
  }
  if (EqualsAsciiCaseInsensitive(probe.http_prog_id,
                                 probe.expected_http_prog_id) &&
      EqualsAsciiCaseInsensitive(probe.https_prog_id,
                                 probe.expected_https_prog_id)) {
    return DefaultBrowserProbeResult::kIsDefault;
  }
  return DefaultBrowserProbeResult::kNotDefault;
}

constexpr DefaultBrowserState ClassifyDefaultBrowserState(
    DefaultBrowserProbeResult probe,
    bool can_set_default) {
  if (!can_set_default) {
    return DefaultBrowserState::kUnavailable;
  }
  switch (probe) {
    case DefaultBrowserProbeResult::kIsDefault:
      return DefaultBrowserState::kDefault;
    case DefaultBrowserProbeResult::kNotDefault:
    case DefaultBrowserProbeResult::kOtherModeIsDefault:
      return DefaultBrowserState::kNotDefault;
    case DefaultBrowserProbeResult::kUnknown:
      return DefaultBrowserState::kUnknown;
  }
  return DefaultBrowserState::kUnknown;
}

constexpr std::string_view DefaultBrowserStateToWire(
    DefaultBrowserState state) {
  switch (state) {
    case DefaultBrowserState::kDefault:
      return kDefaultBrowserStateDefault;
    case DefaultBrowserState::kNotDefault:
      return kDefaultBrowserStateNotDefault;
    case DefaultBrowserState::kUnavailable:
      return kDefaultBrowserStateUnavailable;
    case DefaultBrowserState::kUnknown:
      return {};
  }
  return {};
}

constexpr bool IsValidDefaultBrowserStateWire(std::string_view wire) {
  return wire == kDefaultBrowserStateDefault ||
         wire == kDefaultBrowserStateNotDefault ||
         wire == kDefaultBrowserStateUnavailable;
}

constexpr bool ShouldRefreshDefaultBrowserOnOverlayIntent(
    std::string_view intent) {
  return intent == "settings";
}

constexpr bool ShouldAcceptDefaultBrowserCheckReply(uint64_t reply_seq,
                                                    uint64_t current_seq,
                                                    bool set_in_flight) {
  return !set_in_flight && reply_seq != 0 && reply_seq == current_seq;
}

constexpr DefaultBrowserSetOutcome ResolveSetDefaultBrowserOutcome(
    DefaultBrowserProbeResult probe,
    bool can_set_default) {
  if (!can_set_default) {
    return {DefaultBrowserState::kUnavailable, false, false,
            "default_browser_not_allowed"};
  }
  const DefaultBrowserState state =
      ClassifyDefaultBrowserState(probe, can_set_default);
  if (state == DefaultBrowserState::kDefault) {
    return {state, true, true, {}};
  }
  if (state == DefaultBrowserState::kNotDefault) {
    return {state, true, false, {}};
  }
  return {DefaultBrowserState::kUnknown, false, false,
          "default_browser_unknown"};
}

struct DefaultBrowserCheckBegin {
  bool should_dispatch = false;
  uint64_t seq = 0;
  bool snapshot_dirty = false;
};

struct DefaultBrowserCheckComplete {
  bool accepted = false;
  bool snapshot_dirty = false;
};

enum class DefaultBrowserSetStartKind {
  kStarted,
  kBusy,
  kDenied,
};

struct DefaultBrowserSetBegin {
  DefaultBrowserSetStartKind kind = DefaultBrowserSetStartKind::kDenied;
  uint64_t op_id = 0;
  bool snapshot_dirty = false;
  DefaultBrowserSetOutcome outcome;
};

struct DefaultBrowserSetComplete {
  bool accepted = false;
  bool snapshot_dirty = false;
  bool should_refresh = false;
  DefaultBrowserSetOutcome outcome;
};

// Pure per-window state machine for asynchronous default-browser checks and
// set requests:
// - Policy denial advances `check_seq` so earlier allowed probes cannot undo
//   `unavailable`.
// - Check and set completions re-evaluate current permission (`can_set_now`).
// - Refresh requests arriving while a set is in flight record a pending
//   recheck (`refresh_pending_after_set`) instead of being dropped.
// - Each set request gets a unique `op_id` and completes at most once (normal
//   callback or bounded timeout), rejecting late callbacks by `op_id`.
struct DefaultBrowserHostState {
  uint64_t check_seq = 0;
  uint64_t active_set_op_id = 0;
  uint64_t next_set_op_id = 0;
  bool refresh_pending_after_set = false;
  DefaultBrowserState cached_state = DefaultBrowserState::kUnknown;

  constexpr DefaultBrowserCheckBegin BeginCheck(bool can_set_now) {
    if (!can_set_now) {
      ++check_seq;
      refresh_pending_after_set = false;
      const bool dirty = cached_state != DefaultBrowserState::kUnavailable;
      cached_state = DefaultBrowserState::kUnavailable;
      return {false, 0, dirty};
    }
    if (active_set_op_id != 0) {
      refresh_pending_after_set = true;
      return {false, 0, false};
    }
    const uint64_t seq = ++check_seq;
    return {true, seq, false};
  }

  constexpr DefaultBrowserCheckComplete CompleteCheck(
      uint64_t seq,
      DefaultBrowserProbeResult probe,
      bool can_set_now) {
    if (!can_set_now) {
      ++check_seq;
      refresh_pending_after_set = false;
      const bool dirty = cached_state != DefaultBrowserState::kUnavailable;
      cached_state = DefaultBrowserState::kUnavailable;
      return {true, dirty};
    }
    if (!ShouldAcceptDefaultBrowserCheckReply(seq, check_seq,
                                              active_set_op_id != 0)) {
      return {false, false};
    }
    const DefaultBrowserState next =
        ClassifyDefaultBrowserState(probe, /*can_set_default=*/true);
    const bool dirty = next != cached_state;
    cached_state = next;
    return {true, dirty};
  }

  constexpr DefaultBrowserSetBegin BeginSet(bool can_set_now) {
    if (!can_set_now) {
      ++check_seq;
      refresh_pending_after_set = false;
      const bool dirty = cached_state != DefaultBrowserState::kUnavailable;
      cached_state = DefaultBrowserState::kUnavailable;
      return {DefaultBrowserSetStartKind::kDenied,
              0,
              dirty,
              {DefaultBrowserState::kUnavailable, false, false,
               "default_browser_not_allowed"}};
    }
    if (active_set_op_id != 0) {
      return {DefaultBrowserSetStartKind::kBusy,
              0,
              false,
              {cached_state, false, cached_state == DefaultBrowserState::kDefault,
               "busy"}};
    }
    ++check_seq;
    active_set_op_id = ++next_set_op_id;
    refresh_pending_after_set = false;
    return {DefaultBrowserSetStartKind::kStarted, active_set_op_id, false, {}};
  }

  constexpr DefaultBrowserSetComplete CompleteSet(
      uint64_t op_id,
      DefaultBrowserProbeResult probe,
      bool can_set_now) {
    if (op_id == 0 || op_id != active_set_op_id) {
      return {};
    }
    active_set_op_id = 0;
    const bool pending_refresh = refresh_pending_after_set;
    refresh_pending_after_set = false;

    if (!can_set_now) {
      ++check_seq;
      const bool dirty = cached_state != DefaultBrowserState::kUnavailable;
      cached_state = DefaultBrowserState::kUnavailable;
      return {true,
              dirty,
              false,
              {DefaultBrowserState::kUnavailable, false, false,
               "default_browser_not_allowed"}};
    }

    const DefaultBrowserSetOutcome outcome =
        ResolveSetDefaultBrowserOutcome(probe, /*can_set_default=*/true);
    bool dirty = false;
    if (outcome.state != DefaultBrowserState::kUnknown &&
        outcome.state != cached_state) {
      cached_state = outcome.state;
      dirty = true;
    }
    const bool should_refresh =
        pending_refresh || outcome.state == DefaultBrowserState::kUnknown;
    return {true, dirty, should_refresh, outcome};
  }

  constexpr DefaultBrowserSetComplete TimeoutSet(uint64_t op_id,
                                                 bool can_set_now) {
    return CompleteSet(op_id, DefaultBrowserProbeResult::kUnknown, can_set_now);
  }
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_POLICY_H_
