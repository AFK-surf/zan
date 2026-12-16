"""Run the production reply and host invalidation paths with a controllable Mojo sequence."""
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cxx_command

repo = Path(__file__).resolve().parents[2]
overlay = repo / "engine/overlay/chrome/browser/ui/zan"
source = (overlay / "zan_child_responsiveness.cc").read_text()


def section(start, end):
    return source[source.index(start):source.index(end, source.index(start))]


cpp = r'''
#include <algorithm>
#include <atomic>
#include <string>
#include <string_view>
#include <cassert>
#include <compare>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "zan_diag_abi.h"

int64_t ticks = 1, dispatch_us = 0;
bool drop_on_send = false, sleep_on_utc = false;
unsigned suspend_count = 0;
bool clock_valid = true, browser_clear = true, child_clear = true;
bool NoDebugger(int handle) { return handle == 1 ? browser_clear : child_clear; }
namespace base {
int GetCurrentProcessHandle() { return 1; }
struct Process {
  bool IsValid() const { return true; }
  int Handle() const { return 2; }
};
struct Delta {
  int64_t value;
  int64_t InMicroseconds() const { return value; }
  auto operator<=>(const Delta&) const = default;
};
Delta Seconds(int n) { return {n * 1000000}; }
struct TimeTicks {
  int64_t value;
  static TimeTicks Now() { return {ticks}; }
  Delta operator-(TimeTicks other) const { return {value - other.value}; }
};
struct Time {
  static Time Now() {
    if (std::exchange(sleep_on_utc, false)) ++suspend_count;
    return {};
  }
  int64_t InMillisecondsSinceUnixEpoch() const { return 2000000000000 + ticks/1000; }
};
struct ElapsedNoSleepTimer {
  unsigned at_start = suspend_count;
  bool Elapsed() const { return clock_valid && at_start == suspend_count; }
};
uint64_t RandUint64() { return 42; }
template<class F, class T> auto BindOnce(F f, T* owner) { return std::bind_front(f, owner); }
}
struct Pipe {
  std::function<void(uint32_t)> reply;
  std::function<void()> drop;
  void Run(Pipe callbacks) {
    ticks += dispatch_us;
    if (drop_on_send) callbacks.drop();
    else *this = std::move(callbacks);
  }
};
namespace mojo {
Pipe WrapCallbackWithDropHandler(auto reply, auto drop) { return {reply, drop}; }
}
std::vector<ZanDiagEvent> events;
struct ZanInvarLoader {
  static ZanInvarLoader* Get() { static ZanInvarLoader instance; return &instance; }
  zan_diag_action_fn diagnostic_action() { return nullptr; }
  zan_diag_event_fn child_event() { return [](const ZanDiagEvent* e){ events.push_back(*e); }; }
};
struct Peer {
  base::Process process_;
  std::shared_ptr<std::atomic_bool> visible_ = std::make_shared<std::atomic_bool>(true);
  std::shared_ptr<std::atomic_bool> pending_ = std::make_shared<std::atomic_bool>(false);
  Pipe query_;
  ZanDiagEvent event_{};
  base::TimeTicks start_{};
  std::optional<base::ElapsedNoSleepTimer> clock_;
  bool ready_=false, busy_=false;
  struct Weak { Peer* p; Peer* GetWeakPtr(){return p;} } weak_{this};
  void Ack() { query_.reply(0); }
'''
cpp += section('  ~Peer()', '  base::Process process_;').replace(' private:', ' public:')
cpp += r'''};
namespace content {struct RenderProcessHost{}; struct RenderWidgetHost{}; struct ChildProcessTerminationInfo {bool running;};}
struct Target {
  std::shared_ptr<std::atomic_bool> visible_ = std::make_shared<std::atomic_bool>(true);
  std::shared_ptr<std::atomic_bool> pending_ = std::make_shared<std::atomic_bool>(false);
  struct Handle {
    std::unique_ptr<Peer> p = std::make_unique<Peer>();
    bool delay_reset = false;
    void AsyncCall(void(Peer::*f)()) { (p.get()->*f)(); }
    void Reset() { if (!delay_reset) p.reset(); }
  } peer_;
  struct Obs { void Reset(){}; } widget_, process_;
  bool visited_once_ = false;
  Target() { peer_.p->visible_ = visible_; peer_.p->pending_ = pending_; }
'''
cpp += section('  void RenderWidgetHostVisibilityChanged', '\n\n private:').replace(' override', '')
loader = (overlay / "zan_invar_loader.cc").read_text()
routing = (overlay / "zan_heartbeat.cc").read_text()
cpp += r'''};
'''
cpp += section('class ProbeCadence', 'class Monitor :')
cpp += r'''
int timer_starts = 0;
void SetChildMonitoringActive(bool active) { if (active) ++timer_starts; }
#define FILE_PATH_LITERAL(x) x
namespace base {
struct CommandLine {
  bool probes_off = false, heartbeat_off = false;
  static CommandLine* ForCurrentProcess() { static CommandLine instance; return &instance; }
  bool HasSwitch(std::string_view name) const {
    return name == "zan-disable-process-probes" ? probes_off : heartbeat_off;
  }
  std::vector<std::string> GetArgs() const { return {"https://example.org"}; }
};
bool StartsWith(std::string_view text, std::string_view prefix) { return text.starts_with(prefix); }
}
namespace crash_reporter {
struct Path { std::string AsUTF8Unsafe() const { return "db"; } };
std::optional<Path> GetCrashpadDatabasePath() { return Path{}; }
}
uint32_t caps = 0, scene = 0;
struct Feature {
  zan_diag_event_fn diagnostic_event_ = nullptr, child_event_ = nullptr;
  zan_diag_heartbeat_fn heartbeat_ = nullptr;
  zan_diag_action_fn diagnostic_action_ = nullptr;
  void (*mark_)(uint32_t) = nullptr;
  void MarkAction(uint32_t action) { if (mark_) mark_(action); }
  auto child_event() { return child_event_; }
'''
start = loader.index('void ZanInvarLoader::BindDiagnostics(')
cpp += loader[start:loader.index('\n}', start)+2].replace('ZanInvarLoader::', '')
cpp += "\nvoid sync(bool foreground) { auto* loader = this;\n"
cpp += routing[routing.index('    if (loader->child_event())'):routing.index('    if (!foreground')]
cpp += r'''} };
void reset() { ticks=1000; clock_valid=browser_clear=child_clear=true; events.clear(); }
void armed(Target& target) {
  target.Visit(); ticks+=8000000; target.peer_.p->Ack(); // receiver initialization
  assert(events.empty() && !target.peer_.p->clock_); target.Visit();
  assert(target.peer_.p->clock_);
}
void interrupted() {
  assert(events.size()==1 && events[0].phase==4 && events[0].duration_us==0);
}
int main() {
  ProbeCadence cadence;
  auto idle = []() -> uint32_t { return 0; };
  auto active = []() -> uint32_t { return 4; };
  for (int tick=1; tick<=22; ++tick)
    assert(cadence.Due(idle) == (tick==1 || tick==2 || tick==12 || tick==22));
  assert(!cadence.Due(idle) && cadence.Due(active) && cadence.Due(active));
  assert(!cadence.Due(idle) && cadence.Due(nullptr));
  cadence = {};
  assert(cadence.Due(idle) && cadence.Due(idle));
  reset(); { Target t; t.CheckPending(); assert(!t.peer_.p->query_.reply);
             armed(t); browser_clear=false; t.CheckPending(); browser_clear=true;
             ticks+=4000000; t.peer_.p->Ack(); interrupted();
             t.Stop(); t.CheckPending(); }
  reset();
  ZanDiagApi api = {
    [](const char* db, uint32_t c){ assert(std::string_view(db)=="db"); caps=c; },
    [](const ZanDiagEvent*){}, [](uint32_t s){ scene=s; }, [](){ return scene; },
    [](const ZanDiagEvent*, int64_t, int64_t){}, [](const ZanDiagEvent*){}
  };
  auto* command = base::CommandLine::ForCurrentProcess();
  Feature disabled, enabled, no_heartbeat;
  command->probes_off = true;
  disabled.BindDiagnostics(api); disabled.sync(true); disabled.sync(false);
  assert(caps==1 && !disabled.child_event() && timer_starts==0 && events.empty());
  command->probes_off = false;
  command->heartbeat_off = true;
  no_heartbeat.BindDiagnostics(api); assert(caps==6);
  command->heartbeat_off = false;
  enabled.BindDiagnostics(api); enabled.sync(true);
  assert(caps==7 && enabled.child_event()==api.child && timer_starts==1);
  assert(enabled.heartbeat_==api.heartbeat && enabled.diagnostic_action_()==5);
  enabled.MarkAction(4);
  ZanDiagApi other = api;
  other.mark = nullptr;
  other.child = nullptr;
  caps = 0;
  enabled.BindDiagnostics(other);
  assert(caps==7 && enabled.child_event()==api.child && enabled.diagnostic_action_()==4);
  enabled.MarkAction(1); assert(enabled.diagnostic_action_()==1);
  reset(); { Target t; armed(t); ticks+=8000000; clock_valid=false; t.peer_.p->Ack(); interrupted(); }
  reset(); { Target t; armed(t); ticks+=3300000; t.Visit();
             t.RenderProcessExited(nullptr,{true}); interrupted(); }
  reset(); { Target t; armed(t); ticks+=3300000; clock_valid=false; t.Visit();
             clock_valid=true; t.peer_.p->Ack(); interrupted(); }
  for (bool* flag : {&browser_clear,&child_clear}) {
    reset(); { Target t; armed(t); *flag=false; t.Visit(); *flag=true;
               ticks+=4000000; t.peer_.p->Ack(); interrupted(); }
    reset(); { Target t; armed(t); ticks+=4000000; *flag=false; t.peer_.p->Ack(); interrupted(); }
    reset(); { Target t; *flag=false; t.Visit(); assert(!t.peer_.p->query_.reply); }
  }
  reset(); { Target t; t.Visit(); ticks+=15000000; t.Visit(); t.peer_.p->Ack(); assert(events.empty()); }
  reset(); { Target t; armed(t); t.peer_.delay_reset = true;
             t.RenderProcessExited(nullptr,{true}); ticks+=4000000; t.peer_.p->Ack(); interrupted(); }
  reset(); { Target t; armed(t); t.RenderWidgetHostVisibilityChanged(nullptr,false);
             ticks+=850000; interrupted(); }
  reset(); { Target t; armed(t); ticks+=2200000; t.peer_.p->Ack();
             ticks+=1200000; t.Visit(); assert(events.empty()); }
  reset(); { Target t; armed(t); ticks+=4150000; t.peer_.p->Ack(); ticks+=950000;
             assert(events.size()==1 && events.front().phase==2 && events.front().duration_us==4150000); }
  reset(); {
    auto t = std::make_unique<Target>();
    armed(*t);
    ticks+=5000000; t->peer_.p->query_.drop(); interrupted();
    assert(t->retired());
    t = std::make_unique<Target>();
    t->Visit(); ticks+=8000000; t->peer_.p->Ack(); interrupted(); // fresh handshake
    t->Visit(); ticks+=3100000; t->peer_.p->Ack();
    assert(events.size()==2 && events.back().phase==2 && events.back().duration_us==3100000);
  }
  reset(); {
    Target t; t.Visit(); t.peer_.p->Ack();
    dispatch_us=2000000; t.Visit(); dispatch_us=0;
    const auto sent=base::Time::Now().InMillisecondsSinceUnixEpoch();
    ticks+=3100000; t.peer_.p->Ack();
    assert(events.size()==1 && events[0].utc_ms==sent && events[0].duration_us==3100000);
  }
  reset(); {
    Target t; t.Visit(); t.peer_.p->Ack(); drop_on_send=true; t.Visit(); drop_on_send=false;
    interrupted(); assert(t.retired() && events.front().utc_ms==base::Time::Now().InMillisecondsSinceUnixEpoch());
  }
  reset(); {
    Target t; t.Visit(); t.peer_.p->Ack();
    sleep_on_utc=true; t.Visit(); ticks+=3100000; t.peer_.p->Ack();
    interrupted();
  }
  reset(); { Target t; armed(t); } interrupted();
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "child.cc"
    path.write_text(cpp)
    exe = path.with_suffix(".exe")
    subprocess.run([*cxx_command(os.environ.get("CXX", "c++")), "-std=c++20", "-Wall", "-Wextra",
                    "-Werror", "-I" + str(overlay), str(path), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
