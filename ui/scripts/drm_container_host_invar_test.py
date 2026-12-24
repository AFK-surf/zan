#!/usr/bin/env python3
"""Offline C++20 test of the Windows Mixed DRM Tab container host in
zan_drm_container_host_invar.h against a fake surface: that it keeps the
contract of zan_drm_container_host.h (nothing told inside a call, nothing told
after a detach, one activation result, a delegate that detaches inside a
call), and that it keeps cookies where they belong (none into a store that
may not take the Profile's, none out of one that may not write back, each
Profile and each private container a partition of its own).

Compiles and runs under `-std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage`
(with ASan/UBSan on POSIX) and with `<windows.h>`-style `min`/`max` macros
defined, so the header stays clean in Windows translation units.
"""

from __future__ import annotations

import pathlib
import platform
import tempfile

from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run as _compile_and_run,
    cxx_compiler,
    is_clang,
)

PROBE_SRC = r"""
// Every standard header the product headers include, before the macros: a standard library's own headers are not
// written to survive `min`/`max` macros (libstdc++'s <functional> is not), the product code must be.
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What <windows.h> defines without NOMINMAX.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_container_host_invar.h"
#undef min
#undef max

static int g_checks = 0;

static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

namespace {

using namespace zan;

// What the surface was asked, in order, and the tasks it was given to run.
struct Log {
  std::vector<std::string> calls;
  std::vector<DrmInvarOpen> opens;
  std::deque<std::function<void()>> tasks;
  bool create_ok = true;
  bool destroyed = false;

  void Run() {
    while (!tasks.empty()) {
      std::function<void()> task = std::move(tasks.front());
      tasks.pop_front();
      task();
    }
  }
  int NotDone(uint32_t what) const {
    int n = 0;
    for (const std::string& c : calls) {
      n += c == "unsupported " + std::to_string(what);
    }
    return n;
  }
  int Count(std::string_view prefix) const {
    int n = 0;
    for (const std::string& c : calls) {
      n += c.rfind(prefix, 0) == 0;
    }
    return n;
  }
};

class FakeSurface final : public DrmInvarSurface {
 public:
  explicit FakeSurface(Log* log) : log_(log) {}
  bool Create(void*) override {
    log_->calls.push_back("create");
    return log_->create_ok;
  }
  void Destroy() override {
    log_->calls.push_back("destroy");
    log_->destroyed = true;
  }
  void Place(const DrmContainerBounds& b, bool visible) override {
    log_->calls.push_back("place " + std::to_string(b.width) + "x" +
                          std::to_string(b.height) + (visible ? " shown" : " hidden"));
  }
  void Open(const DrmInvarOpen& open) override {
    log_->calls.push_back("open " + open.partition);
    log_->opens.push_back(open);
  }
  void Close(uint64_t) override { log_->calls.push_back("close"); }
  void DropPartition(std::string_view partition) override {
    log_->calls.push_back("drop " + std::string(partition));
  }
  void Command(uint64_t, DrmInvarCommand command, std::string_view url, double number) override {
    log_->calls.push_back("command " + std::to_string(static_cast<int>(command)) + " " +
                          std::string(url) + " " + std::to_string(static_cast<int>(number * 100)));
  }
  void Unsupported(uint32_t what) override { log_->calls.push_back("unsupported " + std::to_string(what)); }
  void Post(std::function<void()> task) override { log_->tasks.push_back(std::move(task)); }

 private:
  Log* log_;
};

struct Delegate final : DrmContainerHostDelegate {
  std::vector<std::string> heard;
  DrmContainerHost* detach_on_activated = nullptr;
  int cookie_reports = 0;

  void OnDrmContainerActivated(uint64_t generation) override {
    heard.push_back("activated " + std::to_string(generation));
    if (detach_on_activated) {
      detach_on_activated->DetachAndDestroy();
    }
  }
  void OnDrmContainerActivationFailed(uint64_t generation, std::string_view reason) override {
    heard.push_back("failed " + std::to_string(generation) + " " + std::string(reason));
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    heard.push_back("crashed " + std::to_string(generation));
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& state) override {
    heard.push_back("state " + state.url + " " + state.title);
  }
  void OnDrmHostShortcut(DrmHostShortcut) override { heard.push_back("shortcut"); }
  void OnDrmCookiesChanged(std::string_view page_url, std::vector<DrmCookieRecord> cookies) override {
    ++cookie_reports;
    heard.push_back("cookies " + std::string(page_url) + " " + std::to_string(cookies.size()));
  }
  void OnDrmContainerFocusChanged(bool) override { heard.push_back("focus"); }
};

DrmContainerCreateParams Params(uint64_t generation, const DrmStoragePolicy& storage) {
  DrmContainerCreateParams p;
  p.backend = DrmContainerBackend::kWebView2;
  p.storage = storage;
  p.generation = generation;
  p.initial_url = "https://www.netflix.com/watch/1";
  p.bounds.width = 800;
  p.bounds.height = 600;
  p.bounds.corner_radius_dip = 8;
  p.initially_visible = false;
  return p;
}

DrmStoragePolicy ProfileStorage(std::string_view id) {
  DrmStoragePolicy s;
  s.persistent = true;
  s.allow_cookie_sync_from_profile = true;
  s.allow_cookie_writeback_to_profile = true;
  s.profile_storage_id = std::string(id);
  return s;
}

DrmCookieRecord Cookie(std::string_view name) {
  DrmCookieRecord c;
  c.name = std::string(name);
  c.value = "secret";
  c.domain = "netflix.com";
  return c;
}

int g_parent = 0;

void TestAttachRefusals() {
  Delegate d;
  {
    Log log;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(!host.Attach(nullptr, Params(1, ProfileStorage("p")), &d), "no parent view: refused");
    check(log.calls.empty(), "a refused attach creates nothing");
    check(!host.IsAlive(), "not alive");
  }
  {
    Log log;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    DrmContainerCreateParams p = Params(1, ProfileStorage("p"));
    p.backend = DrmContainerBackend::kWebKitFairPlay;
    check(!host.Attach(&g_parent, p, &d), "another platform's backend: refused");
    check(log.calls.empty(), "nothing created");
  }
  {
    Log log;
    log.create_ok = false;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(!host.Attach(&g_parent, Params(1, ProfileStorage("p")), &d), "no system web view: refused");
    check(log.Count("open") == 0 && log.Count("place") == 0, "nothing opened or placed");
    log.Run();
    check(!host.Attach(&g_parent, Params(2, ProfileStorage("p")), &d), "at most one attach per host");
  }
  {
    Log log;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(!host.Attach(&g_parent, Params(kDrmInvarMaxGeneration + 1, ProfileStorage("p")), &d) &&
              !host.Attach(&g_parent, Params(uint64_t{1} << 40, ProfileStorage("p")), &d),
          "a generation the surface cannot name: refused, never truncated");
    check(log.calls.empty(), "nothing created");
  }
  check(d.heard.empty(), "a refused attach never calls the delegate");
}

void TestActivationOnceAndNeverInsideACall() {
  Log log;
  Delegate d;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
  check(host.Attach(&g_parent, Params(7, ProfileStorage("p")), &d), "attached");
  check(host.IsAlive(), "alive");
  check(log.calls.size() == 4 && log.calls[1] == "place 800x600 hidden", "placed hidden before it opens");
  check(log.calls[3] == "unsupported " + std::to_string(kDrmInvarNoHiddenLoad) &&
            host.unsupported_used() == kDrmInvarNoHiddenLoad,
        "an attach that asks to load hidden is told as not done");
  // The surface answers inside the host's own call: still nothing reaches the delegate.
  host.OnSurfaceActivated(7, true, "");
  host.OnSurfaceActivated(7, true, "");
  host.OnSurfaceActivated(7, false, "late");
  check(d.heard.empty(), "nothing is told inside a call");
  log.Run();
  check(d.heard.size() == 1 && d.heard[0] == "activated 7", "exactly one activation result");
  host.OnSurfaceActivated(6, true, "");
  DrmNavigationState s;
  s.url = "https://www.netflix.com/watch/1";
  s.title = "Watch";
  s.is_audible = true;
  host.OnSurfaceNavigationState(7, s);
  host.OnSurfaceNavigationState(7, s);
  host.OnSurfaceNavigationState(3, s);
  log.Run();
  check(d.heard.size() == 2 && d.heard[1] == "state https://www.netflix.com/watch/1 Watch",
        "a state told once, an older open's never");
  host.SetVisible(true);
  host.SetVisible(true);
  check(log.Count("place 800x600 shown") == 1, "shown once");
  DrmContainerBounds b;
  b.width = 640;
  b.height = 480;
  b.corner_radius_dip = 0;
  host.SetBounds(b);
  check(log.calls.back() == "command 6  0", "a corner radius that changed is told to the surface");
  host.Navigate("https://www.netflix.com/browse");
  host.Reload(true);
  host.SetZoomFactor(1.25);
  host.SetZoomFactor(0.0);
  check(log.calls.back() == "command 5  125", "zoom forwarded, a zoom of 0 dropped");
  host.SetMuted(false);
  check(log.NotDone(kDrmInvarNoMute) == 0, "unmuting asks for nothing it cannot do");
  host.SetMuted(true);
  host.Focus();
  check(host.muted_for_test() && d.heard.size() == 2, "mute remembered; focus reports nothing");
  check(log.NotDone(kDrmInvarNoMute) == 1 &&
            log.NotDone(kDrmInvarNoFocus) == 1 &&
            log.NotDone(kDrmInvarNoBypassCacheReload) == 1 &&
            log.NotDone(kDrmInvarNoCommittedUrl) == 1,
        "each call that could not be done is told as not done, never passed off as done");
  check((host.unsupported_used() & (kDrmInvarNoMute | kDrmInvarNoFocus | kDrmInvarNoBypassCacheReload)) ==
            (kDrmInvarNoMute | kDrmInvarNoFocus | kDrmInvarNoBypassCacheReload) &&
            (kDrmInvarUnsupported & kDrmInvarNoRendererCrash) != 0,
        "and kept for whoever decides whether the container may be turned on");
  check((kDrmInvarUnsupported & kDrmInvarNoBackForward) != 0 && kDrmInvarUnsupported == 4095u,
        "nor is whether the page can go back or forward said to be told, until its wiring and tests are in");
  check(kDrmInvarBlocksMasterSwitch ==
            (kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus | kDrmInvarNoBackForward |
             kDrmInvarNoRendererCrash | kDrmInvarNoShortcuts | kDrmInvarNoUnspecifiedSameSite |
             kDrmInvarNoCookieReport | kDrmInvarNoCookieReconcile) &&
            (kDrmInvarUnsupported & kDrmInvarBlocksMasterSwitch) == kDrmInvarBlocksMasterSwitch,
        "and hidden loading, muting, focus, back/forward, a page's crash, shortcuts and cookies (the initial ones "
        "written as they are, an unspecified SameSite among them, the others deleted and read back, and their "
        "changes reported) are what the master switch waits for: seven required items in nine bits, all still undone");
}

void TestNothingAfterDetachAndDetachInsideACallback() {
  Log log;
  Delegate d;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
  check(host.Attach(&g_parent, Params(4, ProfileStorage("p")), &d), "attached");
  d.detach_on_activated = &host;
  host.OnSurfaceActivated(4, true, "");
  DrmNavigationState s;
  s.url = "https://www.netflix.com/";
  host.OnSurfaceNavigationState(4, s);
  host.OnSurfaceFailed(4, DrmInvarFailure::kBrowserExited);
  log.Run();
  check(d.heard.size() == 1 && d.heard[0] == "activated 4", "what was in flight is dropped after the detach");
  check(log.destroyed && !host.IsAlive(), "destroyed synchronously inside the delegate's call");
  check(log.calls.size() >= 2 && log.calls[log.calls.size() - 2] == "close" && log.calls.back() == "destroy",
        "its open closed by name before the surface is destroyed");
  const size_t calls = log.calls.size();
  host.DetachAndDestroy();
  host.SetVisible(true);
  host.Navigate("https://example.com/");
  host.OnSurfaceActivated(4, true, "");
  log.Run();
  check(log.calls.size() == calls && d.heard.size() == 1, "a detached host does nothing and tells nothing");
}

void TestFailureBeforeAndAfterActivation() {
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(2, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceFailed(2, DrmInvarFailure::kBrowserExited);
    host.OnSurfaceActivated(2, true, "");
    log.Run();
    check(d.heard.size() == 1 && d.heard[0] == "failed 2 web_view_exited",
          "gone before its first page: one activation failure, no crash");
    check(!host.IsAlive(), "dead after a failed activation");
  }
  {
    // An activation the surface itself failed, and its web view ending after: never a crash.
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(2, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceActivated(2, false, "no_system_web_view");
    log.Run();
    host.OnSurfaceFailed(2, DrmInvarFailure::kBrowserExited);
    DrmNavigationState s;
    s.url = "https://www.netflix.com/";
    host.OnSurfaceNavigationState(2, s);
    host.OnSurfaceActivated(2, true, "");
    log.Run();
    check(d.heard.size() == 1 && d.heard[0] == "failed 2 no_system_web_view",
          "after a failed activation nothing more is told: no crash, no state, no second result");
    check(!host.IsAlive(), "dead after a failed activation");
    const size_t calls = log.calls.size();
    host.Navigate("https://www.netflix.com/browse");
    check(log.calls.size() == calls, "and no navigation is forwarded");
  }
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(2, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceActivated(2, true, "");
    host.OnSurfaceFailed(2, DrmInvarFailure::kBrowserExited);
    host.OnSurfaceFailed(2, DrmInvarFailure::kBrowserExited);
    log.Run();
    check(d.heard.size() == 2 && d.heard[1] == "crashed 2", "one crash after activation");
    check(!host.IsAlive(), "dead after a crash");
    const size_t calls = log.calls.size();
    host.Reload(false);
    check(log.calls.size() == calls, "a dead host forwards no navigation");
    DrmContainerBounds b;
    b.width = 320;
    b.height = 240;
    b.corner_radius_dip = 0;
    host.SetBounds(b);
    host.SetVisible(true);
    host.SetMuted(true);
    host.Focus();
    check(log.calls.size() == calls, "nor a place, a corner, or anything else: it only waits to be detached");
  }
}

void TestCookiesStayWhereTheyBelong() {
  // A Profile's container: its own kept partition, the Profile's cookies seeded.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    DrmContainerCreateParams p = Params(1, ProfileStorage("Profile 1"));
    p.initial_cookies.push_back(Cookie("id"));
    check(host.Attach(&g_parent, p, &d), "attached");
    check(log.opens.size() == 1 && log.opens[0].persistent &&
              log.opens[0].partition == "zan-drm-profile-Profile.201",
          "the Profile's partition, kept on the device");
    check(log.opens[0].cookies.size() == 1, "the Profile's cookies go in with the open");
    host.OnSurfaceCookies(1, "https://www.netflix.com/", {Cookie("id")});
    log.Run();
    check(d.cookie_reports == 1, "a Profile's container reports its cookies back");
  }
  check(DrmContainerPartitionForProfile("Profile 1") != DrmContainerPartitionForProfile("Profile.201") &&
            DrmContainerPartitionForProfile("a/b") != DrmContainerPartitionForProfile("a.2fb"),
        "two Profile ids never share a partition");
  // Incognito: a partition of its own that is not kept, nothing in, nothing out.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    const DrmStoragePolicy otr = ComputeDrmStoragePolicy(true, "Profile 1");
    check(host.Attach(&g_parent, Params(1, otr), &d), "attached");
    check(!log.opens[0].persistent && log.opens[0].partition.rfind("zan-drm-private-", 0) == 0,
          "incognito: this host's own partition, never kept, not the Profile's");
    check(log.opens[0].cookies.empty(), "incognito: no cookie goes in");
    log.Run();
    host.OnSurfaceCookies(1, "https://www.netflix.com/", {Cookie("id")});
    check(log.tasks.empty(), "incognito: a cookie report is not even queued");
    log.Run();
    check(d.cookie_reports == 0, "incognito: no cookie comes out");
  }
  {
    Log a_log;
    Log b_log;
    Delegate d;
    DrmInvarContainerHost a(std::make_unique<FakeSurface>(&a_log));
    DrmInvarContainerHost b(std::make_unique<FakeSurface>(&b_log));
    const DrmStoragePolicy otr = ComputeDrmStoragePolicy(true, "");
    check(a.Attach(&g_parent, Params(1, otr), &d) && b.Attach(&g_parent, Params(1, otr), &d), "attached");
    check(a_log.opens[0].partition != b_log.opens[0].partition, "two private containers share no partition");
  }
  // A caller that hands cookies to a store that may not take them is refused outright.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    DrmContainerCreateParams p = Params(1, ComputeDrmStoragePolicy(true, "Profile 1"));
    p.initial_cookies.push_back(Cookie("id"));
    check(!host.Attach(&g_parent, p, &d), "cookies for a store that may not take them: refused");
    check(log.calls.empty(), "nothing created");
  }
  // A Profile whose id is unknown is never kept, even if the policy says so: it is treated as incognito.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(1, ProfileStorage("")), &d), "attached");
    check(log.opens.size() == 1 && !log.opens[0].persistent && log.opens[0].partition.rfind("zan-drm-private-", 0) == 0,
          "no Profile id: a store of its own that is not kept");
    host.DetachAndDestroy();
    check(log.calls.back() == "drop " + log.opens[0].partition, "and dropped when it closes");
  }
}

// Closing in order: the view, then a store that is not kept, and never a Profile's.
void TestWhatIsLeftBehindWhenItCloses() {
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(1, DrmStoragePolicy{}), &d), "a private container attaches");
    check(log.opens.size() == 1 && !log.opens[0].persistent, "on a store that is not kept");
    const std::string name = log.opens[0].partition;
    host.DetachAndDestroy();
    const size_t n = log.calls.size();
    check(n >= 3 && log.calls[n - 3] == "close" && log.calls[n - 2] == "destroy" && log.calls[n - 1] == "drop " + name,
          "closing it closes the view, then drops that store, in that order");
    host.DetachAndDestroy();
    check(log.Count("drop ") == 1 && log.Count("destroy") == 1, "once");
  }
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(1, ProfileStorage("p")), &d) && log.opens[0].persistent, "a Profile's container");
    host.OnSurfaceFailed(1, DrmInvarFailure::kBrowserExited);
    log.Run();
    host.DetachAndDestroy();
    check(log.Count("drop ") == 0 && log.calls.back() == "destroy",
          "a Profile's store is never dropped, whatever ended its container: its sign-ins are there when it is opened again");
  }
  {
    Log log;
    log.create_ok = false;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(!host.Attach(&g_parent, Params(1, DrmStoragePolicy{}), &d), "nothing created");
    host.DetachAndDestroy();
    check(log.Count("drop ") == 0 && log.Count("close") == 0, "nothing opened, nothing closed by name or dropped");
  }
  // Two private containers open at once, however their hosts were made: closing one drops its own store only.
  {
    Log a_log;
    Log b_log;
    Delegate d;
    DrmInvarContainerHost a(std::make_unique<FakeSurface>(&a_log));
    DrmInvarContainerHost b(std::make_unique<FakeSurface>(&b_log));
    check(a.Attach(&g_parent, Params(1, DrmStoragePolicy{}), &d) && b.Attach(&g_parent, Params(1, DrmStoragePolicy{}), &d),
          "attached");
    a.DetachAndDestroy();
    check(a_log.calls.back() == "drop " + a_log.opens[0].partition && a_log.opens[0].partition != b_log.opens[0].partition &&
              b_log.Count("drop ") == 0,
          "the one still open keeps its store");
  }
  // The names of stores that are not kept: the function takes the number itself, never one twice.
  std::vector<std::string> names;
  for (int i = 0; i < 64; ++i) {
    const DrmContainerPartition p = DrmContainerPartitionFor(i % 2 ? DrmStoragePolicy{} : ComputeDrmStoragePolicy(true, "p"));
    check(!p.persistent, "not kept");
    for (const std::string& seen : names) {
      check(seen != p.name, "a name is never given twice");
    }
    names.push_back(p.name);
  }
  // `persistent` alone says a store may be kept: a policy written by hand that is not persistent and yet names a
  // Profile (none is computed so) never gets that Profile's store.
  {
    DrmStoragePolicy odd;
    odd.profile_storage_id = "p";
    const DrmContainerPartition p = DrmContainerPartitionFor(odd);
    check(!p.persistent && p.name != DrmContainerPartitionForProfile("p") && p.name.rfind("zan-drm-private-", 0) == 0,
          "not persistent, though it names a Profile: a private store, not the Profile's");
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log));
    check(host.Attach(&g_parent, Params(1, odd), &d) && !log.opens[0].persistent &&
              log.opens[0].partition != DrmContainerPartitionForProfile("p"),
          "and its container opens on one");
    host.DetachAndDestroy();
    check(log.calls.back() == "drop " + log.opens[0].partition, "dropped when it closes");
  }
  // A Profile's name is its own each time, and no private name is ever one.
  check(DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).name ==
            DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).name &&
            DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).persistent,
        "a Profile's store: the same name every time, kept");
}

}  // namespace

int main() {
  TestWhatIsLeftBehindWhenItCloses();
  TestAttachRefusals();
  TestActivationOnceAndNeverInsideACall();
  TestNothingAfterDetachAndDetachInsideACallback();
  TestFailureBeforeAndAfterActivation();
  TestCookiesStayWhereTheyBelong();
  std::cout << "DRM_CONTAINER_HOST_INVAR_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def main() -> int:
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    name = "drm_container_host_invar_probe" + (".exe" if platform.system() == "Windows" else "")
    with tempfile.TemporaryDirectory(prefix="zan_drm_container_host_invar_probe_") as tmp:
        out = _compile_and_run(
            PROBE_SRC,
            name,
            tmp_dir=pathlib.Path(tmp),
            include_overlay=True,
            include_dirs=[ZAN_DIR],
            extra_flags=extra_flags,
            capture_output=True,
            cxx=compiler,
        ).strip()
    print(out)
    assert "DRM_CONTAINER_HOST_INVAR_PASS" in out, f"unexpected output: {out!r}"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
