"""Replay the production heartbeat against controlled queue admission and acknowledgement."""
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cxx_command

repo = Path(__file__).resolve().parents[2]
source_dir = repo / 'engine/overlay/chrome/browser/ui/zan'
src = (source_dir / 'zan_ui_watchdog.cc').read_text()
def section(a,b):
    return src[src.index(a):src.index(b)]
cpp = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <compare>
#include <cstdio>
#include <utility>
#include <functional>
#include <optional>
#include <vector>
#include "zan_diag_abi.h"
using namespace std;
int64_t now_us=100, preenqueue_delay=0, postreturn_delay=0;
bool ack_inline=false;
bool debug_flag=false;
struct Delta {int64_t us=0; int64_t InMicroseconds()const{return us;}auto operator<=>(const Delta&)const=default;};
struct TickStamp {int64_t us=0; bool is_null()const{return us==0;} static TickStamp Now(){return{now_us};}Delta operator-(TickStamp b)const{return{us-b.us};}TickStamp operator+(Delta d)const{return{us+d.us};}};
struct Stamp {int64_t value; Stamp operator-(Delta d)const{return{value-d.us};}int64_t InMillisecondsSinceUnixEpoch(){return value/1000;}};
struct Runner {
 function<void()> next;bool is_ui;
 bool PostTask(int,function<void()> f){if(is_ui){now_us+=preenqueue_delay;preenqueue_delay=0;}if (is_ui && ack_inline) {f(); now_us+=postreturn_delay;}
 else {next=std::move(f);} return true;}
 Delta delay{};
 void PostDelayedTask(int,function<void()> f,Delta d){delay=d;next=std::move(f);}
 void run(){auto f=std::move(next);assert(f);f();}
};
namespace base {
using TimeDelta=Delta;using TimeTicks=TickStamp;
constexpr Delta Microseconds(long long n){return{n};} constexpr Delta Milliseconds(long long n){return{n*1000};}
struct Time {static Stamp Now(){return {1000000000+now_us};}};
struct ElapsedNoSleepTimer {int64_t start=now_us;optional<Delta> Elapsed(){return Delta{now_us-start};}};
template<class F,class...A>auto BindOnce(F f,A...args){return std::bind_front(f,args...);}
}
#define FROM_HERE 0
#define TRACE_EVENT_INSTANT(...)
enum class HeartbeatPoint{kPosting,kQueued,kThresholdReached,kAck,kRetired,kFinish};
using HeartbeatTestHook=void(*)(HeartbeatPoint,uint64_t);
struct Record { ZanDiagEvent e; int64_t gap,utc; };
vector<Record> rows;
struct Probe {
 Runner ui{{},true},worker{{},false}; Runner*ui_=&ui,*worker_=&worker;
 zan_diag_heartbeat_fn sink_=[](const ZanDiagEvent*e,int64_t g,int64_t t){rows.push_back({*e,g,t});};
 zan_diag_action_fn action_=nullptr;HeartbeatTestHook hook_=nullptr;bool (*debugger_)()=[](){return debug_flag;};uint64_t ticket_=1;
'''
cpp+=section('constexpr auto kPeriod','// The worker').replace('constexpr auto','static constexpr auto')
cpp+=section('  void Start()',' private:')+section('  void Checkpoint','  const scoped_refptr')+section('  std::atomic<bool> cancelled_','\n};\n}  // namespace')+'};\n'
cpp+=r'''
int main(){
 static uint32_t action=0;
 Probe idle; idle.action_=[](){return action;};now_us=100;idle.Start();idle.worker.run();
 assert(idle.worker.delay.us==2000000);
 now_us+=2000000;idle.worker.run();assert(rows.empty());
 assert(idle.worker.delay.us==32000);
 now_us+=60000;idle.ui.run();action=4;now_us+=32000;idle.worker.run();
 assert(rows.size()==1 && rows.back().e.duration_us==2060000);
 assert(idle.worker.delay.us==32000);
 idle.ui.run();action=0;now_us+=32000;idle.worker.run();
 assert(idle.worker.delay.us==2000000);
 rows.clear();
 Probe first;
 first.action_=[](){return action;};
 first.Start();
 first.worker.run();
 first.ui.run();
 assert(first.worker.delay.us==2000000);
 now_us+=50000;
 action=4;
 auto stale=std::move(first.worker.next);
 first.RequestWake();
 first.worker.run();
 const auto generation=first.generation_;
 now_us+=150000;
 stale();
 assert(first.generation_==generation);
 now_us+=150000;
 first.ui.run();
 first.worker.run();
 assert(rows.size()==1 && rows[0].e.action==4 && rows[0].e.duration_us>=290000);
 assert(rows[0].gap==50000 && first.worker.delay.us==32000);
 puts("first action 50ms after idle ACK: 300ms stall reported");
 rows.clear();
 Probe a; now_us=100;preenqueue_delay=300000;a.Start();a.worker.run();assert(a.worker.delay.us==32000);
 // UI runs as soon as the job becomes available.
 a.ui.run();now_us+=32000;a.worker.run();
 assert(rows.empty());
 Probe inflight;now_us=1500000;inflight.Start();inflight.worker.run();
 now_us+=300000;inflight.worker.run();assert(rows.empty());
 inflight.Cancel();inflight.worker.run();assert(rows.empty());
 puts("300000us outstanding then cancelled without acknowledgement: []");
 puts("worker preempted 300000us before queue admission: []");
 Probe early; ack_inline=true;postreturn_delay=400000;
 early.Start();early.worker.run();early.worker.run();
 assert(rows.empty());ack_inline=false;postreturn_delay=0;
 puts("acknowledgement before PostTask return: []");
 rows.clear();Probe b;now_us=2000000;b.Start();b.worker.run();
 now_us+=1;b.ui.run();auto prior=now_us;now_us+=71099;b.worker.run();auto post=now_us;
 now_us+=1072702;b.ui.run();auto ack=now_us;now_us+=32000;b.worker.run();
 assert(rows.size()==1 && rows[0].e.duration_us==ack-post && rows[0].gap+rows[0].e.duration_us==ack-prior && rows[0].utc==(1000000000+prior)/1000);
 puts("normal recovery: lower=1072702us, previous-ACK to ACK=1143801us, previous UTC matches");
 rows.clear();Probe c;now_us=5000000;c.Start();c.worker.run();now_us+=320000;debug_flag=true;c.worker.run();
 now_us+=80000;debug_flag=false;c.ui.run();c.worker.run();assert(rows.empty());
 now_us+=300000;c.ui.run();c.worker.run();assert(rows.size()==1 && rows.back().e.phase==2 && rows.back().gap==-1);
 puts("observed debugger then detached: original ping absent, next 300000us recovery exported");
}
'''
with tempfile.TemporaryDirectory() as d:
    path=Path(d)/'replay.cc';path.write_text(cpp);exe=path.with_suffix('')
    subprocess.run([*cxx_command(os.environ.get('CXX','c++')),'-std=c++20','-Wall','-Wextra','-Werror','-I',str(source_dir),str(path),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
