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
  std::vector<bool> focus_events;
  std::vector<bool> audible_states;
  std::vector<DrmHostShortcut> shortcuts;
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

DrmContainerCreateParams MacParams(uint64_t generation, const DrmStoragePolicy& storage) {
  DrmContainerCreateParams p = Params(generation, storage);
  p.backend = DrmContainerBackend::kWebKitFairPlay;
  return p;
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

void TestMacBackendAndMasterSwitchMask() {
  // macOS unsupported mask still blocks the master switch (shortcuts, back/forward, cookies).
  check((kDrmInvarMacUnsupported & kDrmInvarBlocksMasterSwitch) != 0,
        "macOS mask still blocks master switch");
  check((kDrmInvarMacUnsupported & kDrmInvarNoShortcuts) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoBackForward) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoCookieReport) != 0 &&
            (kDrmInvarMacUnsupported & kDrmInvarNoCookieReconcile) != 0,
        "macOS mask keeps shortcuts, back/forward and cookie bits set");
  check((kDrmInvarMacUnsupported &
         (kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus | kDrmInvarNoRendererCrash)) == 0,
        "macOS mask clears verified hidden-load, mute, focus, and renderer-crash bits");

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

  // Hidden load on macOS: no kDrmInvarNoHiddenLoad unsupported report, activates while hidden.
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
    check(log.NotDone(kDrmInvarNoHiddenLoad) == 0 && log.NotDone(kDrmInvarNoMute) == 0,
          "macOS hidden load and initial mute do not report unsupported");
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

void TestMuteFocusAndAudibleWhenSupported() {
  Log log;
  Delegate d;
  const uint32_t caps = kDrmInvarMacUnsupported & ~kDrmInvarNoAudible;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                             DrmContainerBackend::kWebKitFairPlay,
                             caps);
  DrmContainerCreateParams p = MacParams(10, ProfileStorage("p"));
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

void TestRendererExitedDuringActivation() {
  Log log;
  Delegate d;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                             DrmContainerBackend::kWebKitFairPlay,
                             kDrmInvarMacUnsupported);
  check(host.Attach(&g_parent, MacParams(12, ProfileStorage("p")), &d), "attached");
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
            ClassifyMacDrmKey("w", false, true, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", true, true, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("w", true, false, false, true) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("F5", false, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("Tab", false, false, false, false) == DrmHostShortcut::kNone &&
            ClassifyMacDrmKey("", true, false, false, false) == DrmHostShortcut::kNone,
        "macOS shortcut classifier");

  // OnSurfaceShortcut only forwards when phase_ == kActive.
  Log log;
  Delegate d;
  DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                             DrmContainerBackend::kWebKitFairPlay,
                             kDrmInvarMacUnsupported & ~kDrmInvarNoShortcuts);
  check(host.Attach(&g_parent, MacParams(15, ProfileStorage("p")), &d), "attached");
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

void TestRuntimeCookieReportGating() {
  // ReportsCookies() false: OnSurfaceCookiesChanged is dropped.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    check(!host.ReportsCookies(), "cookie report off");
    check(host.Attach(&g_parent, MacParams(1, ProfileStorage("p")), &d), "attached");
    host.OnSurfaceActivated(1, true, "");
    log.Run();
    host.OnSurfaceCookiesChanged(1, "https://www.netflix.com/", {SecureCookie("sid", "1")});
    log.Run();
    check(d.cookie_reports == 0, "dropped when ReportsCookies() is false");
  }
  // ReportsCookies() true: requires kActive, writeback policy, and well-formed cookies.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport);
    check(host.ReportsCookies(), "cookie report on");
    check(host.Attach(&g_parent, MacParams(1, ProfileStorage("p")), &d), "attached");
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

void TestOpenReportCookiesReloadBypassAndHideReport() {
  // 1. DrmInvarOpen::report_cookies reflects ReportsCookies() && allow_cookie_writeback.
  {
    Log log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    check(host.Attach(&g_parent, MacParams(30, ProfileStorage("p")), &d), "attached");
    check(log.opens.size() == 1 && !log.opens[0].report_cookies,
          "report_cookies false when kDrmInvarNoCookieReport is set");
  }
  {
    Log log;
    Delegate d;
    const uint32_t report_on = kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               report_on);
    check(host.Attach(&g_parent, MacParams(31, ProfileStorage("p")), &d), "attached");
    check(log.opens.size() == 1 && log.opens[0].report_cookies,
          "report_cookies true for normal Profile when ReportsCookies() is true");
  }
  {
    Log log;
    Delegate d;
    const uint32_t report_on = kDrmInvarMacUnsupported & ~kDrmInvarNoCookieReport;
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               report_on);
    check(host.Attach(&g_parent, MacParams(32, ComputeDrmStoragePolicy(true, "p")), &d),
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
                               DrmContainerBackend::kWebKitFairPlay,
                               kDrmInvarMacUnsupported);
    check(host.Attach(&g_parent, MacParams(33, ProfileStorage("p")), &d), "attached");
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
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               bypass_ok);
    check(host.Attach(&g_parent, MacParams(34, ProfileStorage("p")), &d), "attached");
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
    DrmInvarContainerHost host(std::make_unique<FakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               report_on);
    check(host.Attach(&g_parent, MacParams(35, ProfileStorage("p")), &d), "attached");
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

