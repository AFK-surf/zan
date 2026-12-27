#ifndef CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_NAV_LOG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_NAV_LOG_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace zan {

// Pure C++20 text of the opt-in navigation log of standalone WebContents hosts
// (Little Zan and Peek): what a line says about a main-frame navigation and
// about a history step the window itself asked for. The lines go to Chromium's
// own local log, and only when the person turned it on
// (--enable-logging --vmodule=zan_standalone_web_contents_host=1); nothing is
// sent anywhere. Zero Chromium header dependencies, so the offline tests
// exercise the exact production text.

inline constexpr size_t kStandaloneNavLogHostMax = 80;
inline constexpr size_t kStandaloneNavLogPathMax = 96;

namespace internal {

// At most `max` bytes of `text` on one line, "..." after a cut.
inline std::string NavLogClip(std::string_view text, size_t max) {
  const bool cut = text.size() > max;
  std::string out(cut ? text.substr(0, max) : text);
  for (char& c : out) {
    if (static_cast<unsigned char>(c) <= 0x20 ||
        static_cast<unsigned char>(c) >= 0x7F) {
      c = '?';
    }
  }
  if (cut) {
    out += "...";
  }
  return out;
}

inline void NavLogField(std::string& line, std::string_view name, int64_t v) {
  line += ' ';
  line += name;
  line += '=';
  line += std::to_string(v);
}

}  // namespace internal

// A URL as the log writes it: a web page keeps its origin and the start of its
// path, enough to tell two pages of one site apart; its query, fragment and
// credentials are never written. Any other scheme (data:, blob:, file:,
// about:) is written as the scheme alone, since the rest can be content.
inline std::string StandaloneNavLogUrl(std::string_view scheme,
                                       std::string_view host,
                                       std::string_view port,
                                       std::string_view path) {
  std::string out = internal::NavLogClip(scheme, 16);
  out += ':';
  if (scheme != "http" && scheme != "https") {
    return out;
  }
  out += "//";
  out += internal::NavLogClip(host, kStandaloneNavLogHostMax);
  if (!port.empty()) {
    out += ':';
    out += internal::NavLogClip(port, 5);
  }
  out += internal::NavLogClip(path, kStandaloneNavLogPathMax);
  return out;
}

// Who asked the window for a step in its history. A step no line of this kind
// precedes was not asked through the window: the page itself (renderer=1) or
// Chromium's own handling of a mouse side button or a browser-back key.
enum class StandaloneHistorySource { kBarClick, kShortcut };

constexpr std::string_view StandaloneHistorySourceName(
    StandaloneHistorySource source) noexcept {
  switch (source) {
    case StandaloneHistorySource::kBarClick:
      return "bar_click";
    case StandaloneHistorySource::kShortcut:
      return "shortcut";
  }
  return "unknown";
}

// The history as the controller holds it when a line is written.
struct StandaloneNavLogHistory {
  int entry_id = 0;       // unique id of the last committed entry, 0 if none
  int entry_index = -1;   // index of the last committed entry
  int pending_index = -1; // index a history step is heading for, -1 if none
  int entry_count = 0;
  bool can_go_back = false;
  bool can_go_forward = false;
};

struct StandaloneNavLogEvent {
  bool finished = false;  // false: the navigation started
  int64_t navigation_id = 0;
  std::string_view url;         // already StandaloneNavLogUrl()
  std::string_view transition;  // core page transition, as Chromium names it
  bool same_document = false;
  bool renderer_initiated = false;
  bool user_gesture = false;
  bool forward_back = false;
  bool client_redirect = false;
  bool committed = false;  // meaningful once finished
  StandaloneNavLogHistory history;
};

namespace internal {

inline void NavLogHistory(std::string& line, const StandaloneNavLogHistory& h) {
  NavLogField(line, "entry", h.entry_id);
  NavLogField(line, "idx", h.entry_index);
  NavLogField(line, "pending", h.pending_index);
  NavLogField(line, "count", h.entry_count);
  NavLogField(line, "back", h.can_go_back);
  NavLogField(line, "fwd", h.can_go_forward);
}

}  // namespace internal

inline std::string FormatStandaloneNavLog(const StandaloneNavLogEvent& e) {
  std::string line = e.finished ? "zan-nav finish" : "zan-nav start";
  internal::NavLogField(line, "id", e.navigation_id);
  line += " url=";
  line += e.url;
  line += " transition=";
  line += internal::NavLogClip(e.transition, 32);
  internal::NavLogField(line, "same_doc", e.same_document);
  internal::NavLogField(line, "renderer", e.renderer_initiated);
  internal::NavLogField(line, "gesture", e.user_gesture);
  internal::NavLogField(line, "fwd_back", e.forward_back);
  internal::NavLogField(line, "client_redirect", e.client_redirect);
  if (e.finished) {
    internal::NavLogField(line, "committed", e.committed);
  }
  internal::NavLogHistory(line, e.history);
  return line;
}

// `step`: -1 back, 1 forward. Written before the step is taken, so the history
// is the one the request met (a refused step shows back=0 or fwd=0).
inline std::string FormatStandaloneHistoryLog(
    StandaloneHistorySource source,
    int step,
    const StandaloneNavLogHistory& history) {
  std::string line = "zan-nav history source=";
  line += StandaloneHistorySourceName(source);
  internal::NavLogField(line, "step", step);
  internal::NavLogHistory(line, history);
  return line;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_NAV_LOG_POLICY_H_
