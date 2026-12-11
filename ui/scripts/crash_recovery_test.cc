#include <cassert>
#include <list>

#include "chrome/browser/ui/zan/zan_crash_history.h"

namespace {
enum class EventType { kStart, kRestore, kExit };
struct Event {
  EventType type;
  struct {
    struct {
      bool did_last_session_crash;
    } start;
  } data;
};
const Event clean_start{EventType::kStart, {{false}}};
const Event crash_start{EventType::kStart, {{true}}};
const Event restored{EventType::kRestore, {{false}}};
const Event exit_event{EventType::kExit, {{false}}};
}  // namespace

int main() {
  using Log = std::list<Event>;
  assert(zan::IsFirstCrashLaunch(Log{clean_start, restored, crash_start}));
  assert(!zan::IsFirstCrashLaunch(Log{clean_start, crash_start, restored,
                                       crash_start}));
  assert(zan::IsFirstCrashLaunch(Log{crash_start, exit_event, clean_start,
                                      crash_start}));
  assert(!zan::IsFirstCrashLaunch(Log{clean_start, restored}));
  assert(!zan::IsFirstCrashLaunch(Log{crash_start, crash_start}));
  assert(!zan::IsFirstCrashLaunch(Log{}));
  assert(!zan::IsFirstCrashLaunch(Log{crash_start}));
}