void TestInitialCookieReconciliation() {
  const uint32_t with_cookies =
      kDrmInvarMacUnsupported & ~(kDrmInvarNoCookieReport | kDrmInvarNoCookieReconcile);
  const DrmCookieRecord stale = SecureCookie("stale", "old");
  const DrmCookieRecord keep = SecureCookie("keep", "v1");
  const DrmCookieRecord fresh = SecureCookie("fresh", "v2");

  // 1. Full 4-step success: read -> delete -> write -> read-back -> Open -> Activate.
  {
    CookieSurfaceLog log;
    Delegate d;
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(20, ProfileStorage("p"));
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

    // Pre-open mute/bounds/zoom changes: no kZoom/kReload command before Open;
    // mute and corner_radius go into Open, zoom replays immediately after Open.
    host.SetMuted(true);
    DrmContainerBounds b = p.bounds;
    b.corner_radius_dip = 12;
    host.SetBounds(b);
    host.SetZoomFactor(1.5);
    host.Reload(false);
    check(log.base.Count("command ") == 0,
          "no surface commands (including kZoom) are sent before Open");

    // Step 1 response -> Step 2 DeleteCookies({stale}).
    host.OnSurfaceCookiesRead(20, log.reads[0].req_id, true, {stale, keep});
    log.base.Run();
    check(log.deletes.size() == 1 && log.deletes[0].cookies.size() == 1 &&
              log.deletes[0].cookies[0].name == "stale" && log.base.opens.empty(),
          "step 2 deletes only cookies not in initial_cookies");

    // Step 2 response -> Step 3 WriteCookies({keep, fresh}).
    host.OnSurfaceCookiesDeleted(20, log.deletes[0].req_id, true, {DrmCookieDeletion::kDeleted});
    log.base.Run();
    check(log.writes.size() == 1 && log.writes[0].cookies.size() == 2 && log.base.opens.empty(),
          "step 3 writes all initial_cookies");

    // Step 3 response -> Step 4 ReadCookiesForUrl.
    host.OnSurfaceCookiesWritten(20, log.writes[0].req_id, true,
                                 {DrmCookieWrite::kWritten, DrmCookieWrite::kWritten});
    log.base.Run();
    check(log.reads.size() == 2 && log.reads[1].url == p.initial_url && log.base.opens.empty(),
          "step 4 reads back cookies for initial_url");

    // Step 4 response -> Open (with updated mute & corner radius, empty cookies list)
    // immediately followed by replayed kZoom=1.5 -> Activate.
    host.OnSurfaceCookiesRead(20, log.reads[1].req_id, true, {keep, fresh});
    log.base.Run();
    const size_t n = log.base.calls.size();
    check(log.base.opens.size() == 1 && log.base.opens[0].cookies.empty() &&
              log.base.opens[0].initially_muted && log.base.opens[0].report_cookies &&
              log.base.opens[0].corner_radius_dip == 12,
          "Open called only after step 4 passes, carrying latest mute, report_cookies, and radius");
    check(n >= 2 && log.base.calls[n - 2].rfind("open ", 0) == 0 &&
              log.base.calls[n - 1] == "command 5  150",
          "pending SetZoomFactor(1.5) is replayed immediately after Open");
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
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(21, ProfileStorage("p"));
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
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(22, ProfileStorage("p"));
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
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(23, ProfileStorage("p"));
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
        std::make_unique<CookieFakeSurface>(&log),
        DrmContainerBackend::kWebKitFairPlay,
        with_cookies);
    DrmContainerCreateParams p = MacParams(24, ProfileStorage("p"));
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
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(25, ProfileStorage("p"));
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
    DrmInvarContainerHost host(std::make_unique<CookieFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               with_cookies);
    DrmContainerCreateParams p = MacParams(26, ProfileStorage("p"));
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
}

}  // namespace

int main() {
  TestWhatIsLeftBehindWhenItCloses();
  TestAttachRefusals();
  TestActivationOnceAndNeverInsideACall();
  TestNothingAfterDetachAndDetachInsideACallback();
  TestFailureBeforeAndAfterActivation();
  TestCookiesStayWhereTheyBelong();
  TestMacBackendAndMasterSwitchMask();
  TestMuteFocusAndAudibleWhenSupported();
  TestRendererExitedDuringActivation();
  TestShortcutClassifiersAndActiveGating();
  TestRuntimeCookieReportGating();
  TestOpenReportCookiesReloadBypassAndHideReport();
  TestInitialCookieReconciliation();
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
