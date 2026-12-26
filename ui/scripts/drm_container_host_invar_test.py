#!/usr/bin/env python3
"""Offline C++20 test of the shared Invar Mixed DRM Tab container host in
zan_drm_container_host_invar.h across both Windows (`kWebView2`) and macOS
(`kWebKitFairPlay`) backends against a fake surface: that it keeps the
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
#include <chrono>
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
  void ReadCookiesForUrl(uint64_t, uint64_t, std::string_view, bool, std::string_view) override {}
  void DeleteCookies(uint64_t, uint64_t, std::string_view, bool, const std::vector<DrmCookieRecord>&) override {}
  void WriteCookies(uint64_t, uint64_t, std::string_view, bool, const std::vector<DrmCookieRecord>&) override {}
  void Unsupported(uint32_t what) override { log_->calls.push_back("unsupported " + std::to_string(what)); }
  void Post(std::function<void()> task) override { log_->tasks.push_back(std::move(task)); }

 private:
  Log* log_;
};

struct Delegate final : DrmContainerHostDelegate {
  std::vector<std::string> heard;
  std::vector<bool> focus_events;
  std::vector<bool> audible_states;
  std::vector<DrmHostShortcut> shortcuts;
  DrmContainerHost* detach_on_activated = nullptr;
  DrmContainerHost* detach_on_failed = nullptr;
  int cookie_reports = 0;

  void OnDrmContainerActivated(uint64_t generation) override {
    heard.push_back("activated " + std::to_string(generation));
    if (detach_on_activated) {
      detach_on_activated->DetachAndDestroy();
    }
  }
  void OnDrmContainerActivationFailed(uint64_t generation, std::string_view reason) override {
    heard.push_back("failed " + std::to_string(generation) + " " + std::string(reason));
    if (detach_on_failed) {
      detach_on_failed->DetachAndDestroy();
    }
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    heard.push_back("crashed " + std::to_string(generation));
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& state) override {
    audible_states.push_back(state.is_audible);
    heard.push_back("state " + state.url + " " + state.title);
  }
  void OnDrmHostShortcut(DrmHostShortcut shortcut) override {
    shortcuts.push_back(shortcut);
    heard.push_back("shortcut");
  }
  void OnDrmCookiesChanged(std::string_view page_url, std::vector<DrmCookieRecord> cookies) override {
    ++cookie_reports;
    heard.push_back("cookies " + std::string(page_url) + " " + std::to_string(cookies.size()));
  }
  void OnDrmContainerFocusChanged(bool focused) override {
    focus_events.push_back(focused);
    heard.push_back("focus");
  }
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
  check(kDrmInvarBlocksRuntimeReady ==
            (kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus | kDrmInvarNoBackForward |
             kDrmInvarNoRendererCrash | kDrmInvarNoShortcuts | kDrmInvarNoUnspecifiedSameSite |
             kDrmInvarNoCookieReport | kDrmInvarNoCookieReconcile) &&
            (kDrmInvarUnsupported & kDrmInvarBlocksRuntimeReady) == kDrmInvarBlocksRuntimeReady,
        "and hidden loading, muting, focus, back/forward, a page's crash, shortcuts and cookies (the initial ones "
        "written as they are, an unspecified SameSite among them, the others deleted and read back, and their "
        "changes reported) are what runtime readiness requires: seven required items in nine bits, all still undone");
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
  // Default unsupported mask keeps ReportsCookies()==false, so OnSurfaceCookiesChanged is dropped.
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
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    check(!host.ReportsCookies(), "default unsupported mask keeps ReportsCookies() false");
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {Cookie("id")});
    check(log.tasks.empty(), "default ReportsCookies()==false drops report before queuing");
    log.Run();
    check(d.cookie_reports == 0, "no cookie reported while ReportsCookies() is false");
  }
  // When cookie reporting is enabled and container is active, well-formed cookies are reported;
  // malformed cookies (e.g. leading dot domain) and non-active state are dropped whole.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebView2,
                               kDrmInvarUnsupported & ~kDrmInvarNoCookieReport);
    DrmContainerCreateParams p = Params(1, ProfileStorage("Profile 1"));
    p.initial_cookies.push_back(Cookie("id"));
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {Cookie("id")});
    log.Run();
    check(d.cookie_reports == 0, "dropped before kActive");
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    DrmCookieRecord bad = Cookie("id");
    bad.domain = ".netflix.com";
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {bad});
    check(log.tasks.empty(), "malformed cookie list dropped before queuing");
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {Cookie("id")});
    log.Run();
    check(d.cookie_reports == 1, "a Profile's container reports its cookies back when active");
  }
  check(DrmContainerPartitionForProfile("Profile 1") != DrmContainerPartitionForProfile("Profile.201") &&
            DrmContainerPartitionForProfile("a/b") != DrmContainerPartitionForProfile("a.2fb"),
        "two Profile ids never share a partition");
  // Incognito: a partition of its own that is not kept, nothing in, nothing out.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebView2,
                               kDrmInvarUnsupported & ~kDrmInvarNoCookieReport);
    const DrmStoragePolicy otr = ComputeDrmStoragePolicy(true, "Profile 1");
    check(host.Attach(&g_parent, Params(1, otr), &d), "attached");
    check(!log.opens[0].persistent && log.opens[0].partition.rfind("zan-drm-private-", 0) == 0,
          "incognito: this host's own partition, never kept, not the Profile's");
    check(log.opens[0].cookies.empty(), "incognito: no cookie goes in");
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {Cookie("id")});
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
    const size_t n = log.calls.size();
    check(n >= 3 && log.calls[n - 3] == "close" &&
              log.calls[n - 2] == "drop " + log.opens[0].partition &&
              log.calls[n - 1] == "destroy",
          "and dropped before destroy when it closes");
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
    check(n >= 3 && log.calls[n - 3] == "close" && log.calls[n - 2] == "drop " + name &&
              log.calls[n - 1] == "destroy",
          "closing it closes the view, drops that store, then destroys the surface, in that order");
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
    const size_t n = log.calls.size();
    check(n >= 2 && log.Count("drop ") == 0 && log.calls[n - 2] == "close" &&
              log.calls[n - 1] == "destroy",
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
    const size_t an = a_log.calls.size();
    check(an >= 3 && a_log.calls[an - 3] == "close" &&
              a_log.calls[an - 2] == "drop " + a_log.opens[0].partition &&
              a_log.calls[an - 1] == "destroy" &&
              a_log.opens[0].partition != b_log.opens[0].partition &&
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
    const size_t n = log.calls.size();
    check(n >= 3 && log.calls[n - 3] == "close" &&
              log.calls[n - 2] == "drop " + log.opens[0].partition &&
              log.calls[n - 1] == "destroy",
          "dropped before destroy when it closes");
  }
  // A Profile's name is its own each time, and no private name is ever one.
  check(DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).name ==
            DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).name &&
            DrmContainerPartitionFor(ComputeDrmStoragePolicy(false, "p")).persistent,
        "a Profile's store: the same name every time, kept");
}

struct CookieSurfaceLog {
  Log base;
  struct ReadCall {
    uint64_t generation = 0;
    uint64_t req_id = 0;
    std::string partition;
    bool persistent = false;
    std::string url;
  };
  struct MutateCall {
    uint64_t generation = 0;
    uint64_t req_id = 0;
    std::string partition;
    bool persistent = false;
    std::vector<DrmCookieRecord> cookies;
  };
  std::vector<ReadCall> reads;
  std::vector<MutateCall> deletes;
  std::vector<MutateCall> writes;
  std::vector<uint64_t> closed_generations;
};

class CookieFakeSurface final : public DrmInvarSurface {
 public:
  explicit CookieFakeSurface(CookieSurfaceLog* log) : log_(log) {}
  bool Create(void*) override {
    log_->base.calls.push_back("create");
    return log_->base.create_ok;
  }
  void Destroy() override {
    log_->base.calls.push_back("destroy");
    log_->base.destroyed = true;
  }
  void Place(const DrmContainerBounds& b, bool visible) override {
    log_->base.calls.push_back("place " + std::to_string(b.width) + "x" +
                               std::to_string(b.height) + (visible ? " shown" : " hidden"));
  }
  void Open(const DrmInvarOpen& open) override {
    log_->base.calls.push_back("open " + open.partition);
    log_->base.opens.push_back(open);
  }
  void Close(uint64_t generation) override {
    log_->base.calls.push_back("close");
    log_->closed_generations.push_back(generation);
  }
  void DropPartition(std::string_view partition) override {
    log_->base.calls.push_back("drop " + std::string(partition));
  }
  void Command(uint64_t, DrmInvarCommand command, std::string_view url, double number) override {
    log_->base.calls.push_back("command " + std::to_string(static_cast<int>(command)) + " " +
                               std::string(url) + " " + std::to_string(static_cast<int>(number * 100)));
  }
  void ReadCookiesForUrl(uint64_t generation,
                         uint64_t req_id,
                         std::string_view partition,
                         bool persistent,
                         std::string_view url) override {
    log_->base.calls.push_back("read_cookies " + std::to_string(req_id));
    log_->reads.push_back({generation, req_id, std::string(partition), persistent, std::string(url)});
  }
  void DeleteCookies(uint64_t generation,
                     uint64_t req_id,
                     std::string_view partition,
                     bool persistent,
                     const std::vector<DrmCookieRecord>& cookies) override {
    log_->base.calls.push_back("delete_cookies " + std::to_string(req_id));
    log_->deletes.push_back({generation, req_id, std::string(partition), persistent, cookies});
  }
  void WriteCookies(uint64_t generation,
                    uint64_t req_id,
                    std::string_view partition,
                    bool persistent,
                    const std::vector<DrmCookieRecord>& cookies) override {
    log_->base.calls.push_back("write_cookies " + std::to_string(req_id));
    log_->writes.push_back({generation, req_id, std::string(partition), persistent, cookies});
  }
  void Unsupported(uint32_t what) override { log_->base.calls.push_back("unsupported " + std::to_string(what)); }
  void Post(std::function<void()> task) override { log_->base.tasks.push_back(std::move(task)); }

 private:
  CookieSurfaceLog* log_;
};

DrmContainerCreateParams ParamsFor(DrmContainerBackend backend,
                                   uint64_t generation,
                                   const DrmStoragePolicy& storage) {
  DrmContainerCreateParams p = Params(generation, storage);
  p.backend = backend;
  return p;
}

DrmContainerCreateParams MacParams(uint64_t generation, const DrmStoragePolicy& storage) {
  return ParamsFor(DrmContainerBackend::kWebKitFairPlay, generation, storage);
}

DrmCookieRecord SecureCookie(std::string_view name, std::string_view value) {
  DrmCookieRecord c;
  c.name = std::string(name);
  c.value = std::string(value);
  c.domain = "netflix.com";
  c.path = "/";
  c.secure = true;
  c.http_only = true;
  c.same_site = DrmSameSite::kLax;
  return c;
}

void TestMacBackendAndRuntimeReadyMask() {
  // macOS unsupported mask keeps all unverified blocking bits set and blocks
  // runtime readiness (hidden load, mute, focus, renderer crash, shortcuts,
  // back/forward, and cookies).
  const uint32_t kFourUnverifiedBits =
      kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
      kDrmInvarNoRendererCrash;
  check((kDrmInvarMacUnsupported & kDrmInvarBlocksRuntimeReady) ==
            kDrmInvarBlocksRuntimeReady,
        "macOS mask keeps all runtime-readiness blocking bits set");
  check((kDrmInvarMacUnsupported & kFourUnverifiedBits) == kFourUnverifiedBits,
        "macOS mask keeps unverified hidden-load, mute, focus, and renderer-crash bits set");
  check((kDrmInvarMacUnsupported & kDrmInvarNoShortcuts) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoBackForward) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoCookieReport) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoCookieReconcile) != 0,
        "macOS mask keeps shortcuts, back/forward and cookie bits set");
  check(kDrmInvarMacUnsupported == kDrmInvarUnsupported,
        "macOS mask remains conservative until end-to-end verified");

  // Reject wrong backends.
  Delegate d;
  {
    Log log;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    check(host.backend() == DrmContainerBackend::kWebKitFairPlay, "macOS backend reported");
    check(host.unsupported() == kDrmInvarMacUnsupported, "macOS unsupported mask reported");
    check(!host.ReportsCookies(), "ReportsCookies false while kDrmInvarNoCookieReport is set");
    check(!host.Attach(&g_parent, Params(1, ProfileStorage("p")), &d),
          "macOS host refuses kWebView2 params");
    DrmContainerCreateParams native = MacParams(1, ProfileStorage("p"));
    native.backend = DrmContainerBackend::kChromiumNative;
    check(!host.Attach(&g_parent, native, &d), "macOS host refuses kChromiumNative params");
    check(log.calls.empty(), "refused attaches create nothing");
  }
  {
    Log log;
    DrmInvarContainerHost bad(std::make_unique<FakeSurface>(&log),
                              DrmContainerBackend::kChromiumNative, 0);
    DrmContainerCreateParams native = MacParams(1, ProfileStorage("p"));
    native.backend = DrmContainerBackend::kChromiumNative;
    check(!bad.Attach(&g_parent, native, &d), "host constructed with kChromiumNative refuses Attach");
  }

  // Default macOS mask reports hidden load and initial mute as unsupported until verified.
  {
    Log log;
    Delegate d2;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    DrmContainerCreateParams p = MacParams(3, ProfileStorage("p"));
    p.initially_visible = false;
    p.initially_muted = true;
    check(host.Attach(&g_parent, p, &d2), "macOS hidden attach succeeds");
    check(log.NotDone(kDrmInvarNoHiddenLoad) == 1 && log.NotDone(kDrmInvarNoMute) == 1,
          "default macOS mask reports hidden load and initial mute as unsupported");
    check(log.opens.size() == 1 && log.opens[0].initially_muted, "initially_muted passed to Open");
    host.OnSurfaceActivated(3, true, "");
    log.Run();
    check(d2.heard.size() == 1 && d2.heard[0] == "activated 3", "macOS activates while hidden");
    host.DetachAndDestroy();
    const size_t n = log.calls.size();
    check(n >= 2 && log.Count("drop ") == 0 && log.calls[n - 2] == "close" &&
              log.calls[n - 1] == "destroy",
          "persistent macOS container closes then destroys and never drops its Profile partition");
  }

  // Incognito macOS container drops its private partition on close.
  {
    Log log;
    Delegate d3;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    check(host.Attach(&g_parent, MacParams(4, ComputeDrmStoragePolicy(true, "p")), &d3),
          "incognito macOS attach succeeds");
    const std::string part = log.opens[0].partition;
    check(!log.opens[0].persistent && part.rfind("zan-drm-private-", 0) == 0, "private partition");
    host.DetachAndDestroy();
    const size_t n = log.calls.size();
    check(n >= 3 && log.calls[n - 3] == "close" && log.calls[n - 2] == "drop " + part &&
              log.calls[n - 1] == "destroy",
          "incognito macOS container closes, drops partition, then destroys");
  }
}

void TestMuteFocusAndAudibleWhenSupported(DrmContainerBackend backend) {
  Log log;
  Delegate d;
  const uint32_t caps =
      kDrmInvarMacUnsupported &
      ~(kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
        kDrmInvarNoRendererCrash | kDrmInvarNoAudible);
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend, caps);
  DrmContainerCreateParams p = ParamsFor(backend, 10, ProfileStorage("p"));
  p.initially_visible = false;
  p.initially_muted = true;
  check(host.Attach(&g_parent, p, &d), "attached");
  check(host.muted_for_test(), "initially muted");

  // Deduplication and command dispatch for mute.
  const size_t before_mute = log.calls.size();
  host.SetMuted(true);
  check(log.calls.size() == before_mute, "duplicate SetMuted(true) is a no-op");
  host.SetMuted(false);
  check(!host.muted_for_test() && log.calls.back() == "command 7  0", "unmute sends kMute 0");
  const size_t after_unmute = log.calls.size();
  host.SetMuted(false);
  check(log.calls.size() == after_unmute, "duplicate SetMuted(false) is a no-op");
  host.SetMuted(true);
  check(host.muted_for_test() && log.calls.back() == "command 7  100", "mute sends kMute 1");

  // Focus before activation or while hidden does nothing and drops focus=true events.
  const size_t before_focus = log.calls.size();
  host.Focus();
  check(log.calls.size() == before_focus, "Focus() before activation does nothing");
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(d.focus_events.empty(), "focus=true before activation dropped");

  host.OnSurfaceActivated(10, true, "");
  log.Run();
  host.Focus();
  check(log.calls.size() == before_focus, "Focus() while hidden does nothing");
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(d.focus_events.empty(), "focus=true while hidden dropped");

  // Shown and active: Focus() sends kFocus; focus changes deduplicate; SetVisible(false) clears silently.
  host.SetVisible(true);
  host.Focus();
  check(log.calls.back() == "command 8  0", "Focus() sends kFocus when active and visible");
  host.OnSurfaceFocusChanged(10, true);
  host.OnSurfaceFocusChanged(10, true);
  host.OnSurfaceFocusChanged(10, false);
  host.OnSurfaceFocusChanged(10, false);
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(d.focus_events.size() == 3 && d.focus_events[0] && !d.focus_events[1] && d.focus_events[2],
        "focus changes forwarded and deduplicated");

  // Hiding clears focused_ silently without calling OnDrmContainerFocusChanged(false).
  host.SetVisible(false);
  check(d.focus_events.size() == 3, "SetVisible(false) does not emit focus=false");
  host.OnSurfaceFocusChanged(10, false);
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(d.focus_events.size() == 3, "hidden focus events dropped / deduplicated");

  // Showing again and regaining focus MUST report focus=true again.
  host.SetVisible(true);
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(d.focus_events.size() == 4 && d.focus_events[3],
        "after hide/show, focus=true is reported again");

  // Audible bit cleared: is_audible is preserved.
  DrmNavigationState st;
  st.url = "https://www.netflix.com/watch/1";
  st.is_audible = true;
  host.OnSurfaceNavigationState(10, st);
  log.Run();
  check(d.audible_states.size() == 1 && d.audible_states[0],
        "is_audible preserved when kDrmInvarNoAudible is cleared");

  // Renderer crash after activation clears focus, reports crash, and dead-state blocks SetMuted/Focus.
  host.OnSurfaceFailed(10, DrmInvarFailure::kRendererExited);
  log.Run();
  check(!host.IsAlive() && d.heard.back() == "crashed 10", "kRendererExited while active reports crash");
  const size_t after_crash = log.calls.size();
  host.SetMuted(false);
  host.Focus();
  host.OnSurfaceFocusChanged(10, true);
  log.Run();
  check(log.calls.size() == after_crash && d.focus_events.size() == 4,
        "dead host ignores SetMuted, Focus, and late focus callbacks");
}

void TestRendererExitedDuringActivation(DrmContainerBackend backend) {
  Log log;
  Delegate d;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                             backend,
                             kDrmInvarMacUnsupported);
  check(host.Attach(&g_parent, ParamsFor(backend, 12, ProfileStorage("p")), &d), "attached");
  host.OnSurfaceFailed(12, DrmInvarFailure::kRendererExited);
  log.Run();
  check(!host.IsAlive() && d.heard.size() == 1 && d.heard[0] == "failed 12 renderer_exited",
        "kRendererExited during activation fails with renderer_exited");
}

void TestShortcutClassifiersAndActiveGating() {
  // Windows AltGr protection: any key with alt=true returns kNone.
  check(ClassifyWindowsDrmKey("e", true, false, true) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("w", true, false, true) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("Tab", true, false, true) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("F5", false, false, true) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("PageDown", true, false, true) == DrmHostShortcut::kNone,
        "Windows AltGr / Alt combinations always stay with page");
  // Windows 1-char & named-key whitelist.
  check(ClassifyWindowsDrmKey("w", true, false, false) == DrmHostShortcut::kCloseTab &&
            ClassifyWindowsDrmKey("t", true, false, false) == DrmHostShortcut::kNewTab &&
            ClassifyWindowsDrmKey("l", true, false, false) == DrmHostShortcut::kFocusLocation &&
            ClassifyWindowsDrmKey("r", true, false, false) == DrmHostShortcut::kReload &&
            ClassifyWindowsDrmKey("r", true, true, false) == DrmHostShortcut::kReloadBypassCache &&
            ClassifyWindowsDrmKey("=", true, false, false) == DrmHostShortcut::kZoomIn &&
            ClassifyWindowsDrmKey("-", true, false, false) == DrmHostShortcut::kZoomOut &&
            ClassifyWindowsDrmKey("0", true, false, false) == DrmHostShortcut::kZoomReset &&
            ClassifyWindowsDrmKey("w", false, false, false) == DrmHostShortcut::kNone,
        "Windows 1-char keys delegate to ClassifyDrmHostShortcut");
  check(ClassifyWindowsDrmKey("Tab", false, false, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("Tab", false, true, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("Tab", true, false, false) == DrmHostShortcut::kNextTab &&
            ClassifyWindowsDrmKey("Tab", true, true, false) == DrmHostShortcut::kPrevTab &&
            ClassifyWindowsDrmKey("F5", false, false, false) == DrmHostShortcut::kReload &&
            ClassifyWindowsDrmKey("F5", false, true, false) == DrmHostShortcut::kReloadBypassCache &&
            ClassifyWindowsDrmKey("F5", true, false, false) == DrmHostShortcut::kReloadBypassCache &&
            ClassifyWindowsDrmKey("F5", true, true, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("PageDown", true, false, false) == DrmHostShortcut::kNextTab &&
            ClassifyWindowsDrmKey("PageUp", true, false, false) == DrmHostShortcut::kPrevTab &&
            ClassifyWindowsDrmKey("PageDown", false, false, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("PageDown", true, true, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("Escape", false, false, false) == DrmHostShortcut::kNone &&
            ClassifyWindowsDrmKey("", true, false, false) == DrmHostShortcut::kNone,
        "Windows named-key whitelist");

  // macOS classifier.
  check(ClassifyMacDrmKey("w", true, false, false, false) == DrmHostShortcut::kCloseTab &&
            ClassifyMacDrmKey("t", true, false, false, false) == DrmHostShortcut::kNewTab &&
            ClassifyMacDrmKey("l", true, false, false, false) == DrmHostShortcut::kFocusLocation &&
            ClassifyMacDrmKey("r", true, false, false, false) == DrmHostShortcut::kReload &&
            ClassifyMacDrmKey("r", true, false, true, false) == DrmHostShortcut::kReloadBypassCache &&
            ClassifyMacDrmKey("+", true, false, true, false) == DrmHostShortcut::kZoomIn &&
            ClassifyMacDrmKey("-", true, false, false, false) == DrmHostShortcut::kZoomOut &&
            ClassifyMacDrmKey("0", true, false, false, false) == DrmHostShortcut::kZoomReset &&
            ClassifyMacDrmKey("Tab", false, true, false, false) == DrmHostShortcut::kNextTab &&
            ClassifyMacDrmKey("Tab", false, true, true, false) == DrmHostShortcut::kPrevTab &&
            ClassifyMacDrmKey("\t", false, true, false, false) == DrmHostShortcut::kNextTab &&
            ClassifyMacDrmKey("\t", false, true, true, false) == DrmHostShortcut::kPrevTab &&
            ClassifyMacDrmKey("\t", true, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("\t", true, false, true, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("\x19", false, true, true, false) == DrmHostShortcut::kPrevTab &&
            ClassifyMacDrmKey("\x19", false, true, false, false) == DrmHostShortcut::kPrevTab &&
            ClassifyMacDrmKey("\x19", true, false, true, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("\x19", true, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("\x19", false, true, false, true) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("\x19", false, true, true, true) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", false, true, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", true, true, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", true, false, false, true) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("F5", false, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("Tab", false, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("", true, false, false, false) == DrmHostShortcut::kNone,
        "macOS shortcut classifier");
  // Non-Latin layout contract on macOS: multi-byte Cyrillic 'ц' (U+0446, UTF-8
  // 0xD1 0x86) returns kNone, while the physical key's normalized Latin 'w' +
  // Cmd returns kCloseTab.
  check(ClassifyMacDrmKey("\xD1\x86", true, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", true, false, false, false) == DrmHostShortcut::kCloseTab,
        "macOS non-Latin key returns kNone while normalized Latin key with Cmd classifies");

  // OnSurfaceShortcut only forwards when phase_ == kActive (both backends).
  for (const DrmContainerBackend backend :
       {DrmContainerBackend::kWebView2, DrmContainerBackend::kWebKitFairPlay}) {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               backend,
                               kDrmInvarMacUnsupported & ~kDrmInvarNoShortcuts);
    check(host.Attach(&g_parent, ParamsFor(backend, 15, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceShortcut(15, DrmHostShortcut::kCloseTab);
    log.Run();
    check(d.shortcuts.empty(), "shortcut dropped before activation");
    host.OnSurfaceActivated(15, true, "");
    log.Run();
    host.OnSurfaceShortcut(15, DrmHostShortcut::kNone);
    host.OnSurfaceShortcut(15, DrmHostShortcut::kCloseTab);
    log.Run();
    check(d.shortcuts.size() == 1 && d.shortcuts[0] == DrmHostShortcut::kCloseTab,
          "shortcut forwarded once active");
  }
}

void TestRuntimeCookieReportGating(DrmContainerBackend backend) {
  // ReportsCookies() false: OnSurfaceCookiesChanged is dropped.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               backend,
                               kDrmInvarMacUnsupported);
    check(!host.ReportsCookies(), "cookie report off");
    check(host.Attach(&g_parent, ParamsFor(backend, 1, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {SecureCookie("sid", "1")});
    log.Run();
    check(d.cookie_reports == 0, "dropped when ReportsCookies() is false");
  }
  // ReportsCookies() true: dropped before Open (during cookie reconciliation).
  {
    CookieSurfaceLog log;
    Delegate d;
    const uint32_t with_cookies =
        kDrmInvarMacUnsupported & ~(kDrmInvarNoCookieReport | kDrmInvarNoCookieReconcile);
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    check(host.Attach(&g_parent, ParamsFor(backend, 2, ProfileStorage("p")), &d), "attached");
    check(log.base.opens.empty(), "Open not sent yet");
    host.OnSurfaceCookiesChanged(2, "https://www.netflix.com/", {SecureCookie("sid", "1")});
    check(log.base.tasks.empty(), "OnSurfaceCookiesChanged dropped before Open");
    log.base.Run();
    check(d.cookie_reports == 0, "no cookie reported before Open");
  }
  // ReportsCookies() true: requires kActive, writeback policy, and well-formed cookies.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               backend,
                               kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport);
    check(host.ReportsCookies(), "cookie report on");
    check(host.Attach(&g_parent, ParamsFor(backend, 1, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {SecureCookie("sid", "1")});
    log.Run();
    check(d.cookie_reports == 0, "dropped while still activating");
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    DrmCookieRecord bad = SecureCookie("sid", "1");
    bad.domain = ".netflix.com";
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {bad});
    log.Run();
    check(d.cookie_reports == 0, "malformed cookie list dropped whole");
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {SecureCookie("sid", "1")});
    log.Run();
    check(d.cookie_reports == 1, "valid runtime cookie report forwarded when active");
  }
}

void TestOpenReportCookiesReloadBypassAndHideReport(DrmContainerBackend backend) {
  // 1. DrmInvarOpen::report_cookies reflects ReportsCookies() && allow_cookie_writeback.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               backend,
                               kDrmInvarMacUnsupported);
    check(host.Attach(&g_parent, ParamsFor(backend, 30, ProfileStorage("p")), &d), "attached");
    check(log.opens.size() == 1 && !log.opens[0].report_cookies,
          "report_cookies false when kDrmInvarNoCookieReport is set");
  }
  {
    Log log;
    Delegate d;
    const uint32_t report_on = kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend, report_on);
    check(host.Attach(&g_parent, ParamsFor(backend, 31, ProfileStorage("p")), &d), "attached");
    check(log.opens.size() == 1 && log.opens[0].report_cookies,
          "report_cookies true for normal Profile when ReportsCookies() is true");
  }
  {
    Log log;
    Delegate d;
    const uint32_t report_on = kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend, report_on);
    check(host.Attach(&g_parent, ParamsFor(backend, 32, ComputeDrmStoragePolicy(true, "p")), &d),
          "attached OTR");
    check(log.opens.size() == 1 && !log.opens[0].report_cookies,
          "report_cookies false for OTR even when ReportsCookies() is true");
    host.OnSurfaceActivated(32, true, "");
    log.Run();
    host.SetVisible(false);
    check(log.Count("command 10 ") == 0,
          "OTR SetVisible(false) never sends kReportCookies");
  }

  // 2. Reload(true) with vs without kDrmInvarNoBypassCacheReload.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               backend,
                               kDrmInvarMacUnsupported);
    check(host.Attach(&g_parent, ParamsFor(backend, 33, ProfileStorage("p")), &d), "attached");
    host.Reload(true);
    check(log.NotDone(kDrmInvarNoBypassCacheReload) == 1 &&
              log.calls.back() == "command 3  0",
          "Reload(true) with NoBypassCacheReload reports unsupported and sends kReload");
  }
  {
    Log log;
    Delegate d;
    const uint32_t bypass_ok =
        kDrmInvarMacUnsupported & ~kDrmInvarNoBypassCacheReload;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend, bypass_ok);
    check(host.Attach(&g_parent, ParamsFor(backend, 34, ProfileStorage("p")), &d), "attached");
    host.Reload(true);
    check(log.NotDone(kDrmInvarNoBypassCacheReload) == 0 &&
              log.calls.back() == "command 9  0",
          "Reload(true) without NoBypassCacheReload sends kReloadBypassCache");
    host.Reload(false);
    check(log.calls.back() == "command 3  0",
          "Reload(false) still sends kReload");
  }

  // 3. SetVisible(false) sends kReportCookies before hiding only when active & writeback on.
  {
    Log log;
    Delegate d;
    const uint32_t report_on = kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend, report_on);
    check(host.Attach(&g_parent, ParamsFor(backend, 35, ProfileStorage("p")), &d), "attached");
    // While still kActivating: hiding must not send kReportCookies.
    host.SetVisible(false);
    check(log.Count("command 10 ") == 0,
          "SetVisible(false) before activation does not send kReportCookies");
    host.SetVisible(true);
    host.OnSurfaceActivated(35, true, "");
    log.Run();
    // Active + visible + ReportsCookies() + writeback: kReportCookies sent before hide Place.
    host.SetVisible(false);
    const size_t n = log.calls.size();
    check(n >= 2 && log.calls[n - 2] == "command 10  0" &&
              log.calls[n - 1] == "place 800x600 hidden",
          "SetVisible(false) when active sends kReportCookies immediately before hiding");
  }
}

void TestInitialCookieReconciliation(DrmContainerBackend backend) {
  const uint32_t with_cookies =
      kDrmInvarMacUnsupported &
      ~(kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoCookieReport |
        kDrmInvarNoCookieReconcile);
  const DrmCookieRecord stale = SecureCookie("stale", "old");
  const DrmCookieRecord keep = SecureCookie("keep", "v1");
  const DrmCookieRecord fresh = SecureCookie("fresh", "v2");

  // 1. Full 4-step success: read -> delete -> write -> read-back -> Open -> Activate,
  // including pre-open Navigate/Reload(true) not polluting unsupported_used (P2-7) and
  // same-drain premature OnSurfaceActivated/OnSurfaceNavigationState dropped (P2-3).
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 20, ProfileStorage("p"));
    p.initial_cookies = {keep, fresh};
    p.initially_muted = false;
    check(host.Attach(&g_parent, p, &d), "attached");
    check(log.base.opens.empty() && log.reads.size() == 1,
          "Attach starts with ReadCookiesForUrl and does not Open yet");
    check(log.reads[0].url == p.initial_url && log.reads[0].persistent,
          "ReadCookiesForUrl scoped to initial_url and persistent partition");

    // Premature activation, stray navigation state, and wrong req_id are ignored.
    host.OnSurfaceActivated(20, true, "");
    DrmNavigationState stray;
    stray.url = "https://www.netflix.com/watch/1";
    stray.title = "Stray";
    host.OnSurfaceNavigationState(20, stray);
    host.OnSurfaceCookiesRead(20, log.reads[0].req_id + 99, true, {});
    log.base.Run();
    check(d.heard.empty() && log.deletes.empty(),
          "premature activate, pre-open nav state, and wrong req_id ignored");

    // Pre-open mute/bounds/zoom/Navigate/Reload(true) changes: no commands and no
    // Unsupported() pollution before Open; mute & corner_radius go into Open,
    // zoom replays immediately after Open.
    host.SetMuted(true);
    DrmContainerBounds b = p.bounds;
    b.corner_radius_dip = 12;
    host.SetBounds(b);
    host.SetZoomFactor(1.5);
    host.Navigate("https://www.netflix.com/browse");
    host.Reload(true);
    host.Reload(false);
    check(log.base.Count("command ") == 0 && host.unsupported_used() == 0 &&
              log.base.Count("unsupported ") == 0,
          "no surface commands or Unsupported() pollution before Open");

    // Step 1 response + duplicate same req_id -> Step 2 DeleteCookies({stale}) once.
    const uint64_t req1 = log.reads[0].req_id;
    host.OnSurfaceCookiesRead(20, req1, true, {stale, keep});
    host.OnSurfaceCookiesRead(20, req1, true, {stale, keep});
    log.base.Run();
    check(log.deletes.size() == 1 && log.deletes[0].cookies.size() == 1 &&
              log.deletes[0].cookies[0].name == "stale" && log.base.opens.empty(),
          "step 2 deletes only cookies not in initial_cookies; duplicate req1 dropped");

    // Step 2 response + duplicate same req_id -> Step 3 WriteCookies({keep, fresh}) once.
    const uint64_t req2 = log.deletes[0].req_id;
    host.OnSurfaceCookiesDeleted(20, req2, true, {DrmCookieDeletion::kDeleted});
    host.OnSurfaceCookiesDeleted(20, req2, true, {DrmCookieDeletion::kDeleted});
    log.base.Run();
    check(log.writes.size() == 1 && log.writes[0].cookies.size() == 2 && log.base.opens.empty(),
          "step 3 writes all initial_cookies; duplicate req2 dropped");

    // Step 3 response + duplicate same req_id -> Step 4 ReadCookiesForUrl once.
    const uint64_t req3 = log.writes[0].req_id;
    host.OnSurfaceCookiesWritten(20, req3, true,
                                 {DrmCookieWrite::kWritten, DrmCookieWrite::kWritten});
    host.OnSurfaceCookiesWritten(20, req3, true,
                                 {DrmCookieWrite::kWritten, DrmCookieWrite::kWritten});
    log.base.Run();
    check(log.reads.size() == 2 && log.reads[1].url == p.initial_url && log.base.opens.empty(),
          "step 4 reads back cookies for initial_url; duplicate req3 dropped");

    // Step 4 response queued, immediately followed BEFORE drain by premature
    // OnSurfaceActivated & OnSurfaceNavigationState (P2-3 regression test) and
    // duplicate req4: Open runs on drain, but both premature events are dropped.
    const uint64_t req4 = log.reads[1].req_id;
    host.OnSurfaceCookiesRead(20, req4, true, {keep, fresh});
    host.OnSurfaceCookiesRead(20, req4, true, {keep, fresh});
    host.OnSurfaceActivated(20, true, "");
    host.OnSurfaceNavigationState(20, stray);
    log.base.Run();
    const size_t n = log.base.calls.size();
    check(log.base.opens.size() == 1 && log.base.opens[0].cookies.empty() &&
              log.base.opens[0].initially_muted && log.base.opens[0].report_cookies &&
              log.base.opens[0].corner_radius_dip == 12,
          "Open called once after step 4 passes, carrying latest mute, report_cookies, and radius");
    check(n >= 2 && log.base.calls[n - 2].rfind("open ", 0) == 0 &&
              log.base.calls[n - 1] == "command 5  150",
          "pending SetZoomFactor(1.5) is replayed immediately after Open");
    check(d.heard.empty() && host.IsAlive(),
          "premature activate and nav state queued before Open drained are dropped");

    // Genuine activate & nav state after Open now succeed.
    host.OnSurfaceActivated(20, true, "");
    host.OnSurfaceNavigationState(20, stray);
    log.base.Run();
    check(d.heard.size() == 2 && d.heard[0] == "activated 20" &&
              d.heard[1] == "state https://www.netflix.com/watch/1 Stray",
          "activates and forwards navigation state after reconciled Open");
  }

  // 2. Delete returns kStillThere -> fails with stale-cookie, destroys cleanly, never opens.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 21, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(21, log.reads[0].req_id, true, {stale, keep});
    log.base.Run();
    host.OnSurfaceCookiesDeleted(21, log.deletes[0].req_id, true, {DrmCookieDeletion::kStillThere});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              log.closed_generations.size() == 1 && log.closed_generations[0] == 21 &&
              d.heard.size() == 1 && d.heard[0] == "failed 21 stale-cookie",
          "kStillThere fails with stale-cookie, closes gen, destroys surface, never opens");
  }

  // 3. Write returns kNotWritten -> fails with cookie-not-written, destroys cleanly, never opens.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 22, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    // Empty initial store skips DeleteCookies and goes straight to WriteCookies.
    host.OnSurfaceCookiesRead(22, log.reads[0].req_id, true, {});
    log.base.Run();
    check(log.deletes.empty() && log.writes.size() == 1, "empty to_delete skips DeleteCookies");
    host.OnSurfaceCookiesWritten(22, log.writes[0].req_id, true, {DrmCookieWrite::kNotWritten});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              log.closed_generations.size() == 1 && log.closed_generations[0] == 22 &&
              d.heard.size() == 1 && d.heard[0] == "failed 22 cookie-not-written",
          "kNotWritten fails with cookie-not-written, closes gen, destroys surface, never opens");
  }

  // 4. Read-back fails (ok=false) -> fails with cookie-store-unread, destroys cleanly, never opens.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 23, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(23, log.reads[0].req_id, true, {});
    log.base.Run();
    host.OnSurfaceCookiesWritten(23, log.writes[0].req_id, true, {DrmCookieWrite::kWritten});
    log.base.Run();
    host.OnSurfaceCookiesRead(23, log.reads[1].req_id, false, {});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              log.closed_generations.size() == 1 && log.closed_generations[0] == 23 &&
              d.heard.size() == 1 && d.heard[0] == "failed 23 cookie-store-unread",
          "failed read-back fails with cookie-store-unread, closes gen, destroys, never opens");
  }

  // 5. DetachAndDestroy() mid-reconciliation: late callbacks dropped, never opens, no UAF.
  {
    CookieSurfaceLog log;
    Delegate d;
    auto host = std::make_unique<DrmInvarContainerHost>(
        std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 24, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host->Attach(&g_parent, p, &d), "attached");
    const uint64_t req1 = log.reads[0].req_id;
    host->OnSurfaceCookiesRead(24, req1, true, {stale});
    // Destroy before the queued callback runs, and queue more late callbacks after.
    host->DetachAndDestroy();
    host->OnSurfaceCookiesRead(24, req1, true, {keep});
    host->OnSurfaceCookiesDeleted(24, req1 + 1, true, {DrmCookieDeletion::kDeleted});
    host->OnSurfaceCookiesWritten(24, req1 + 2, true, {DrmCookieWrite::kWritten});
    host.reset();
    log.base.Run();
    check(log.base.destroyed && log.base.opens.empty() && log.deletes.empty() &&
              log.writes.empty() && log.closed_generations.size() == 1 &&
              log.closed_generations[0] == 24 && d.heard.empty(),
          "mid-reconciliation DetachAndDestroy closes gen, drops late callbacks, never opens");
  }

  // 6. #1318 HasCrossSiteAncestorCookie: rejected on step 1 read and step 4 read-back.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 25, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    DrmCookieRecord xsite = SecureCookie("x", "1");
    xsite.partition_site = "netflix.com";
    xsite.partition_cross_site_ancestor = true;
    host.OnSurfaceCookiesRead(25, log.reads[0].req_id, true, {keep, xsite});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              log.closed_generations.size() == 1 && log.closed_generations[0] == 25 &&
              d.heard.size() == 1 && d.heard[0] == "failed 25 cookie-store-unread",
          "cross-site ancestor cookie on initial read fails with cookie-store-unread");
  }
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 26, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(26, log.reads[0].req_id, true, {});
    log.base.Run();
    host.OnSurfaceCookiesWritten(26, log.writes[0].req_id, true, {DrmCookieWrite::kWritten});
    log.base.Run();
    DrmCookieRecord xsite = SecureCookie("x", "1");
    xsite.partition_site = "netflix.com";
    xsite.partition_cross_site_ancestor = true;
    host.OnSurfaceCookiesRead(26, log.reads[1].req_id, true, {keep, xsite});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              log.closed_generations.size() == 1 && log.closed_generations[0] == 26 &&
              d.heard.size() == 1 && d.heard[0] == "failed 26 cookie-store-unread",
          "cross-site ancestor cookie on read-back fails with cookie-store-unread");
  }

  // 7. Gap 1: ok=false on initial read, delete, and write each fails activation cleanly.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 27, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(27, log.reads[0].req_id, false, {});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              d.heard.size() == 1 && d.heard[0] == "failed 27 cookie-store-unread",
          "step 1 read ok=false fails activation with cookie-store-unread");
  }
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 28, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(28, log.reads[0].req_id, true, {stale, keep});
    log.base.Run();
    host.OnSurfaceCookiesDeleted(28, log.deletes[0].req_id, false, {});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              d.heard.size() == 1 && d.heard[0] == "failed 28 stale-cookie",
          "step 2 delete ok=false fails activation with stale-cookie");
  }
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 29, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(29, log.reads[0].req_id, true, {});
    log.base.Run();
    host.OnSurfaceCookiesWritten(29, log.writes[0].req_id, false, {});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              d.heard.size() == 1 && d.heard[0] == "failed 29 cookie-not-written",
          "step 3 write ok=false fails activation with cookie-not-written");
  }

  // 8. Gap 2: Write status array length mismatch fails activation cleanly.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 30, ProfileStorage("p"));
    p.initial_cookies = {keep, fresh};
    check(host.Attach(&g_parent, p, &d), "attached");
    host.OnSurfaceCookiesRead(30, log.reads[0].req_id, true, {});
    log.base.Run();
    check(log.writes.size() == 1 && log.writes[0].cookies.size() == 2, "requested 2 writes");
    host.OnSurfaceCookiesWritten(30, log.writes[0].req_id, true, {DrmCookieWrite::kWritten});
    log.base.Run();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty() &&
              d.heard.size() == 1 && d.heard[0] == "failed 30 cookie-not-written",
          "write status count mismatch fails activation with cookie-not-written");
  }

  // 9. Gap 3: Empty initial_cookies and empty store skips delete & write, reads back then opens.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 31, ProfileStorage("p"));
    p.initial_cookies.clear();
    check(host.Attach(&g_parent, p, &d), "attached");
    check(log.reads.size() == 1 && log.base.opens.empty(), "step 1 read issued");
    host.OnSurfaceCookiesRead(31, log.reads[0].req_id, true, {});
    log.base.Run();
    check(log.deletes.empty() && log.writes.empty() && log.reads.size() == 2 &&
              log.base.opens.empty(),
          "empty initial_cookies + empty store skips delete & write, goes straight to read-back");
    host.OnSurfaceCookiesRead(31, log.reads[1].req_id, true, {});
    log.base.Run();
    check(log.base.opens.size() == 1 && log.base.opens[0].cookies.empty(),
          "Open issued after empty read-back");
    host.OnSurfaceActivated(31, true, "");
    log.base.Run();
    check(d.heard.size() == 1 && d.heard[0] == "activated 31", "activates after empty reconcile");
  }

  // 10. Gap 5: OnSurfaceFailed mid-reconciliation aborts, notifies activation failure, and
  // clears reconcile state so late cookie callbacks never trigger Open.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmContainerCreateParams p = ParamsFor(backend, 32, ProfileStorage("p"));
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached");
    const uint64_t req1 = log.reads[0].req_id;
    host.OnSurfaceFailed(32, DrmInvarFailure::kRendererExited);
    log.base.Run();
    check(!host.IsAlive() && d.heard.size() == 1 && d.heard[0] == "failed 32 renderer_exited",
          "OnSurfaceFailed mid-reconciliation fails activation with renderer_exited");
    host.OnSurfaceCookiesRead(32, req1, true, {});
    log.base.Run();
    check(log.writes.empty() && log.base.opens.empty() && d.heard.size() == 1,
          "reconcile state cleared; late cookie callbacks dropped");
  }

  // 11. Gap 6: Re-entrant DetachAndDestroy inside activation-failure callback on a
  // non-persistent partition runs Close -> DropPartition -> Destroy exactly once each,
  // emits no second callback, and stays clean under ASan/UBSan.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log), backend, with_cookies);
    DrmStoragePolicy non_persistent;
    non_persistent.persistent = false;
    non_persistent.allow_cookie_sync_from_profile = true;
    non_persistent.allow_cookie_writeback_to_profile = false;
    DrmContainerCreateParams p = ParamsFor(backend, 33, non_persistent);
    p.initial_cookies = {keep};
    check(host.Attach(&g_parent, p, &d), "attached non-persistent with reconcile");
    check(log.reads.size() == 1 && !log.reads[0].persistent &&
              log.reads[0].partition.rfind("zan-drm-private-", 0) == 0,
          "non-persistent private partition enters cookie reconcile");
    const std::string part = log.reads[0].partition;
    d.detach_on_failed = &host;
    host.OnSurfaceCookiesRead(33, log.reads[0].req_id, false, {});
    log.base.Run();
    const size_t n = log.base.calls.size();
    check(!host.IsAlive() && log.base.destroyed && log.base.opens.empty(),
          "failed reconcile destroys host cleanly");
    check(log.base.Count("close") == 1 && log.base.Count("drop ") == 1 &&
              log.base.Count("destroy") == 1,
          "Close, DropPartition, and Destroy each run exactly once on re-entrant detach");
    check(n >= 3 && log.base.calls[n - 3] == "close" &&
              log.base.calls[n - 2] == "drop " + part &&
              log.base.calls[n - 1] == "destroy",
          "exact teardown order: Close -> DropPartition -> Destroy");
    check(d.heard.size() == 1 && d.heard[0] == "failed 33 cookie-store-unread",
          "single activation-failure callback with no re-entrant duplicate");
  }
}

void TestReentrantCallbackTeardownWhileSurfaceAlive(DrmContainerBackend backend) {
  enum class Path {
    kActivationFailed,
    kExitedDuringReconcile,
    kExitedWhileActive,
  };
  enum class Reentry {
    kDetachAndDestroy,
    kDestroyHost,
  };

  struct ReentrantDelegate final : DrmContainerHostDelegate {
    int failed_count = 0;
    int crashed_count = 0;
    std::function<void()> on_failed;
    std::function<void()> on_crashed;

    void OnDrmContainerActivated(uint64_t) override {}
    void OnDrmContainerActivationFailed(uint64_t, std::string_view) override {
      ++failed_count;
      if (on_failed) {
        auto fn = std::move(on_failed);
        fn();
      }
    }
    void OnDrmContainerCrashed(uint64_t) override {
      ++crashed_count;
      if (on_crashed) {
        auto fn = std::move(on_crashed);
        fn();
      }
    }
    void OnDrmNavigationStateChanged(const DrmNavigationState&) override {}
    void OnDrmHostShortcut(DrmHostShortcut) override {}
    void OnDrmCookiesChanged(std::string_view, std::vector<DrmCookieRecord>) override {}
    void OnDrmContainerFocusChanged(bool) override {}
  };

  const uint32_t with_reconcile =
      kDrmInvarMacUnsupported &
      ~(kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoCookieReport |
        kDrmInvarNoCookieReconcile);
  const DrmCookieRecord keep = SecureCookie("keep", "v1");

  for (const Path path :
       {Path::kActivationFailed, Path::kExitedDuringReconcile, Path::kExitedWhileActive}) {
    for (const bool persistent : {true, false}) {
      for (const Reentry reentry : {Reentry::kDetachAndDestroy, Reentry::kDestroyHost}) {
        CookieSurfaceLog log;
        ReentrantDelegate d;
        const uint32_t mask = (path == Path::kExitedDuringReconcile)
                                  ? with_reconcile
                                  : kDrmInvarMacUnsupported;
        auto host = std::make_unique<DrmInvarContainerHost>(
            std::make_unique<CookieFakeSurface>(&log), backend, mask);

        DrmStoragePolicy storage;
        if (persistent) {
          storage = ProfileStorage("p");
        } else if (path == Path::kExitedDuringReconcile) {
          storage.persistent = false;
          storage.allow_cookie_sync_from_profile = true;
          storage.allow_cookie_writeback_to_profile = false;
        } else {
          storage = ComputeDrmStoragePolicy(true, "p");
        }

        const uint64_t gen = 40;
        DrmContainerCreateParams p = ParamsFor(backend, gen, storage);
        if (path == Path::kExitedDuringReconcile) {
          p.initial_cookies = {keep};
        }
        check(host->Attach(&g_parent, p, &d), "reentrant teardown test attached");

        std::string partition;
        if (path == Path::kExitedDuringReconcile) {
          check(log.reads.size() == 1 && log.base.opens.empty(),
                "mid-reconcile path stops before Open");
          partition = log.reads[0].partition;
        } else {
          check(log.base.opens.size() == 1, "open sent immediately");
          partition = log.base.opens[0].partition;
        }
        check(persistent ? (partition == DrmContainerPartitionForProfile("p"))
                         : (partition.rfind("zan-drm-private-", 0) == 0),
              "partition matches persistence mode");

        if (path == Path::kExitedWhileActive) {
          host->OnSurfaceActivated(gen, true, "");
          log.base.Run();
          check(host->IsAlive() && d.failed_count == 0 && d.crashed_count == 0,
                "active before runtime exit");
        }

        auto action = [&]() {
          if (reentry == Reentry::kDetachAndDestroy) {
            host->DetachAndDestroy();
          } else {
            host.reset();
          }
        };
        if (path == Path::kExitedWhileActive) {
          d.on_crashed = action;
          host->OnSurfaceFailed(gen, DrmInvarFailure::kRendererExited);
        } else if (path == Path::kExitedDuringReconcile) {
          d.on_failed = action;
          host->OnSurfaceFailed(gen, DrmInvarFailure::kRendererExited);
        } else {
          d.on_failed = action;
          host->OnSurfaceActivated(gen, false, "activation_failed");
        }
        log.base.Run();

        if (reentry == Reentry::kDetachAndDestroy) {
          check(host != nullptr && !host->IsAlive(), "detached host not alive");
          host.reset();
        } else {
          check(host == nullptr, "host destroyed inside callback");
        }

        const size_t n = log.base.calls.size();
        check(log.base.destroyed, "surface destroyed");
        check(log.base.Count("close") == 1, "Close called exactly once");
        check(log.base.Count("destroy") == 1, "Destroy called exactly once");
        if (persistent) {
          check(log.base.Count("drop ") == 0, "persistent partition never dropped");
          check(n >= 2 && log.base.calls[n - 2] == "close" &&
                    log.base.calls[n - 1] == "destroy",
                "persistent teardown order: Close -> Destroy");
        } else {
          check(log.base.Count("drop ") == 1, "non-persistent partition dropped once");
          check(n >= 3 && log.base.calls[n - 3] == "close" &&
                    log.base.calls[n - 2] == "drop " + partition &&
                    log.base.calls[n - 1] == "destroy",
                "non-persistent teardown order: Close -> DropPartition -> Destroy");
        }
        if (path == Path::kExitedWhileActive) {
          check(d.crashed_count == 1 && d.failed_count == 0,
                "single crash callback");
        } else {
          check(d.failed_count == 1 && d.crashed_count == 0,
                "single activation-failed callback");
        }
      }
    }
  }
}


void TestPeriodicCookieWritebackParity(DrmContainerBackend backend) {
  const std::string report_cmd =
      "command " + std::to_string(static_cast<int>(DrmInvarCommand::kReportCookies)) + "  0";
  const uint32_t writable_mask =
      kDrmInvarMacUnsupported & ~(kDrmInvarNoCookieReport | kDrmInvarNoHiddenLoad);

  // 1. ReportsCookies() == false -> NeedsPeriodicCookieWriteback false, poll is no-op.
  {
    Log log;
    Delegate d;
    int64_t now_sec = 100;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend,
                               kDrmInvarUnsupported, [&]() { return now_sec; });
    check(!host.NeedsPeriodicCookieWriteback(), "unattached host does not need periodic writeback");
    check(host.Attach(&g_parent, ParamsFor(backend, 50, ProfileStorage("p")), &d), "attached");
    check(!host.NeedsPeriodicCookieWriteback(), "no-cookie-report host does not need periodic writeback");
    host.OnSurfaceActivated(50, true, "");
    log.Run();
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 0, "no-cookie-report poll sends nothing");
  }

  // 2. OTR / writeback-disallowed -> NeedsPeriodicCookieWriteback false, poll is no-op.
  {
    Log log;
    Delegate d;
    int64_t now_sec = 100;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend,
                               writable_mask, [&]() { return now_sec; });
    DrmStoragePolicy otr = ComputeDrmStoragePolicy(/*is_otr=*/true, "p");
    check(host.Attach(&g_parent, ParamsFor(backend, 51, otr), &d), "attached OTR");
    check(!host.NeedsPeriodicCookieWriteback(), "OTR host does not need periodic writeback");
    host.OnSurfaceActivated(51, true, "");
    log.Run();
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 0, "OTR poll sends nothing");
  }

  // 3. Writable profile + ReportsCookies() == true: throttled at 10s, resets on URL change,
  //    not pushed back by reply within 10s, suppressed right after load report or SetVisible(false),
  //    and stops after crash/detach.
  {
    Log log;
    Delegate d;
    int64_t now_sec = 100;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log), backend,
                               writable_mask, [&]() { return now_sec; });
    check(host.Attach(&g_parent, ParamsFor(backend, 52, ProfileStorage("p")), &d), "attached writable");
    check(host.NeedsPeriodicCookieWriteback(), "attached writable host needs periodic writeback");
    // Before activation: poll is a no-op.
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 0, "poll before activation sends nothing");

    host.OnSurfaceActivated(52, true, "");
    DrmNavigationState s1;
    s1.url = "https://www.netflix.com/watch/1";
    host.OnSurfaceNavigationState(52, s1);
    log.Run();

    // Unsolicited navigation-completion cookie report at t=100 throttles poll until t=110.
    host.OnSurfaceCookiesChanged(52, s1.url, {Cookie("sid")});
    log.Run();
    check(d.cookie_reports == 1, "initial navigation cookie report delivered");
    now_sec = 109;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 0, "poll within 10s of navigation report is throttled");

    // At t=110 (+10s): poll fires.
    now_sec = 110;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 1, "poll fires at +10s");

    // Async reply arriving at t=111 must NOT push throttle window past t=120.
    now_sec = 111;
    host.OnSurfaceCookiesChanged(52, s1.url, {Cookie("sid")});
    log.Run();
    check(d.cookie_reports == 2, "polled cookie report delivered");
    now_sec = 119;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 1, "poll at t=119 still throttled");
    now_sec = 120;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 2, "poll fires on time at t=120 despite t=111 reply");

    // Navigating to a new URL allows polling immediately without waiting 10s.
    DrmNavigationState s2;
    s2.url = "https://www.netflix.com/watch/2";
    host.OnSurfaceNavigationState(52, s2);
    log.Run();
    now_sec = 122;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 3, "poll fires immediately after URL change");

    // SetVisible(false) always forces reportCookies and refreshes throttle window.
    host.SetVisible(true);
    now_sec = 125;
    host.SetVisible(false);
    check(log.Count(report_cmd) == 4, "SetVisible(false) forces immediate reportCookies");
    now_sec = 133;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 4, "poll within 10s of SetVisible(false) is throttled");
    now_sec = 135;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 5, "poll fires 10s after SetVisible(false)");

    // Crash/detach disables periodic writeback.
    host.OnSurfaceFailed(52, DrmInvarFailure::kRendererExited);
    log.Run();
    check(!host.NeedsPeriodicCookieWriteback(), "crashed host no longer needs periodic writeback");
    now_sec = 200;
    host.PollPeriodicCookieWriteback();
    check(log.Count(report_cmd) == 5, "crashed host poll sends nothing");
  }
}

}  // namespace

int main() {
  TestWhatIsLeftBehindWhenItCloses();
  TestAttachRefusals();
  TestActivationOnceAndNeverInsideACall();
  TestNothingAfterDetachAndDetachInsideACallback();
  TestFailureBeforeAndAfterActivation();
  TestCookiesStayWhereTheyBelong();
  TestMacBackendAndRuntimeReadyMask();
  TestShortcutClassifiersAndActiveGating();
  for (const DrmContainerBackend backend :
       {DrmContainerBackend::kWebView2, DrmContainerBackend::kWebKitFairPlay}) {
    TestMuteFocusAndAudibleWhenSupported(backend);
    TestRendererExitedDuringActivation(backend);
    TestRuntimeCookieReportGating(backend);
    TestOpenReportCookiesReloadBypassAndHideReport(backend);
    TestInitialCookieReconciliation(backend);
    TestReentrantCallbackTeardownWhileSurfaceAlive(backend);
    TestPeriodicCookieWritebackParity(backend);
  }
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
