// Offline C++20 unit & integration tests for Mixed DRM Tab Slice M1:
// `zan_drm_webview_api.h` + `zan_drm_webview_host.h` (`DrmWebViewContainerHost`,
// `DrmWebViewUnsupportedMask`, `ClassifyWebViewDrmKey`, `zan_wv_cookie_at`),
// including full end-to-end integration with the real `DrmTabController`.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_container_host_invar.h"
#include "chrome/browser/ui/zan/zan_drm_container_partition.h"
#include "chrome/browser/ui/zan/zan_drm_tab_controller.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_webview_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"

// Simulate <windows.h> without NOMINMAX after standard/existing headers so
// libstdc++ (<algorithm>, <chrono>, etc.) is unaffected while verifying
// zan_drm_webview_host.h itself has zero bare std::min/std::max.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_webview_host.h"
#undef min
#undef max

static int g_checks = 0;

static void Check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

namespace {

using namespace zan;

constexpr uint32_t kFullMacCaps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP |
                                  IV_WEB_CAN_MUTE | IV_WEB_CAN_HEAR |
                                  IV_WEB_KEYS_BEFORE_PAGE;

iv_web_text MakeText(const std::string& s) {
  return s.empty() ? iv_web_text{nullptr, 0} : iv_web_text{s.data(), s.size()};
}

iv_web_text MakeTextLit(std::string_view s) {
  return s.empty() ? iv_web_text{nullptr, 0} : iv_web_text{s.data(), s.size()};
}

std::string CopyText(iv_web_text t) {
  return (t.utf8 && t.length > 0) ? std::string(t.utf8, t.length)
                                  : std::string{};
}

// High-fidelity fake `ZanWebViewApi` capturing calls, ordering, and pending
// async cookie requests/callbacks without threads or sleeps.
struct FakeWebViewApi {
  struct StoredCookie {
    int32_t host_only = 0;
    int32_t secure = 0;
    int32_t http_only = 0;
    int32_t same_site = IV_WEB_SAME_SITE_UNSPECIFIED;
    double expires_unix = 0.0;
    std::string name;
    std::string value;
    std::string domain;
    std::string path;
    std::string partition_site;
    int32_t partition_cross_site_ancestor = 0;

    StoredCookie() = default;
    StoredCookie(int32_t host_only_,
                 int32_t secure_,
                 int32_t http_only_,
                 int32_t same_site_,
                 double expires_unix_,
                 std::string name_,
                 std::string value_,
                 std::string domain_,
                 std::string path_,
                 std::string partition_site_ = {},
                 int32_t partition_cross_site_ancestor_ = 0)
        : host_only(host_only_),
          secure(secure_),
          http_only(http_only_),
          same_site(same_site_),
          expires_unix(expires_unix_),
          name(std::move(name_)),
          value(std::move(value_)),
          domain(std::move(domain_)),
          path(std::move(path_)),
          partition_site(std::move(partition_site_)),
          partition_cross_site_ancestor(partition_cross_site_ancestor_) {}
  };

  struct DeletedKey {
    std::string name;
    std::string domain;
    std::string path;
    std::string partition_site;
    int32_t partition_cross_site_ancestor = 0;
  };

  struct PendingRead {
    iv_web_request req = 0;
    iv_web_store store = 0;
    std::string url;
    iv_web_cookies_fn done = nullptr;
    void* context = nullptr;
    bool cancelled = false;
  };

  struct PendingDone {
    iv_web_request req = 0;
    iv_web_store store = 0;
    iv_web_done_fn done = nullptr;
    void* context = nullptr;
    bool cancelled = false;
  };

  struct CreatedView {
    iv_web_view id = 0;
    iv_web_store store = 0;
    void* parent = nullptr;
    int32_t visible = 0;
    int32_t muted = 0;
    int32_t background_playback = 0;
    int32_t accept_drops = 0;
    int32_t soft_corners = 0;
    uint32_t asks = 0;
    uint32_t engine_ui = 0;
    std::string url;
    std::string user_agent;
    size_t cookie_count = 0;
    iv_web_place place{};
    iv_web_callbacks callbacks{};
    bool destroyed = false;
  };

  uint32_t caps = kFullMacCaps;
  bool fail_store_open = false;
  bool fail_create = false;
  bool fail_set_parent = false;
  bool fail_cookies_for_url_sync = false;
  int fail_cookies_for_url_on_call = 0;
  int cookies_for_url_calls = 0;
  bool fail_cookies_set_sync = false;
  bool fail_cookies_delete_sync = false;

  iv_web_store next_store = 10;
  iv_web_view next_view = 100;
  iv_web_request next_req = 1000;

  std::vector<std::string> call_log;
  std::vector<std::pair<iv_web_store, std::pair<bool, std::string>>>
      opened_stores;
  std::vector<iv_web_store> closed_stores;
  int store_clear_calls = 0;

  std::vector<PendingRead> pending_reads;
  std::vector<PendingDone> pending_deletes;
  std::vector<PendingDone> pending_writes;
  std::vector<DeletedKey> deleted_keys;
  std::vector<StoredCookie> written_cookies;
  std::vector<iv_web_request> cancelled_reqs;

  std::vector<CreatedView> views;
  std::vector<std::string> loaded_urls;
  std::vector<int32_t> go_steps;
  std::vector<int32_t> reload_flags;
  int stop_calls = 0;
  std::vector<double> zoom_calls;
  std::vector<int32_t> mute_calls;
  std::vector<int32_t> visible_calls;
  int focus_calls = 0;
  std::vector<iv_web_place> place_calls;
  std::vector<std::pair<void*, iv_web_place>> reparent_calls;
  struct OrderCall {
    iv_web_view view = 0;
    void* sibling = nullptr;
    int32_t above = 0;
  };
  std::vector<OrderCall> order_calls;

  ZanWebViewApi api{};
  FakeWebViewApi* prev_current = nullptr;

  static FakeWebViewApi* current;

  FakeWebViewApi() {
    api.struct_size = sizeof(ZanWebViewApi);
    api.abi_version = ZAN_WEBVIEW_API_V1;
    api.capabilities = &Capabilities;
    api.ask_kinds = &AskKinds;
    api.store_open = &StoreOpen;
    api.store_close = &StoreClose;
    api.cookies_for_url = &CookiesForUrl;
    api.cookies_set = &CookiesSet;
    api.cookies_delete = &CookiesDelete;
    api.store_clear = &StoreClear;
    api.cancel = &Cancel;
    api.create = &Create;
    api.destroy = &Destroy;
    api.set_place = &SetPlace;
    api.set_visible = &SetVisible;
    api.set_parent = &SetParent;
    api.set_order = &SetOrder;
    api.native_view = &NativeView;
    api.parent_moved = &ParentMoved;
    api.load = &Load;
    api.go = &Go;
    api.reload = &Reload;
    api.stop = &Stop;
    api.set_zoom = &SetZoom;
    api.set_muted = &SetMuted;
    api.set_background_playback = &SetBackgroundPlayback;
    api.focus = &Focus;
    api.exit_fullscreen = &ExitFullscreen;
    api.answer = &Answer;
    prev_current = current;
    current = this;
  }

  ~FakeWebViewApi() {
    if (current == this) {
      current = prev_current;
    }
  }

  static uint32_t Capabilities() { return current->caps; }
  static uint32_t AskKinds() { return 0; }

  static bool IsValidPlace(const iv_web_place* p) {
    if (!p || p->struct_size < sizeof(iv_web_place)) return false;
    return std::isfinite(p->x) && std::isfinite(p->y) &&
           std::isfinite(p->width) && std::isfinite(p->height) &&
           std::isfinite(p->scale) && std::isfinite(p->radii[0]) &&
           std::isfinite(p->radii[1]) && std::isfinite(p->radii[2]) &&
           std::isfinite(p->radii[3]);
  }

  static iv_web_result StoreOpen(const iv_web_store_options* opts,
                                 iv_web_store* out) {
    current->call_log.push_back("store_open");
    if (!opts || !out || opts->struct_size < sizeof(iv_web_store_options)) {
      return IV_WEB_INVALID;
    }
    if (current->fail_store_open) {
      return IV_WEB_FAILED;
    }
    const iv_web_store id = ++current->next_store;
    current->opened_stores.push_back(
        {id, {opts->persistent != 0, CopyText(opts->name)}});
    *out = id;
    return IV_WEB_OK;
  }

  static iv_web_result StoreClose(iv_web_store store) {
    current->call_log.push_back("store_close");
    current->closed_stores.push_back(store);
    return IV_WEB_OK;
  }

  static iv_web_result CookiesForUrl(iv_web_store store,
                                     iv_web_text url,
                                     iv_web_cookies_fn done,
                                     void* context,
                                     iv_web_request* out) {
    current->call_log.push_back("cookies_for_url");
    ++current->cookies_for_url_calls;
    if (current->fail_cookies_for_url_sync ||
        (current->fail_cookies_for_url_on_call > 0 &&
         current->cookies_for_url_calls ==
             current->fail_cookies_for_url_on_call)) {
      return IV_WEB_FAILED;
    }
    const iv_web_request req = ++current->next_req;
    current->pending_reads.push_back(
        {req, store, CopyText(url), done, context, false});
    if (out) {
      *out = req;
    }
    return IV_WEB_OK;
  }

  static iv_web_result CookiesSet(iv_web_store store,
                                  const iv_web_cookie* cookies,
                                  size_t count,
                                  iv_web_done_fn done,
                                  void* context,
                                  iv_web_request* out) {
    current->call_log.push_back("cookies_set");
    if (count > 0 && !cookies) return IV_WEB_INVALID;
    for (size_t i = 0; i < count; ++i) {
      const iv_web_cookie* c = zan_wv_cookie_at(cookies, i);
      if (!c || c->struct_size < sizeof(iv_web_cookie)) return IV_WEB_INVALID;
    }
    if (current->fail_cookies_set_sync) {
      return IV_WEB_FAILED;
    }
    for (size_t i = 0; i < count; ++i) {
      const iv_web_cookie* c = zan_wv_cookie_at(cookies, i);
      StoredCookie sc;
      sc.host_only = c->host_only;
      sc.secure = c->secure;
      sc.http_only = c->http_only;
      sc.same_site = c->same_site;
      sc.expires_unix = c->expires_unix;
      sc.name = CopyText(c->name);
      sc.value = CopyText(c->value);
      sc.domain = CopyText(c->domain);
      sc.path = CopyText(c->path);
      sc.partition_site = CopyText(c->partition_site);
      sc.partition_cross_site_ancestor = c->partition_cross_site_ancestor;
      current->written_cookies.push_back(std::move(sc));
    }
    const iv_web_request req = ++current->next_req;
    current->pending_writes.push_back({req, store, done, context, false});
    if (out) {
      *out = req;
    }
    return IV_WEB_OK;
  }

  static iv_web_result CookiesDelete(iv_web_store store,
                                     const iv_web_cookie_key* keys,
                                     size_t count,
                                     iv_web_done_fn done,
                                     void* context,
                                     iv_web_request* out) {
    current->call_log.push_back("cookies_delete");
    if (count > 0 && !keys) return IV_WEB_INVALID;
    for (size_t i = 0; i < count; ++i) {
      const auto addr = reinterpret_cast<uintptr_t>(keys) +
                        i * sizeof(iv_web_cookie_key);
      const auto* k = reinterpret_cast<const iv_web_cookie_key*>(addr);
      if (k->struct_size < sizeof(iv_web_cookie_key)) return IV_WEB_INVALID;
    }
    if (current->fail_cookies_delete_sync) {
      return IV_WEB_FAILED;
    }
    for (size_t i = 0; i < count; ++i) {
      const auto addr = reinterpret_cast<uintptr_t>(keys) +
                        i * sizeof(iv_web_cookie_key);
      const auto* k = reinterpret_cast<const iv_web_cookie_key*>(addr);
      current->deleted_keys.push_back(
          {CopyText(k->name), CopyText(k->domain), CopyText(k->path),
           CopyText(k->partition_site), k->partition_cross_site_ancestor});
    }
    const iv_web_request req = ++current->next_req;
    current->pending_deletes.push_back({req, store, done, context, false});
    if (out) {
      *out = req;
    }
    return IV_WEB_OK;
  }

  static iv_web_result StoreClear(iv_web_store,
                                  iv_web_done_fn,
                                  void*,
                                  iv_web_request*) {
    current->call_log.push_back("store_clear");
    ++current->store_clear_calls;
    return IV_WEB_OK;
  }

  static iv_web_result Cancel(iv_web_request req) {
    current->call_log.push_back("cancel");
    current->cancelled_reqs.push_back(req);
    for (auto& r : current->pending_reads) {
      if (r.req == req) r.cancelled = true;
    }
    for (auto& d : current->pending_deletes) {
      if (d.req == req) d.cancelled = true;
    }
    for (auto& w : current->pending_writes) {
      if (w.req == req) w.cancelled = true;
    }
    return IV_WEB_OK;
  }

  static iv_web_result Create(const iv_web_options* opts, iv_web_view* out) {
    current->call_log.push_back("create");
    if (!opts || !out || opts->struct_size < sizeof(iv_web_options) ||
        !IsValidPlace(opts->place) || !opts->callbacks ||
        opts->callbacks->struct_size < sizeof(iv_web_callbacks) ||
        opts->callbacks->abi_version != IV_WEB_ABI_V1) {
      return IV_WEB_INVALID;
    }
    if (current->fail_create) {
      return IV_WEB_FAILED;
    }
    CreatedView v;
    v.id = ++current->next_view;
    v.store = opts->store;
    v.parent = opts->parent;
    v.visible = opts->visible;
    v.muted = opts->muted;
    v.background_playback = opts->background_playback;
    v.accept_drops = opts->accept_drops;
    v.soft_corners = opts->soft_corners;
    v.asks = opts->asks;
    v.engine_ui = opts->engine_ui;
    v.url = CopyText(opts->url);
    v.user_agent = CopyText(opts->user_agent);
    v.cookie_count = opts->cookie_count;
    if (opts->place) {
      v.place = *opts->place;
    }
    if (opts->callbacks) {
      v.callbacks = *opts->callbacks;
    }
    current->views.push_back(v);
    *out = v.id;
    return IV_WEB_OK;
  }

  static iv_web_result Destroy(iv_web_view view) {
    current->call_log.push_back("destroy");
    for (auto& v : current->views) {
      if (v.id == view) {
        v.destroyed = true;
      }
    }
    return IV_WEB_OK;
  }

  static iv_web_result SetPlace(iv_web_view, const iv_web_place* place) {
    current->call_log.push_back("set_place");
    if (!IsValidPlace(place)) return IV_WEB_INVALID;
    current->place_calls.push_back(*place);
    return IV_WEB_OK;
  }

  static iv_web_result SetVisible(iv_web_view, int32_t visible) {
    current->call_log.push_back("set_visible");
    current->visible_calls.push_back(visible);
    return IV_WEB_OK;
  }

  static iv_web_result SetParent(iv_web_view,
                                 void* parent,
                                 const iv_web_place* place) {
    current->call_log.push_back("set_parent");
    if (!parent || !IsValidPlace(place)) return IV_WEB_INVALID;
    if (current->fail_set_parent) return IV_WEB_FAILED;
    current->reparent_calls.push_back({parent, *place});
    return IV_WEB_OK;
  }

  static iv_web_result SetOrder(iv_web_view view, void* sibling, int32_t above) {
    current->call_log.push_back("set_order");
    current->order_calls.push_back({view, sibling, above});
    return IV_WEB_OK;
  }
  static void* NativeView(iv_web_view) { return nullptr; }
  static iv_web_result ParentMoved(void*) { return IV_WEB_OK; }

  static iv_web_result Load(iv_web_view, iv_web_text url) {
    current->call_log.push_back("load");
    current->loaded_urls.push_back(CopyText(url));
    return IV_WEB_OK;
  }

  static iv_web_result Go(iv_web_view, int32_t step) {
    current->call_log.push_back("go");
    current->go_steps.push_back(step);
    return IV_WEB_OK;
  }

  static iv_web_result Reload(iv_web_view, int32_t past_cache) {
    current->call_log.push_back("reload");
    current->reload_flags.push_back(past_cache);
    return IV_WEB_OK;
  }

  static iv_web_result Stop(iv_web_view) {
    current->call_log.push_back("stop");
    ++current->stop_calls;
    return IV_WEB_OK;
  }

  static iv_web_result SetZoom(iv_web_view, double zoom) {
    current->call_log.push_back("set_zoom");
    current->zoom_calls.push_back(zoom);
    return IV_WEB_OK;
  }

  static iv_web_result SetMuted(iv_web_view, int32_t muted) {
    current->call_log.push_back("set_muted");
    current->mute_calls.push_back(muted);
    return IV_WEB_OK;
  }

  static iv_web_result SetBackgroundPlayback(iv_web_view, int32_t) {
    return IV_WEB_OK;
  }

  static iv_web_result Focus(iv_web_view) {
    current->call_log.push_back("focus");
    ++current->focus_calls;
    return IV_WEB_OK;
  }

  static iv_web_result ExitFullscreen(iv_web_view) { return IV_WEB_OK; }
  static iv_web_result Answer(iv_web_view,
                              uint64_t,
                              const iv_web_answer_values*) {
    return IV_WEB_OK;
  }

  void ResolveLastReadRaw(iv_web_result res,
                          const iv_web_cookie* raw,
                          size_t count) {
    Check(!pending_reads.empty(), "pending_reads non-empty");
    const PendingRead r = pending_reads.back();
    pending_reads.pop_back();
    if (r.cancelled) return;
    r.done(r.context, r.req, res, raw, count);
  }

  void ResolveLastRead(iv_web_result res,
                       const std::vector<StoredCookie>& cookies) {
    Check(!pending_reads.empty(), "pending_reads non-empty");
    const PendingRead r = pending_reads.back();
    pending_reads.pop_back();
    if (r.cancelled) return;
    std::vector<iv_web_cookie> arr;
    arr.reserve(cookies.size());
    for (const auto& sc : cookies) {
      iv_web_cookie c{};
      c.struct_size = sizeof(c);
      c.host_only = sc.host_only;
      c.secure = sc.secure;
      c.http_only = sc.http_only;
      c.same_site = sc.same_site;
      c.expires_unix = sc.expires_unix;
      c.name = MakeText(sc.name);
      c.value = MakeText(sc.value);
      c.domain = MakeText(sc.domain);
      c.path = MakeText(sc.path);
      c.partition_site = MakeText(sc.partition_site);
      c.partition_cross_site_ancestor = sc.partition_cross_site_ancestor;
      arr.push_back(c);
    }
    r.done(r.context, r.req, res, arr.empty() ? nullptr : arr.data(),
           arr.size());
  }

  void ResolveLastDelete(iv_web_result res) {
    Check(!pending_deletes.empty(), "pending_deletes non-empty");
    const PendingDone d = pending_deletes.back();
    pending_deletes.pop_back();
    if (d.cancelled) return;
    d.done(d.context, d.req, res);
  }

  void ResolveLastWrite(iv_web_result res) {
    Check(!pending_writes.empty(), "pending_writes non-empty");
    const PendingDone w = pending_writes.back();
    pending_writes.pop_back();
    if (w.cancelled) return;
    w.done(w.context, w.req, res);
  }

  void EmitOpened(size_t view_idx, int32_t error, const char* why = "") {
    const auto& v = views[view_idx];
    v.callbacks.opened(v.callbacks.context, v.id, error, MakeTextLit(why));
  }

  void EmitState(size_t view_idx, const iv_web_state& st) {
    const auto& v = views[view_idx];
    v.callbacks.state(v.callbacks.context, v.id, &st);
  }

  int32_t EmitKey(size_t view_idx, const iv_web_key& k) {
    const auto& v = views[view_idx];
    return v.callbacks.key(v.callbacks.context, v.id, &k);
  }
};

FakeWebViewApi* FakeWebViewApi::current = nullptr;

struct RecordingDelegate final : public DrmContainerHostDelegate {
  std::vector<uint64_t> activated;
  std::vector<std::pair<uint64_t, std::string>> failed;
  std::vector<uint64_t> crashed;
  std::vector<DrmNavigationState> nav_states;
  std::vector<DrmHostShortcut> shortcuts;
  std::vector<std::pair<std::string, std::vector<DrmCookieRecord>>> cookies;
  std::vector<bool> focus_events;
  std::vector<bool> fullscreen_events;

  std::function<void()> on_activated;
  std::function<void()> on_failed;
  std::function<void()> on_crashed;
  std::function<void()> on_nav;
  std::function<void()> on_shortcut;
  std::function<void()> on_cookies;
  std::function<void()> on_focus;
  std::function<void()> on_fullscreen;

  void OnDrmContainerActivated(uint64_t generation) override {
    activated.push_back(generation);
    if (on_activated) on_activated();
  }
  void OnDrmContainerActivationFailed(uint64_t generation,
                                      std::string_view reason) override {
    failed.push_back({generation, std::string(reason)});
    if (on_failed) on_failed();
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    crashed.push_back(generation);
    if (on_crashed) on_crashed();
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& state) override {
    nav_states.push_back(state);
    if (on_nav) on_nav();
  }
  void OnDrmHostShortcut(DrmHostShortcut shortcut) override {
    shortcuts.push_back(shortcut);
    if (on_shortcut) on_shortcut();
  }
  void OnDrmCookiesChanged(std::string_view page_url,
                           std::vector<DrmCookieRecord> list) override {
    cookies.push_back({std::string(page_url), std::move(list)});
    if (on_cookies) on_cookies();
  }
  void OnDrmContainerFocusChanged(bool focused) override {
    focus_events.push_back(focused);
    if (on_focus) on_focus();
  }
  void OnDrmContainerFullscreenChanged(bool fullscreen) override {
    fullscreen_events.push_back(fullscreen);
    if (on_fullscreen) on_fullscreen();
  }
};

DrmContainerCreateParams MakeParams(
    DrmContainerBackend backend = DrmContainerBackend::kWebKitFairPlay,
    bool persistent = false,
    bool sync_cookies = false) {
  DrmContainerCreateParams p;
  p.backend = backend;
  p.generation = 1;
  p.initial_url = "https://www.netflix.com/browse";
  p.storage.persistent = persistent;
  p.storage.profile_storage_id = persistent ? "profile-1" : "";
  p.storage.allow_cookie_sync_from_profile = sync_cookies;
  p.storage.allow_cookie_writeback_to_profile = sync_cookies;
  p.bounds = {10, 20, 800, 600, 2.0f, 12};
  p.initially_visible = false;
  p.initially_muted = false;
  return p;
}

DrmCookieRecord MakeCookie(std::string name,
                           std::string value,
                           std::string domain,
                           bool host_only,
                           bool secure = true,
                           bool http_only = true,
                           DrmSameSite same_site = DrmSameSite::kLax,
                           int64_t expires = 1800000000) {
  DrmCookieRecord c;
  c.name = std::move(name);
  c.value = std::move(value);
  c.domain = std::move(domain);
  c.path = "/";
  c.host_only = host_only;
  c.secure = secure;
  c.http_only = http_only;
  c.same_site = same_site;
  c.expires_unix_sec = expires;
  return c;
}

// ---------------------------------------------------------------------------
// 1. Hidden preload activation, failure, and Attach validation
// ---------------------------------------------------------------------------
void TestHiddenPreloadAndValidation() {
  int dummy_parent = 1;
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(host.ReportsCookies(), "ReportsCookies true with valid API");
    Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps) == 0u,
          "pure capabilities mask == 0 with full caps");
    Check(host.unsupported() == 0u &&
              (host.unsupported() & kDrmInvarBlocksRuntimeReady) == 0u,
          "effective unsupported() == 0 with full macOS 14+ caps");

    auto p = MakeParams();
    p.user_agent = "ZanTest/1.0";
    Check(host.Attach(&dummy_parent, p, &del), "Attach hidden preload ok");
    Check(host.IsAlive(), "alive while activating");
    Check(fake.views.size() == 1, "view created immediately without sync");
    Check(fake.views[0].visible == 0, "created hidden");
    Check(fake.views[0].background_playback == 1, "background_playback=1");
    Check(fake.views[0].accept_drops == 0, "accept_drops=0");
    Check(fake.views[0].asks == 0, "asks=0");
    Check(fake.views[0].engine_ui == 0, "engine_ui=0");
    Check(fake.views[0].cookie_count == 0, "options.cookies null");
    Check(fake.views[0].user_agent == "ZanTest/1.0", "user_agent forwarded");
    Check(fake.views[0].place.scale_known == 1u, "scale_known=1");
    Check(fake.views[0].place.radii[0] == 12.0 &&
              fake.views[0].place.radii[3] == 12.0,
          "radii forwarded");

    // Double attach must fail.
    Check(!host.Attach(&dummy_parent, p, &del), "double Attach rejected");

    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.activated.size() == 1 && del.activated[0] == 1,
          "OnDrmContainerActivated fired");

    host.SetVisible(true);
    Check(fake.visible_calls.size() == 1 && fake.visible_calls[0] == 1,
          "SetVisible(true) -> set_visible(1)");

    // Negative bounds clamp to 0.0 in iv_web_place.
    host.SetBounds({-5, -10, -200, -100, 1.0f, -4});
    Check(!fake.place_calls.empty() && fake.place_calls.back().width == 0.0 &&
              fake.place_calls.back().height == 0.0 &&
              fake.place_calls.back().radii[0] == 0.0,
          "negative bounds width/height/radius clamp to 0.0");

    // Reparent helper.
    int parent2 = 2;
    DrmContainerBounds b2{5, 6, 900, 700, 1.0f, 8};
    Check(host.Reparent(&parent2, b2), "Reparent succeeds");
    Check(fake.reparent_calls.size() == 1 &&
              fake.reparent_calls[0].first == &parent2 &&
              fake.reparent_calls[0].second.width == 900.0,
          "set_parent called with new parent and bounds");

    // Reparent failure leaves bounds/parent unchanged and returns false.
    int parent3 = 3;
    fake.fail_set_parent = true;
    DrmContainerBounds b3{9, 9, 320, 240, 1.0f, 0};
    Check(!host.Reparent(&parent3, b3), "Reparent returns false on set_parent fail");
    fake.fail_set_parent = false;
    // SetBounds with b2 is still deduplicated because failed Reparent did not overwrite bounds_.
    const size_t places_before = fake.place_calls.size();
    host.SetBounds(b2);
    Check(fake.place_calls.size() == places_before,
          "failed Reparent preserved previous bounds_");

    host.DetachAndDestroy();
    Check(!host.IsAlive(), "dead after detach");
    Check(fake.store_clear_calls == 0, "store_clear never called");
    // Verify destroy happened before store_close.
    size_t destroy_idx = fake.call_log.size();
    size_t close_idx = fake.call_log.size();
    for (size_t i = 0; i < fake.call_log.size(); ++i) {
      if (fake.call_log[i] == "destroy") destroy_idx = i;
      if (fake.call_log[i] == "store_close") close_idx = i;
    }
    Check(destroy_idx < close_idx, "destroy strictly before store_close");
  }

  // opened(IV_WEB_ERROR_LOAD) fails activation and destroys view + store.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(host.Attach(&dummy_parent, MakeParams(), &del), "Attach ok");
    fake.EmitOpened(0, IV_WEB_ERROR_LOAD, "net::ERR_TIMED_OUT");
    Check(del.failed.size() == 1 && del.failed[0].first == 1 &&
              del.failed[0].second == "net::ERR_TIMED_OUT",
          "opened error -> OnDrmContainerActivationFailed");
    Check(!host.IsAlive(), "not alive after activation failed");
    Check(fake.views[0].destroyed, "view destroyed on activation failure");
    Check(fake.closed_stores.size() == 1, "store closed on activation failure");
  }

  // Sync create failure closes store and emits zero delegate callbacks.
  {
    FakeWebViewApi fake;
    fake.fail_create = true;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(!host.Attach(&dummy_parent, MakeParams(), &del),
          "sync create failure returns false");
    Check(fake.closed_stores.size() == 1, "store closed on sync create fail");
    Check(del.failed.empty() && del.activated.empty(),
          "no delegate callbacks on sync Attach failure");
  }

  // Invalid API / params checks.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost null_host(nullptr);
    Check(!null_host.ReportsCookies(), "null api -> ReportsCookies false");
    Check(!null_host.Attach(&dummy_parent, MakeParams(), &del),
          "null api Attach fails");

    ZanWebViewApi bad_ver = fake.api;
    bad_ver.abi_version = 99;
    DrmWebViewContainerHost bad_ver_host(&bad_ver);
    Check(!bad_ver_host.ReportsCookies(), "bad abi_version rejected");

    ZanWebViewApi missing_fn = fake.api;
    missing_fn.cookies_delete = nullptr;
    DrmWebViewContainerHost missing_fn_host(&missing_fn);
    Check(!missing_fn_host.ReportsCookies(), "missing fn ptr rejected");

    // Cookies passed when allow_cookie_sync_from_profile is false.
    auto bad_p = MakeParams();
    bad_p.initial_cookies.push_back(
        MakeCookie("sid", "1", "netflix.com", false));
    DrmWebViewContainerHost host(&fake.api);
    Check(!host.Attach(&dummy_parent, bad_p, &del),
          "initial_cookies without sync flag rejected");
  }
}

// ---------------------------------------------------------------------------
// 2. Full 4-step initial cookie reconciliation (happy + all fail-closed)
// ---------------------------------------------------------------------------
void TestCookieReconciliation() {
  int dummy_parent = 1;

  // Happy path: delete stale domain (.netflix.com) & host-only (www.netflix.com),
  // write new cookies (all SameSite variants), read back with value check,
  // then create view carrying bounds/muted/zoom updated during sync.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);

    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {
        MakeCookie("nf_auth", "tok123", "netflix.com", false, true, true,
                   DrmSameSite::kUnspecified),
        MakeCookie("nf_none", "v2", "netflix.com", false, true, false,
                   DrmSameSite::kNone),
        MakeCookie("nf_lax", "v3", "www.netflix.com", true, true, true,
                   DrmSameSite::kLax),
        MakeCookie("nf_strict", "v4", "www.netflix.com", true, false, false,
                   DrmSameSite::kStrict, 0),
    };
    Check(host.Attach(&dummy_parent, p, &del), "Attach with cookie sync ok");
    Check(fake.views.empty(), "view NOT created before cookie reconciliation");
    Check(fake.pending_reads.size() == 1, "Step 1 cookies_for_url issued");

    // Update bounds, muted, and zoom while reconciliation is in flight.
    DrmContainerBounds new_b{1, 2, 1024, 768, 2.0f, 16};
    host.SetBounds(new_b);
    host.SetMuted(true);
    host.SetZoomFactor(1.25);
    Check(fake.zoom_calls.empty(), "zoom deferred until view created");

    // Step 1 response: 2 stale cookies (1 domain with leading dot, 1 host-only).
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "old_dom", "x",
             ".Netflix.COM", "/"},
            {1, 1, 0, IV_WEB_SAME_SITE_LAX, 0.0, "old_host", "y",
             "www.netflix.com", "/"},
        });
    Check(fake.pending_deletes.size() == 1, "Step 2 cookies_delete issued");
    Check(fake.deleted_keys.size() == 2, "2 stale cookies deleted");
    Check(fake.deleted_keys[0].name == "old_dom" &&
              fake.deleted_keys[0].domain == ".netflix.com",
          "domain cookie delete key has leading dot");
    Check(fake.deleted_keys[1].name == "old_host" &&
              fake.deleted_keys[1].domain == "www.netflix.com",
          "host-only cookie delete key has NO leading dot");

    // Step 2 response: deleted OK.
    fake.ResolveLastDelete(IV_WEB_OK);
    Check(fake.pending_writes.size() == 1, "Step 3 cookies_set issued");
    Check(fake.written_cookies.size() == 4, "4 cookies written");
    Check(fake.written_cookies[0].same_site == IV_WEB_SAME_SITE_UNSPECIFIED &&
              fake.written_cookies[0].host_only == 0 &&
              fake.written_cookies[0].http_only == 1,
          "Unspecified SameSite written");
    Check(fake.written_cookies[1].same_site == IV_WEB_SAME_SITE_NONE,
          "None SameSite written");
    Check(fake.written_cookies[2].same_site == IV_WEB_SAME_SITE_LAX &&
              fake.written_cookies[2].host_only == 1,
          "Lax host_only written");
    Check(fake.written_cookies[3].same_site == IV_WEB_SAME_SITE_STRICT &&
              fake.written_cookies[3].expires_unix == 0.0,
          "Strict session cookie written");

    // Step 3 response: written OK -> Step 4 read-back.
    fake.ResolveLastWrite(IV_WEB_OK);
    Check(fake.pending_reads.size() == 1, "Step 4 read-back issued");

    // Step 4 response: WKWebView returns domain cookies with leading dot and
    // Secure+Unspecified as None (macOS quirk).
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_NONE, 1800000000.0, "nf_auth", "tok123",
             ".netflix.com", "/"},
            {0, 1, 0, IV_WEB_SAME_SITE_NONE, 1800000000.0, "nf_none", "v2",
             ".netflix.com", "/"},
            {1, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "nf_lax", "v3",
             "www.netflix.com", "/"},
            {1, 0, 0, IV_WEB_SAME_SITE_STRICT, 0.0, "nf_strict", "v4",
             "www.netflix.com", "/"},
        });
    Check(fake.views.size() == 1, "view created after Step 4 passed");
    Check(fake.views[0].place.width == 1024.0 &&
              fake.views[0].place.radii[0] == 16.0,
          "latest bounds applied to create");
    Check(fake.views[0].muted == 1, "latest muted applied to create");
    Check(fake.zoom_calls.size() == 1 && fake.zoom_calls[0] == 1.25,
          "pending zoom applied immediately after create");
    Check(fake.store_clear_calls == 0, "persistent store never cleared");
  }

  // Step 1 read failed -> cookie-store-unread.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_FAILED, {});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "Step 1 read failure -> cookie-store-unread");
    Check(fake.views.empty(), "no view created on Step 1 failure");
  }

  // Step 2 delete failed -> stale-cookie.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "stale", "1", ".netflix.com",
          "/"}});
    fake.ResolveLastDelete(IV_WEB_FAILED);
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmStaleCookieFailure,
          "Step 2 delete failure -> stale-cookie");
  }

  // Step 3 write failed -> cookie-not-written.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_FAILED);
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieNotWrittenFailure,
          "Step 3 write failure -> cookie-not-written");
  }

  // P1-1(a): Persistent store has a stale cookie where cookies_delete replies OK
  // yet read-back still holds it (simulating partitioned cookie) -> kDrmStaleCookieFailure.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "P1-1(a) Attach ok");
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "part_stale", "x", ".netflix.com",
          "/"}});
    fake.ResolveLastDelete(IV_WEB_OK);
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "1",
             ".netflix.com", "/"},
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "part_stale", "x",
             ".netflix.com", "/"},
        });
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmStaleCookieFailure,
          "P1-1(a) undeleted residual cookie fails closed with stale-cookie");
  }

  // P1-1(b): Read-back returns 2 identical-identity records (partition collision)
  // -> DrmCheckInitialCookies rejects duplicates with kDrmStaleCookieFailure.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "P1-1(b) Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "1",
             ".netflix.com", "/"},
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "1",
             ".netflix.com", "/"},
        });
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmStaleCookieFailure,
          "P1-1(b) duplicate identity collision -> stale-cookie");
  }

  // Step 3 CHIPS partitioned cookie (same-site ancestor): round-trips on macOS.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    auto chips = MakeCookie("chips", "1", "netflix.com", false);
    chips.partition_site = "netflix.com";
    p.initial_cookies = {chips};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.written_cookies.size() == 1 &&
              fake.written_cookies[0].partition_site == "https://netflix.com" &&
              fake.written_cookies[0].partition_cross_site_ancestor == 0,
          "CHIPS cookie written with https:// partition_site");
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "chips", "1",
          ".netflix.com", "/", "https://netflix.com", 0}});
    Check(fake.views.size() == 1 && del.failed.empty(),
          "CHIPS same-site partitioned cookie round-trips cleanly");
  }
  // CHIPS partition_cross_site_ancestor==true on macOS fails closed.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    auto chips_csa = MakeCookie("chips_csa", "1", "netflix.com", false);
    chips_csa.partition_site = "netflix.com";
    chips_csa.partition_cross_site_ancestor = true;
    p.initial_cookies = {chips_csa};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.written_cookies.empty(),
          "macOS WebKit cross-site-ancestor cookie never written");
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieNotWrittenFailure,
          "macOS WebKit cross-site-ancestor fails closed with cookie-not-written");
  }
  // CHIPS partition_cross_site_ancestor==true with empty partition_site fails closed.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    auto chips2 = MakeCookie("chips2", "1", "netflix.com", false);
    chips2.partition_cross_site_ancestor = true;
    p.initial_cookies = {chips2};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.written_cookies.empty(), "malformed cross-site-ancestor cookie never written");
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieNotWrittenFailure,
          "malformed cross-site-ancestor fails closed");
  }

  // Step 4 read-back: missing cookie -> cookie-not-written.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieNotWrittenFailure,
          "Step 4 missing cookie -> cookie-not-written");
  }

  // Step 4 read-back: extra stale cookie -> stale-cookie.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "1",
             ".netflix.com", "/"},
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "ghost", "2", ".netflix.com",
             "/"},
        });
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmStaleCookieFailure,
          "Step 4 extra stale cookie -> stale-cookie");
  }

  // Step 4 read-back: value mismatch -> cookie-not-written.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "expected", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "wrong",
          ".netflix.com", "/"}});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieNotWrittenFailure,
          "Step 4 value mismatch -> cookie-not-written");
  }

  // Step 4 read-back: malformed domain (host_only with leading dot) -> unread.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "www.netflix.com", true)};
    Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{1, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "a", "1",
          ".www.netflix.com", "/"}});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "Step 4 malformed host_only domain -> cookie-store-unread");
  }

  // Forward-compat stride test for zan_wv_cookie_at.
  {
    struct PaddedCookie {
      iv_web_cookie base;
      uint64_t future_field;
    };
    PaddedCookie arr[2]{};
    arr[0].base.struct_size = sizeof(PaddedCookie);
    arr[0].base.name = MakeTextLit("first");
    arr[1].base.struct_size = sizeof(PaddedCookie);
    arr[1].base.name = MakeTextLit("second");
    const iv_web_cookie* c0 = zan_wv_cookie_at(&arr[0].base, 0);
    const iv_web_cookie* c1 = zan_wv_cookie_at(&arr[0].base, 1);
    Check(c0 && CopyText(c0->name) == "first", "zan_wv_cookie_at[0]");
    Check(c1 && CopyText(c1->name) == "second",
          "zan_wv_cookie_at[1] uses struct_size stride");

    // Undersized struct_size (< sizeof(iv_web_cookie)) is rejected for index > 0.
    iv_web_cookie undersized{};
    undersized.struct_size = sizeof(uint32_t);
    Check(zan_wv_cookie_at(&undersized, 1) == nullptr,
          "zan_wv_cookie_at rejects struct_size < sizeof(iv_web_cookie)");
  }
}

// ---------------------------------------------------------------------------
// 3. Runtime capabilities & DrmWebViewUnsupportedMask
// ---------------------------------------------------------------------------
void TestCapabilitiesMask() {
  int dummy_parent = 1;
  Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps) == 0u,
        "full macOS 14+ caps -> 0 pure capability unsupported bits");
  Check(DrmWebViewUnsupportedMask(kFullMacCaps) == 0u,
        "full macOS 14+ caps -> 0 effective unsupported bits");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps) & kDrmInvarBlocksRuntimeReady) ==
            0u,
        "effective mask clears runtime-readiness blockers on full macOS 14+ caps");
  Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_KEEP) ==
            kDrmInvarNoCookieReconcile,
        "missing CAN_KEEP -> kDrmInvarNoCookieReconcile");
  Check((DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_KEEP) &
         kDrmInvarBlocksRuntimeReady) != 0u,
        "missing CAN_KEEP blocks runtime readiness in capabilities mask");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_KEEP) &
         kDrmInvarBlocksRuntimeReady) != 0u,
        "missing CAN_KEEP blocks runtime readiness in effective mask");
  Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_MUTE) ==
            kDrmInvarNoMute,
        "missing CAN_MUTE -> kDrmInvarNoMute");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_MUTE) &
         kDrmInvarNoMute) == kDrmInvarNoMute &&
            (DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_MUTE) &
             kDrmInvarBlocksRuntimeReady) != 0u,
        "missing CAN_MUTE blocks runtime readiness in effective mask");
  Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_HEAR) ==
            kDrmInvarNoAudible,
        "missing CAN_HEAR -> kDrmInvarNoAudible");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_HEAR) &
         kDrmInvarBlocksRuntimeReady) == 0u,
        "missing CAN_HEAR alone does not block runtime readiness");
  Check(DrmWebViewCapabilitiesUnsupportedMask(kFullMacCaps &
                                              ~IV_WEB_KEYS_BEFORE_PAGE) ==
            kDrmInvarNoShortcuts,
        "missing KEYS_BEFORE_PAGE -> kDrmInvarNoShortcuts");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_KEYS_BEFORE_PAGE) &
         kDrmInvarNoShortcuts) == kDrmInvarNoShortcuts &&
            (DrmWebViewUnsupportedMask(kFullMacCaps &
                                       ~IV_WEB_KEYS_BEFORE_PAGE) &
             kDrmInvarBlocksRuntimeReady) != 0u,
        "missing KEYS_BEFORE_PAGE blocks runtime readiness in effective mask");
  Check(DrmWebViewCapabilitiesUnsupportedMask(0u) == kDrmInvarBlocksRuntimeReady,
        "missing CAN_SHOW -> full blocking mask");
  Check((DrmWebViewUnsupportedMask(kFullMacCaps & ~IV_WEB_CAN_SHOW) &
         kDrmInvarBlocksRuntimeReady) == kDrmInvarBlocksRuntimeReady,
        "missing CAN_SHOW -> full blocking bits in effective mask");

  // HasValidDrmWebViewApi & IsMacDrmWebViewRuntimeReady runtime gate checks.
  {
    Check(!HasValidDrmWebViewApi(nullptr), "null API table rejected");
    Check(!IsMacDrmWebViewRuntimeReady(nullptr),
          "null API table -> runtime not ready");

    FakeWebViewApi fake;
    fake.caps = kFullMacCaps;
    Check(HasValidDrmWebViewApi(&fake.api), "complete API table accepted");
    Check(IsMacDrmWebViewRuntimeReady(&fake.api),
          "full macOS 14+ caps -> runtime ready");

    fake.caps = kFullMacCaps & ~IV_WEB_CAN_HEAR;
    Check(IsMacDrmWebViewRuntimeReady(&fake.api),
          "full caps without CAN_HEAR -> still runtime ready");

    for (uint64_t missing_bit :
         {static_cast<uint64_t>(IV_WEB_CAN_SHOW),
          static_cast<uint64_t>(IV_WEB_CAN_KEEP),
          static_cast<uint64_t>(IV_WEB_CAN_MUTE),
          static_cast<uint64_t>(IV_WEB_KEYS_BEFORE_PAGE)}) {
      fake.caps = kFullMacCaps & ~missing_bit;
      Check(!IsMacDrmWebViewRuntimeReady(&fake.api),
            "missing required capability bit -> runtime not ready");
    }

    fake.caps = kFullMacCaps;
    ZanWebViewApi broken_size = fake.api;
    broken_size.struct_size = sizeof(uint32_t);
    Check(!HasValidDrmWebViewApi(&broken_size) &&
              !IsMacDrmWebViewRuntimeReady(&broken_size),
          "undersized API struct rejected");

    ZanWebViewApi broken_ver = fake.api;
    broken_ver.abi_version = 0;
    Check(!HasValidDrmWebViewApi(&broken_ver) &&
              !IsMacDrmWebViewRuntimeReady(&broken_ver),
          "wrong ABI version rejected");

    auto check_null_fn = [&](auto clear_field, const char* field_name) {
      ZanWebViewApi broken = fake.api;
      clear_field(broken);
      std::string msg = std::string("API table missing ") + field_name + " rejected";
      Check(!HasValidDrmWebViewApi(&broken) &&
                !IsMacDrmWebViewRuntimeReady(&broken),
            msg.c_str());
    };
    check_null_fn([](ZanWebViewApi& a) { a.capabilities = nullptr; }, "capabilities");
    check_null_fn([](ZanWebViewApi& a) { a.store_open = nullptr; }, "store_open");
    check_null_fn([](ZanWebViewApi& a) { a.store_close = nullptr; }, "store_close");
    check_null_fn([](ZanWebViewApi& a) { a.cookies_for_url = nullptr; }, "cookies_for_url");
    check_null_fn([](ZanWebViewApi& a) { a.cookies_set = nullptr; }, "cookies_set");
    check_null_fn([](ZanWebViewApi& a) { a.cookies_delete = nullptr; }, "cookies_delete");
    check_null_fn([](ZanWebViewApi& a) { a.cancel = nullptr; }, "cancel");
    check_null_fn([](ZanWebViewApi& a) { a.create = nullptr; }, "create");
    check_null_fn([](ZanWebViewApi& a) { a.destroy = nullptr; }, "destroy");
    check_null_fn([](ZanWebViewApi& a) { a.set_place = nullptr; }, "set_place");
    check_null_fn([](ZanWebViewApi& a) { a.set_visible = nullptr; }, "set_visible");
    check_null_fn([](ZanWebViewApi& a) { a.set_parent = nullptr; }, "set_parent");
    check_null_fn([](ZanWebViewApi& a) { a.load = nullptr; }, "load");
    check_null_fn([](ZanWebViewApi& a) { a.go = nullptr; }, "go");
    check_null_fn([](ZanWebViewApi& a) { a.reload = nullptr; }, "reload");
    check_null_fn([](ZanWebViewApi& a) { a.stop = nullptr; }, "stop");
    check_null_fn([](ZanWebViewApi& a) { a.set_zoom = nullptr; }, "set_zoom");
    check_null_fn([](ZanWebViewApi& a) { a.set_muted = nullptr; }, "set_muted");
    check_null_fn([](ZanWebViewApi& a) { a.set_background_playback = nullptr; }, "set_background_playback");
    check_null_fn([](ZanWebViewApi& a) { a.focus = nullptr; }, "focus");
  }

  // Missing CAN_SHOW refuses Attach & ReportsCookies.
  {
    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(!host.ReportsCookies(), "no CAN_SHOW -> ReportsCookies false");
    Check(!host.Attach(&dummy_parent, MakeParams(), &del),
          "no CAN_SHOW -> Attach false");
  }

  // Missing CAN_KEEP refuses persistent store, allows non-persistent.
  {
    FakeWebViewApi fake;
    fake.caps = kFullMacCaps & ~IV_WEB_CAN_KEEP;
    RecordingDelegate del;
    DrmWebViewContainerHost h1(&fake.api);
    Check(!h1.Attach(&dummy_parent,
                     MakeParams(DrmContainerBackend::kWebKitFairPlay, true,
                                false),
                     &del),
          "no CAN_KEEP -> persistent Attach false");
    DrmWebViewContainerHost h2(&fake.api);
    Check(h2.Attach(&dummy_parent,
                    MakeParams(DrmContainerBackend::kWebKitFairPlay, false,
                               false),
                    &del),
          "no CAN_KEEP -> non-persistent Attach ok");
  }

  // Missing CAN_MUTE clamps CreateView opts.muted to 0 and skips set_muted;
  // missing CAN_HEAR clamps audible.
  {
    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto mp = MakeParams();
    mp.initially_muted = true;
    Check(host.Attach(&dummy_parent, mp, &del), "Attach ok");
    Check(fake.views[0].muted == 0,
          "CreateView opts.muted clamped to 0 when CAN_MUTE absent");
    host.SetMuted(false);
    host.SetMuted(true);
    Check(fake.mute_calls.empty(), "SetMuted skipped when CAN_MUTE absent");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.audible = 1;
    fake.EmitState(0, st);
    Check(del.nav_states.size() == 1 && !del.nav_states[0].is_audible,
          "audible clamped false when CAN_HEAR absent");
  }
}

// ---------------------------------------------------------------------------
// 4. Shortcut classification (macOS + Windows)
// ---------------------------------------------------------------------------
void TestShortcutClassification() {
  auto make_key = [](int32_t phase, uint32_t code, uint32_t mods, int32_t down,
                     const char* key) {
    iv_web_key k{};
    k.struct_size = sizeof(k);
    k.phase = phase;
    k.key_code = code;
    k.mods = mods;
    k.down = down;
    k.key = MakeTextLit(key);
    return k;
  };

  // macOS QWERTY.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 13, IV_WEB_MOD_COMMAND, 1, "w")) ==
            DrmHostShortcut::kCloseTab,
        "macOS Cmd+W -> kCloseTab");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 15,
                     IV_WEB_MOD_COMMAND | IV_WEB_MOD_SHIFT, 1, "r")) ==
            DrmHostShortcut::kReloadBypassCache,
        "macOS Cmd+Shift+R -> kReloadBypassCache");

  // macOS AZERTY: Cmd+Z has physical key_code=13 (ANSI W) but logical key="z"
  // -> MUST return kNone so Undo stays with the page!
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 13, IV_WEB_MOD_COMMAND, 1, "z")) ==
            DrmHostShortcut::kNone,
        "AZERTY Cmd+Z (key_code=13) stays kNone");
  // AZERTY Cmd+W has physical key_code=6 (ANSI Z) and logical key="w" -> kCloseTab.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 6, IV_WEB_MOD_COMMAND, 1, "w")) ==
            DrmHostShortcut::kCloseTab,
        "AZERTY Cmd+W (key_code=6) -> kCloseTab");

  // macOS Dvorak: Cmd+',' at physical key_code=13 -> kNone.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 13, IV_WEB_MOD_COMMAND, 1, ",")) ==
            DrmHostShortcut::kNone,
        "Dvorak Cmd+, (key_code=13) stays kNone");

  // macOS Cyrillic (Russian): non-ASCII "ц" + hardware key_code=13 -> kCloseTab.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 13, IV_WEB_MOD_COMMAND, 1,
                     "\xD1\x86")) == DrmHostShortcut::kCloseTab,
        "Cyrillic Cmd+ц (key_code=13) -> kCloseTab");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 17, IV_WEB_MOD_COMMAND, 1,
                     "\xD0\xB5")) == DrmHostShortcut::kNewTab,
        "Cyrillic Cmd+е (key_code=17) -> kNewTab");

  // macOS Ctrl+Tab / Ctrl+Shift+Tab (0x19 and key_code=48).
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 48, IV_WEB_MOD_CONTROL, 1,
                     "\x19")) == DrmHostShortcut::kPrevTab,
        "macOS Ctrl+0x19 -> kPrevTab");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 48, IV_WEB_MOD_CONTROL, 1, "")) ==
            DrmHostShortcut::kNextTab,
        "macOS Ctrl+key_code=48 -> kNextTab");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 48,
                     IV_WEB_MOD_CONTROL | IV_WEB_MOD_SHIFT, 1, "")) ==
            DrmHostShortcut::kPrevTab,
        "macOS Ctrl+Shift+key_code=48 -> kPrevTab");

  // Windows: F5, Ctrl+F5, AltGr pass-through, VK fallback for non-ASCII.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebView2,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 0x74, 0, 1, "F5")) ==
            DrmHostShortcut::kReload,
        "Win F5 -> kReload");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebView2,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 0x74, IV_WEB_MOD_CONTROL, 1,
                     "F5")) == DrmHostShortcut::kReloadBypassCache,
        "Win Ctrl+F5 -> kReloadBypassCache");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebView2,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 0x57,
                     IV_WEB_MOD_CONTROL | IV_WEB_MOD_ALT, 1, "w")) ==
            DrmHostShortcut::kNone,
        "Win AltGr (Ctrl+Alt) stays kNone");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebView2,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 0x57, IV_WEB_MOD_CONTROL, 1,
                     "\xD1\x86")) == DrmHostShortcut::kCloseTab,
        "Win Cyrillic Ctrl+ц (VK 'W') -> kCloseTab");

  // Key-up (down==0) and AFTER_PAGE always return kNone.
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_BEFORE_PAGE, 13, IV_WEB_MOD_COMMAND, 0, "w")) ==
            DrmHostShortcut::kNone,
        "down==0 -> kNone");
  Check(ClassifyWebViewDrmKey(
            DrmContainerBackend::kWebKitFairPlay,
            make_key(IV_WEB_KEY_AFTER_PAGE, 13, IV_WEB_MOD_COMMAND, 1, "w")) ==
            DrmHostShortcut::kNone,
        "AFTER_PAGE -> kNone");
}

// ---------------------------------------------------------------------------
// 5. Focus state machine
// ---------------------------------------------------------------------------
void TestFocusStateMachine() {
  int dummy_parent = 1;
  FakeWebViewApi fake;
  RecordingDelegate del;
  DrmWebViewContainerHost host(&fake.api);
  Check(host.Attach(&dummy_parent, MakeParams(), &del), "Attach ok");

  // Focus before activation or while hidden is a no-op.
  host.Focus();
  Check(fake.focus_calls == 0, "Focus no-op while activating");
  fake.EmitOpened(0, IV_WEB_ERROR_NONE);
  host.Focus();
  Check(fake.focus_calls == 0, "Focus no-op while hidden");

  // Show and focus.
  host.SetVisible(true);
  host.Focus();
  Check(fake.focus_calls == 1, "Focus forwarded when active & visible");

  iv_web_state st{};
  st.struct_size = sizeof(st);
  st.changed = IV_WEB_CHANGED_FOCUS;
  st.focused = 1;
  fake.EmitState(0, st);
  Check(del.focus_events.size() == 1 && del.focus_events[0] == true,
        "focus true emitted");

  // Hide silently clears focus (does NOT emit false).
  host.SetVisible(false);
  Check(del.focus_events.size() == 1,
        "SetVisible(false) silently clears focus without emitting false");

  // Show again and regain focus -> MUST emit true again!
  host.SetVisible(true);
  fake.EmitState(0, st);
  Check(del.focus_events.size() == 2 && del.focus_events[1] == true,
        "regaining focus after hide+show re-emits true");

  // Lose focus while visible -> emits false.
  st.focused = 0;
  fake.EmitState(0, st);
  Check(del.focus_events.size() == 3 && del.focus_events[2] == false,
        "blur while visible emits false");
}

// ---------------------------------------------------------------------------
// 6. Crash vs non-fatal errors
// ---------------------------------------------------------------------------
void TestCrashAndErrors() {
  int dummy_parent = 1;
  const int32_t fatal_errors[] = {IV_WEB_ERROR_RENDERER_GONE,
                                  IV_WEB_ERROR_BROWSER_GONE,
                                  IV_WEB_ERROR_STORE_CLEARED};
  for (int32_t err : fatal_errors) {
    // During kActivating -> OnDrmContainerActivationFailed.
    {
      FakeWebViewApi fake;
      RecordingDelegate del;
      DrmWebViewContainerHost host(&fake.api);
      Check(host.Attach(&dummy_parent, MakeParams(), &del), "Attach ok");
      iv_web_state st{};
      st.struct_size = sizeof(st);
      st.changed = IV_WEB_CHANGED_ERROR;
      st.error = err;
      fake.EmitState(0, st);
      Check(del.failed.size() == 1 && del.crashed.empty(),
            "fatal error during kActivating -> activation failed");
      Check(!host.IsAlive(), "dead after activating fatal error");
    }
    // During kActive -> OnDrmContainerCrashed.
    {
      FakeWebViewApi fake;
      RecordingDelegate del;
      DrmWebViewContainerHost host(&fake.api);
      Check(host.Attach(&dummy_parent, MakeParams(), &del), "Attach ok");
      fake.EmitOpened(0, IV_WEB_ERROR_NONE);
      iv_web_state st{};
      st.struct_size = sizeof(st);
      st.changed = IV_WEB_CHANGED_ERROR;
      st.error = err;
      fake.EmitState(0, st);
      Check(del.crashed.size() == 1 && del.failed.empty(),
            "fatal error during kActive -> OnDrmContainerCrashed");
      Check(!host.IsAlive(), "dead after crash");
    }
  }

  // Non-fatal errors (LOAD, UNRESPONSIVE) during kActive do NOT crash.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(host.Attach(&dummy_parent, MakeParams(), &del), "Attach ok");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_ERROR;
    st.error = IV_WEB_ERROR_LOAD;
    fake.EmitState(0, st);
    st.error = IV_WEB_ERROR_UNRESPONSIVE;
    fake.EmitState(0, st);
    Check(del.crashed.empty() && host.IsAlive(),
          "LOAD / UNRESPONSIVE after activation are not crashes");
  }
}

// ---------------------------------------------------------------------------
// 7. Cookie writeback, throttling, error dropping, macOS vs Windows SameSite
// ---------------------------------------------------------------------------
void TestCookieWriteback() {
  int dummy_parent = 1;
  int64_t now_sec = 1000;
  FakeWebViewApi fake;
  RecordingDelegate del;
  DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay,
                               [&now_sec]() { return now_sec; });

  auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
  p.initially_visible = true;
  Check(host.Attach(&dummy_parent, p, &del), "Attach ok");
  fake.ResolveLastRead(IV_WEB_OK, {});
  fake.ResolveLastRead(IV_WEB_OK, {});
  fake.EmitOpened(0, IV_WEB_ERROR_NONE);

  // Navigation load completion triggers writeback.
  iv_web_state st{};
  st.struct_size = sizeof(st);
  st.url = MakeTextLit("https://www.netflix.com/browse");
  st.loading = 1;
  fake.EmitState(0, st);
  Check(fake.pending_reads.empty(), "no writeback while loading");

  st.loading = 0;
  fake.EmitState(0, st);
  Check(fake.pending_reads.size() == 1, "writeback triggered on load finish");
  // macOS maps IV_WEB_SAME_SITE_NONE -> DrmSameSite::kUnspecified.
  fake.ResolveLastRead(
      IV_WEB_OK,
      {{0, 1, 1, IV_WEB_SAME_SITE_NONE, 1800000000.0, "sid", "v1",
        ".netflix.com", "/"}});
  Check(del.cookies.size() == 1 &&
            del.cookies[0].first == "https://www.netflix.com/browse" &&
            del.cookies[0].second.size() == 1 &&
            del.cookies[0].second[0].same_site == DrmSameSite::kUnspecified,
        "macOS Secure+None reported as kUnspecified");

  // Same host reload within 10s is throttled and marks pending (not dropped!).
  now_sec += 5;
  st.loading = 1;
  fake.EmitState(0, st);
  st.loading = 0;
  fake.EmitState(0, st);
  Check(fake.pending_reads.empty(), "same-host writeback throttled <10s");
  // Flushing before 10s is a no-op; advancing clock + Flush delivers pending!
  host.FlushPendingCookieWritebackIfDue();
  Check(fake.pending_reads.empty(), "Flush before 10s does not fire");
  now_sec += kDrmCookieReportMinIntervalSec;
  host.FlushPendingCookieWritebackIfDue();
  Check(fake.pending_reads.size() == 1,
        "FlushPendingCookieWritebackIfDue delivers pending after 10s");
  fake.ResolveLastRead(
      IV_WEB_OK,
      {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v2",
        ".netflix.com", "/"}});
  Check(del.cookies.size() == 2, "flushed pending writeback delivered");

  // Rapid same-host replaceState (different paths) while read is in flight
  // MUST NOT cancel the in-flight read (prevents starvation).
  now_sec += kDrmCookieReportMinIntervalSec;
  st.url = MakeTextLit("https://www.netflix.com/watch/101");
  st.loading = 0;
  fake.EmitState(0, st);
  Check(fake.pending_reads.size() == 1, "in-flight writeback started");
  const size_t cancels_before = fake.cancelled_reqs.size();
  st.url = MakeTextLit("https://www.netflix.com/watch/102");
  fake.EmitState(0, st);
  st.url = MakeTextLit("https://www.netflix.com/watch/103");
  fake.EmitState(0, st);
  Check(fake.cancelled_reqs.size() == cancels_before &&
            fake.pending_reads.size() == 1,
        "same-host replaceState does not cancel in-flight writeback");
  fake.ResolveLastRead(
      IV_WEB_OK,
      {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v3",
        ".netflix.com", "/"}});
  Check(del.cookies.size() == 3, "in-flight read completed without starvation");

  // Clock rollback (now < last_writeback_sec) is treated as expired.
  now_sec -= 50;
  host.FlushPendingCookieWritebackIfDue();
  Check(fake.pending_reads.size() == 1,
        "clock rollback treated as expired for pending writeback");
  fake.ResolveLastRead(
      IV_WEB_OK,
      {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v4",
        ".netflix.com", "/"}});
  Check(del.cookies.size() == 4, "post-rollback writeback delivered");

  // SetVisible(false) bypasses throttle immediately.
  host.SetVisible(false);
  Check(fake.pending_reads.size() == 1,
        "SetVisible(false) bypasses 10s throttle");
  // Failed read is silently dropped (never reports empty list).
  fake.ResolveLastRead(IV_WEB_FAILED, {});
  Check(del.cookies.size() == 4, "failed writeback read silently dropped");

  // After >= 10s, same-host reload triggers writeback again.
  host.SetVisible(true);
  now_sec += kDrmCookieReportMinIntervalSec;
  st.loading = 1;
  fake.EmitState(0, st);
  st.loading = 0;
  fake.EmitState(0, st);
  Check(fake.pending_reads.size() == 1, "writeback resumes after >=10s");
  // Single malformed cookie drops whole batch.
  fake.ResolveLastRead(
      IV_WEB_OK,
      {
          {0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "good", "1", ".netflix.com",
           "/"},
          {1, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "bad", "2", ".bad.netflix.com",
           "/"},
      });
  Check(del.cookies.size() == 4, "malformed cookie drops whole writeback batch");

  // Windows preserves IV_WEB_SAME_SITE_NONE -> DrmSameSite::kNone.
  {
    FakeWebViewApi wfake;
    RecordingDelegate wdel;
    DrmWebViewContainerHost whost(&wfake.api, DrmContainerBackend::kWebView2,
                                  [&now_sec]() { return now_sec; });
    auto wp = MakeParams(DrmContainerBackend::kWebView2, true, true);
    Check(whost.Attach(&dummy_parent, wp, &wdel), "Win Attach ok");
    wfake.ResolveLastRead(IV_WEB_OK, {});
    wfake.ResolveLastRead(IV_WEB_OK, {});
    wfake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state wst{};
    wst.struct_size = sizeof(wst);
    wst.url = MakeTextLit("https://www.netflix.com/browse");
    wst.loading = 0;
    wfake.EmitState(0, wst);
    wfake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_NONE, 1800000000.0, "sid", "v1",
          ".netflix.com", "/"}});
    Check(wdel.cookies.size() == 1 &&
              wdel.cookies[0].second[0].same_site == DrmSameSite::kNone,
          "Windows preserves IV_WEB_SAME_SITE_NONE as kNone");
  }

  // Default steady_clock (no now_sec_fn) & state(loading=0) arriving before opened(0).
  {
    FakeWebViewApi dfake;
    RecordingDelegate ddel;
    DrmWebViewContainerHost dhost(&dfake.api,
                                  DrmContainerBackend::kWebKitFairPlay);
    auto dp = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(dhost.Attach(&dummy_parent, dp, &ddel), "default-clock Attach ok");
    dfake.ResolveLastRead(IV_WEB_OK, {});
    dfake.ResolveLastRead(IV_WEB_OK, {});
    // State arrives with url + loading=0 BEFORE opened(0).
    iv_web_state dst{};
    dst.struct_size = sizeof(dst);
    dst.url = MakeTextLit("https://www.netflix.com/browse");
    dst.loading = 0;
    dfake.EmitState(0, dst);
    Check(dfake.pending_reads.empty(),
          "no writeback while still kActivating before opened(0)");
    // opened(0) activates and backfills the first-screen cookie writeback.
    dfake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(dfake.pending_reads.size() == 1,
          "opened(0) triggers writeback when state(loading=0) arrived earlier");
    dfake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v1",
          ".netflix.com", "/"}});
    Check(ddel.cookies.size() == 1 &&
              ddel.cookies[0].first == "https://www.netflix.com/browse",
          "default-clock first-screen writeback delivered");
  }
}

// ---------------------------------------------------------------------------
// 8. Re-entrant DetachAndDestroy from EVERY delegate callback (ASan/UBSan)
// ---------------------------------------------------------------------------
void TestReentrantDetachAllCallbacks() {
  int dummy_parent = 1;

  // 8a. OnDrmContainerActivated (with state(loading=0) already arrived)
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    del.on_activated = [&]() { host.DetachAndDestroy(); };
    Check(host.Attach(&dummy_parent, p, &del), "8a Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(!host.IsAlive() && fake.views[0].destroyed &&
              fake.pending_reads.empty(),
          "8a detached cleanly without post-detach writeback");
  }

  // 8b. OnDrmContainerActivationFailed
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    del.on_failed = [&]() { host.DetachAndDestroy(); };
    Check(host.Attach(&dummy_parent, MakeParams(), &del), "8b Attach");
    fake.EmitOpened(0, IV_WEB_ERROR_LOAD, "fail");
    Check(!host.IsAlive(), "8b idempotent detach");
  }

  // 8c. OnDrmContainerCrashed
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    del.on_crashed = [&]() { host.DetachAndDestroy(); };
    Check(host.Attach(&dummy_parent, MakeParams(), &del), "8c Attach");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.error = IV_WEB_ERROR_RENDERER_GONE;
    fake.EmitState(0, st);
    Check(!host.IsAlive() && fake.views[0].destroyed, "8c detached");
  }

  // 8d. OnDrmNavigationStateChanged (with simultaneous focus + load_finished!)
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "8d Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    del.on_nav = [&]() { host.DetachAndDestroy(); };
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_URL | IV_WEB_CHANGED_FOCUS;
    st.url = MakeTextLit("https://www.netflix.com/watch/1");
    st.focused = 1;
    st.loading = 0;
    fake.EmitState(0, st);
    Check(!host.IsAlive() && del.focus_events.empty() &&
              fake.pending_reads.empty(),
          "8d stopped after nav detach (no focus/writeback)");
  }

  // 8e. OnDrmContainerFocusChanged (with simultaneous load_finished!)
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "8e Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    del.on_focus = [&]() { host.DetachAndDestroy(); };
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_URL | IV_WEB_CHANGED_FOCUS;
    st.url = MakeTextLit("https://www.netflix.com/watch/2");
    st.focused = 1;
    st.loading = 0;
    fake.EmitState(0, st);
    Check(!host.IsAlive() && fake.pending_reads.empty(),
          "8e stopped after focus detach (no writeback)");
  }

  // 8f. OnDrmHostShortcut (must return 1 without touching `this`!)
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    auto host = std::make_unique<DrmWebViewContainerHost>(&fake.api);
    Check(host->Attach(&dummy_parent, MakeParams(), &del), "8f Attach");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    del.on_shortcut = [&]() {
      host->DetachAndDestroy();
      host.reset();  // Destroy host object itself inside callback!
    };
    iv_web_key k{};
    k.struct_size = sizeof(k);
    k.phase = IV_WEB_KEY_BEFORE_PAGE;
    k.key_code = 13;
    k.mods = IV_WEB_MOD_COMMAND;
    k.down = 1;
    k.key = MakeTextLit("w");
    const int32_t consumed = fake.EmitKey(0, k);
    Check(consumed == 1 && host == nullptr,
          "8f OnKey returned 1 with zero UAF after host deleted in callback");
  }

  // 8g. OnDrmCookiesChanged
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "8g Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    del.on_cookies = [&]() { host.DetachAndDestroy(); };
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "a", "1", ".netflix.com", "/"}});
    Check(!host.IsAlive() && fake.views[0].destroyed, "8g detached");
  }
}

// ---------------------------------------------------------------------------
// 9. Real DrmTabController end-to-end integration test
// ---------------------------------------------------------------------------
class IntegrationClient final : public DrmTabControllerClient {
 public:
  explicit IntegrationClient(FakeWebViewApi* fake) : fake_(fake) {}

  std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend backend) override {
    return std::make_unique<DrmWebViewContainerHost>(
        &fake_->api, backend, [this]() { return now_sec; });
  }
  void* GetDrmNativeParentView() override { return &parent_token; }
  DrmContainerBounds GetDrmContainerBounds() override {
    return {0, 0, 1280, 800, 2.0f, 10};
  }
  std::string GetDrmUserAgent(DrmContainerBackend) override { return {}; }
  void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) override {
    retired_hosts.push_back(std::move(host));
  }
  void ScheduleDrmActivationTimeout(uint64_t) override {}
  DrmUrl CanonicalizeDrmUrl(std::string_view spec) override {
    DrmUrl u;
    u.spec = std::string(spec);
    const size_t sep = spec.find("://");
    if (sep == std::string_view::npos) return u;
    u.scheme = std::string(spec.substr(0, sep));
    const std::string_view rest = spec.substr(sep + 3);
    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos) {
      u.host = std::string(rest);
      u.path = "/";
    } else {
      u.host = std::string(rest.substr(0, slash));
      u.path = std::string(rest.substr(slash));
    }
    return u;
  }
  void SetChromiumPageParked(bool parked) override { chromium_parked = parked; }
  bool IsChromiumPageNavigating() override { return false; }
  void LoadUrlInChromium(const DrmUrl& url) override {
    chromium_loaded_urls.push_back(url.spec);
  }
  bool DrmPageAreaHasKeyboard() override { return true; }
  void OnDrmContainerFocusChanged(bool focused) override {
    focus_changes.push_back(focused);
  }
  void RunDrmHostShortcut(DrmHostShortcut shortcut) override {
    shortcuts.push_back(shortcut);
  }
  void ReadProfileCookies(
      const DrmUrl&,
      std::function<void(DrmCookieList)> callback) override {
    callback(profile_cookies);
  }
  void WriteProfileCookies(const DrmUrl&,
                           const DrmCookieList& set,
                           const DrmCookieList& gone) override {
    written_set = set;
    written_gone = gone;
  }
  int64_t NowUnixSec() override { return now_sec; }
  void PersistDrmAutoSwitchOnEme() override {}
  void PersistDrmDenylistDomain(std::string_view) override {}
  void ShowDrmPrompt(const DrmPromptRequest&) override {}
  void HideDrmPrompt() override {}
  void OnDrmDisplayStateChanged() override {}

  FakeWebViewApi* fake_ = nullptr;
  int parent_token = 42;
  int64_t now_sec = 1700000000;
  bool chromium_parked = false;
  DrmCookieList profile_cookies;
  DrmCookieList written_set;
  DrmCookieList written_gone;
  std::vector<std::string> chromium_loaded_urls;
  std::vector<DrmHostShortcut> shortcuts;
  std::vector<bool> focus_changes;
  std::vector<std::unique_ptr<DrmContainerHost>> retired_hosts;
};

void TestEndToEndWithRealController() {
  FakeWebViewApi fake;
  IntegrationClient client(&fake);
  client.profile_cookies = {
      MakeCookie("NetflixId", "secret-token", "netflix.com", false, true, true,
                 DrmSameSite::kLax, 1800000000),
  };

  DrmRoutingConfig cfg;
  DrmTabController controller(&client, DrmPlatform::kMacOS, true, false,
                              "default-profile", cfg, /*shown=*/true);

  // 1. Navigate to Netflix -> hidden preload + 4-step cookie reconciliation.
  const DrmUrl netflix =
      client.CanonicalizeDrmUrl("https://www.netflix.com/browse");
  controller.OnChromiumNavigationCommitted(netflix,
                                           DrmNavigationSource::kBrowser);
  Check(controller.has_host(), "controller attached DrmWebViewContainerHost");
  Check(fake.views.empty(), "view waits for cookie reconciliation");
  Check(fake.pending_reads.size() == 1, "Step 1 read issued");

  fake.ResolveLastRead(IV_WEB_OK, {});
  Check(fake.pending_writes.size() == 1, "Step 3 write issued");
  fake.ResolveLastWrite(IV_WEB_OK);
  Check(fake.pending_reads.size() == 1, "Step 4 read-back issued");
  fake.ResolveLastRead(
      IV_WEB_OK,
      {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "NetflixId",
        "secret-token", ".netflix.com", "/"}});
  Check(fake.views.size() == 1 && fake.views[0].visible == 0,
        "view created hidden after cookie sync");

  // 2. First page commits -> activated -> controller shows container.
  fake.EmitOpened(0, IV_WEB_ERROR_NONE);
  Check(controller.display_state().in_container, "tab is now in container");
  Check(client.chromium_parked, "Chromium page parked");
  Check(!fake.visible_calls.empty() && fake.visible_calls.back() == 1,
        "controller showed container via set_visible(1)");

  // 3. In-container navigation to /watch/42 + Cmd+W + Reload(true).
  iv_web_state st{};
  st.struct_size = sizeof(st);
  st.url = MakeTextLit("https://www.netflix.com/watch/42");
  st.title = MakeTextLit("Film 42");
  st.can_go_back = 1;
  st.loading = 0;
  fake.EmitState(0, st);
  Check(controller.display_state().navigation.url ==
            "https://www.netflix.com/watch/42",
        "navigation state updated");
  Check(controller.display_state().navigation.can_go_back,
        "can_go_back updated");

  iv_web_key cmd_w{};
  cmd_w.struct_size = sizeof(cmd_w);
  cmd_w.phase = IV_WEB_KEY_BEFORE_PAGE;
  cmd_w.key_code = 13;
  cmd_w.mods = IV_WEB_MOD_COMMAND;
  cmd_w.down = 1;
  cmd_w.key = MakeTextLit("w");
  Check(fake.EmitKey(0, cmd_w) == 1, "Cmd+W consumed");
  Check(client.shortcuts.size() == 1 &&
            client.shortcuts[0] == DrmHostShortcut::kCloseTab,
        "Cmd+W forwarded to controller client");

  Check(controller.Reload(true), "Reload(true) handled by container");
  Check(fake.reload_flags.size() == 1 && fake.reload_flags[0] == 1,
        "reload(past_cache=1) called");

  // 4. Leave DRM site -> controller returns to Chromium and destroys host.
  st.url = MakeTextLit("https://news.example.org/top");
  st.title = MakeTextLit("News");
  st.can_go_back = 0;
  fake.EmitState(0, st);
  Check(!controller.display_state().in_container, "left container");
  Check(!client.chromium_parked, "Chromium page unparked");
  Check(fake.views[0].destroyed, "WKWebView destroyed on leave");
  Check(fake.closed_stores.size() == 1, "store closed on leave");
  Check(client.chromium_loaded_urls.size() == 1 &&
            client.chromium_loaded_urls[0] == "https://news.example.org/top",
        "Chromium loaded the leaving URL");
}

// ---------------------------------------------------------------------------
// 10. P3-4 activating focus flush & P2-3 mutant-killer edge-case suite
// ---------------------------------------------------------------------------
void TestEdgeCasesAndMutantKillers() {
  int dummy_parent = 1;

  // 10a. P3-4: OnState(focused=1) during kActivating flushes OnDrmContainerFocusChanged(true)
  // in OnOpened when visible (and respects reentrant DetachAndDestroy).
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams();
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "10a Attach");
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_FOCUS;
    st.focused = 1;
    fake.EmitState(0, st);
    Check(del.focus_events.empty(), "10a focus not emitted while kActivating");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.focus_events.size() == 1 && del.focus_events[0] == true,
          "10a pending focus flushed on OnOpened when visible");
  }
  // Hidden during OnOpened: pending focus is NOT emitted.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams();
    p.initially_visible = false;
    Check(host.Attach(&dummy_parent, p, &del), "10a-hidden Attach");
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_FOCUS;
    st.focused = 1;
    fake.EmitState(0, st);
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.focus_events.empty(), "10a-hidden focus not emitted while hidden");
  }

  // 10b. DetachAndDestroy cancels in-flight initial read `creq` and writeback `wreq`;
  // crash cancels in-flight `wreq`.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10b-creq Attach");
    const iv_web_request creq = fake.pending_reads.back().req;
    host.DetachAndDestroy();
    Check(fake.cancelled_reqs.size() == 1 && fake.cancelled_reqs[0] == creq,
          "10b DetachAndDestroy cancelled exact in-flight creq");
  }
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10b-wreq Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    const iv_web_request wreq = fake.pending_reads.back().req;
    host.DetachAndDestroy();
    Check(fake.cancelled_reqs.size() == 1 && fake.cancelled_reqs[0] == wreq,
          "10b DetachAndDestroy cancelled exact in-flight wreq");
  }
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10b-crash-wreq Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    const iv_web_request wreq = fake.pending_reads.back().req;
    iv_web_state crash{};
    crash.struct_size = sizeof(crash);
    crash.error = IV_WEB_ERROR_RENDERER_GONE;
    fake.EmitState(0, crash);
    Check(del.crashed.size() == 1 && fake.cancelled_reqs.size() == 1 &&
              fake.cancelled_reqs[0] == wreq,
          "10b crash path cancelled exact in-flight wreq");
  }

  // 10c. Stale request IDs, stale view IDs, and undersized struct_size ignored.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10c Attach");
    // Stale initial read req ID ignored.
    const auto r0 = fake.pending_reads.back();
    r0.done(r0.context, r0.req + 999, IV_WEB_FAILED, nullptr, 0);
    Check(del.failed.empty() && host.IsAlive(), "10c stale creq ignored");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    // Stale view ID on OnOpened ignored.
    const auto& v = fake.views[0];
    v.callbacks.opened(v.callbacks.context, v.id + 999, IV_WEB_ERROR_LOAD,
                       MakeTextLit("stale"));
    Check(del.failed.empty() && del.activated.empty(), "10c stale view OnOpened ignored");
    // OnKey while activating returns 0.
    iv_web_key k{};
    k.struct_size = sizeof(k);
    k.phase = IV_WEB_KEY_BEFORE_PAGE;
    k.key_code = 13;
    k.mods = IV_WEB_MOD_COMMAND;
    k.down = 1;
    k.key = MakeTextLit("w");
    Check(fake.EmitKey(0, k) == 0, "10c OnKey while activating returns 0");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    // Stale view ID & undersized struct_size on OnState/OnKey ignored.
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    v.callbacks.state(v.callbacks.context, v.id + 999, &st);
    Check(del.nav_states.empty(), "10c stale view OnState ignored");
    iv_web_state small_st{};
    small_st.struct_size = 4;
    fake.EmitState(0, small_st);
    Check(del.nav_states.empty(), "10c small iv_web_state ignored");
    Check(v.callbacks.key(v.callbacks.context, v.id + 999, &k) == 0,
          "10c stale view OnKey ignored");
    iv_web_key small_k = k;
    small_k.struct_size = 4;
    Check(fake.EmitKey(0, small_k) == 0, "10c small iv_web_key ignored");
    // Stale writeback req ID ignored.
    fake.EmitState(0, st);
    const auto w0 = fake.pending_reads.back();
    w0.done(w0.context, w0.req + 999, IV_WEB_OK, nullptr, 0);
    Check(del.cookies.empty(), "10c stale wreq ignored");
  }

  // 10d. Attach validation rejections.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    auto check_reject = [&](DrmContainerCreateParams bad, void* par,
                            DrmContainerHostDelegate* d,
                            const ZanWebViewApi* api_ptr, const char* label) {
      DrmWebViewContainerHost h(api_ptr);
      Check(!h.Attach(par, bad, d), label);
    };
    auto p0 = MakeParams(); p0.generation = 0;
    check_reject(p0, &dummy_parent, &del, &fake.api, "10d generation==0 rejected");
    auto p1 = MakeParams(); p1.initial_url.clear();
    check_reject(p1, &dummy_parent, &del, &fake.api, "10d empty url rejected");
    auto p2 = MakeParams(); p2.backend = DrmContainerBackend::kWebView2;
    check_reject(p2, &dummy_parent, &del, &fake.api, "10d wrong backend rejected");
    check_reject(MakeParams(), nullptr, &del, &fake.api, "10d null parent rejected");
    check_reject(MakeParams(), &dummy_parent, nullptr, &fake.api, "10d null delegate rejected");
    ZanWebViewApi small_api = fake.api;
    small_api.struct_size = 8;
    check_reject(MakeParams(), &dummy_parent, &del, &small_api, "10d small api struct_size rejected");
  }

  // 10e. Cookie conversion rejections (null utf8 with len>0, NaN/Inf/neg expires,
  // undersized struct_size, count>0 && cookies==nullptr).
  auto check_bad_cookie_read = [&](const iv_web_cookie* ptr, size_t cnt,
                                   const char* label) {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), label);
    fake.ResolveLastReadRaw(IV_WEB_OK, ptr, cnt);
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          label);
  };
  check_bad_cookie_read(nullptr, 1, "10e count>0 && cookies==nullptr rejected");
  {
    iv_web_cookie c{};
    c.struct_size = sizeof(c);
    c.name = {nullptr, 3};
    c.domain = MakeTextLit("netflix.com");
    c.path = MakeTextLit("/");
    check_bad_cookie_read(&c, 1, "10e null utf8 with len>0 rejected");
  }
  {
    iv_web_cookie c{};
    c.struct_size = sizeof(c);
    c.name = MakeTextLit("a");
    c.domain = MakeTextLit("netflix.com");
    c.path = MakeTextLit("/");
    c.expires_unix = std::numeric_limits<double>::quiet_NaN();
    check_bad_cookie_read(&c, 1, "10e NaN expires rejected");
    c.expires_unix = std::numeric_limits<double>::infinity();
    check_bad_cookie_read(&c, 1, "10e Inf expires rejected");
    c.expires_unix = -1.0;
    check_bad_cookie_read(&c, 1, "10e negative expires rejected");
    c.expires_unix = 0.0;
    c.struct_size = 8;
    check_bad_cookie_read(&c, 1, "10e undersized cookie struct_size rejected");
  }

  // 10f. Sync failure branches: cookies_delete, cookies_set, Step 4 read-back.
  {
    FakeWebViewApi fake;
    fake.fail_cookies_delete_sync = true;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10f-del Attach");
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 0.0, "stale", "1", ".netflix.com", "/"}});
    Check(del.failed.size() == 1 && del.failed[0].second == kDrmStaleCookieFailure,
          "10f sync cookies_delete failure -> stale-cookie");
  }
  {
    FakeWebViewApi fake;
    fake.fail_cookies_set_sync = true;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initial_cookies = {MakeCookie("a", "1", "netflix.com", false)};
    Check(host.Attach(&dummy_parent, p, &del), "10f-set Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(del.failed.size() == 1 && del.failed[0].second == kDrmCookieNotWrittenFailure,
          "10f sync cookies_set failure -> cookie-not-written");
  }
  {
    FakeWebViewApi fake;
    fake.fail_cookies_for_url_on_call = 2;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "10f-readback Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "10f sync Step 4 read-back failure -> cookie-store-unread");
  }

  // 10g. SetZoom invalid rejection, SetBounds/SetMuted dedup, dead Navigate/Reparent,
  // allow_cookie_writeback_to_profile==false never writes back.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, false, false);
    Check(host.Attach(&dummy_parent, p, &del), "10g Attach");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    host.SetZoomFactor(0.0);
    host.SetZoomFactor(-1.5);
    host.SetZoomFactor(std::numeric_limits<double>::quiet_NaN());
    host.SetZoomFactor(std::numeric_limits<double>::infinity());
    Check(fake.zoom_calls.empty(), "10g invalid zoom factors rejected");
    const size_t pc0 = fake.place_calls.size();
    host.SetBounds(p.bounds);
    Check(fake.place_calls.size() == pc0, "10g SetBounds dedup");
    host.SetMuted(p.initially_muted);
    Check(fake.mute_calls.empty(), "10g SetMuted dedup");
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    Check(fake.pending_reads.empty(), "10g writeback disabled -> no read");
    host.DetachAndDestroy();
    host.Navigate("https://www.netflix.com/watch/1");
    Check(fake.loaded_urls.empty(), "10g Navigate after dead is no-op");
    Check(!host.Reparent(&dummy_parent, p.bounds), "10g Reparent after dead is false");
  }

  // 10h. Table-driven full macOS & Windows hardware key fallback coverage.
  struct KeyCase {
    DrmContainerBackend backend;
    uint32_t code;
    uint32_t mods;
    DrmHostShortcut want;
  };
  const KeyCase cases[] = {
      {DrmContainerBackend::kWebKitFairPlay, 13, IV_WEB_MOD_COMMAND, DrmHostShortcut::kCloseTab},
      {DrmContainerBackend::kWebKitFairPlay, 17, IV_WEB_MOD_COMMAND, DrmHostShortcut::kNewTab},
      {DrmContainerBackend::kWebKitFairPlay, 37, IV_WEB_MOD_COMMAND, DrmHostShortcut::kFocusLocation},
      {DrmContainerBackend::kWebKitFairPlay, 15, IV_WEB_MOD_COMMAND, DrmHostShortcut::kReload},
      {DrmContainerBackend::kWebKitFairPlay, 15, IV_WEB_MOD_COMMAND | IV_WEB_MOD_SHIFT, DrmHostShortcut::kReloadBypassCache},
      {DrmContainerBackend::kWebKitFairPlay, 48, IV_WEB_MOD_CONTROL, DrmHostShortcut::kNextTab},
      {DrmContainerBackend::kWebKitFairPlay, 48, IV_WEB_MOD_CONTROL | IV_WEB_MOD_SHIFT, DrmHostShortcut::kPrevTab},
      {DrmContainerBackend::kWebKitFairPlay, 24, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomIn},
      {DrmContainerBackend::kWebKitFairPlay, 69, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomIn},
      {DrmContainerBackend::kWebKitFairPlay, 27, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomOut},
      {DrmContainerBackend::kWebKitFairPlay, 78, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomOut},
      {DrmContainerBackend::kWebKitFairPlay, 29, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomReset},
      {DrmContainerBackend::kWebKitFairPlay, 82, IV_WEB_MOD_COMMAND, DrmHostShortcut::kZoomReset},
      {DrmContainerBackend::kWebView2, 0x57, IV_WEB_MOD_CONTROL, DrmHostShortcut::kCloseTab},
      {DrmContainerBackend::kWebView2, 0x54, IV_WEB_MOD_CONTROL, DrmHostShortcut::kNewTab},
      {DrmContainerBackend::kWebView2, 0x4C, IV_WEB_MOD_CONTROL, DrmHostShortcut::kFocusLocation},
      {DrmContainerBackend::kWebView2, 0x52, IV_WEB_MOD_CONTROL, DrmHostShortcut::kReload},
      {DrmContainerBackend::kWebView2, 0x09, IV_WEB_MOD_CONTROL, DrmHostShortcut::kNextTab},
      {DrmContainerBackend::kWebView2, 0x09, IV_WEB_MOD_CONTROL | IV_WEB_MOD_SHIFT, DrmHostShortcut::kPrevTab},
      {DrmContainerBackend::kWebView2, 0x74, 0, DrmHostShortcut::kReload},
      {DrmContainerBackend::kWebView2, 0x74, IV_WEB_MOD_CONTROL, DrmHostShortcut::kReloadBypassCache},
      {DrmContainerBackend::kWebView2, 0x21, IV_WEB_MOD_CONTROL, DrmHostShortcut::kPrevTab},
      {DrmContainerBackend::kWebView2, 0x22, IV_WEB_MOD_CONTROL, DrmHostShortcut::kNextTab},
      {DrmContainerBackend::kWebView2, 0xBB, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomIn},
      {DrmContainerBackend::kWebView2, 0x6B, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomIn},
      {DrmContainerBackend::kWebView2, 0xBD, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomOut},
      {DrmContainerBackend::kWebView2, 0x6D, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomOut},
      {DrmContainerBackend::kWebView2, 0x30, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomReset},
      {DrmContainerBackend::kWebView2, 0x60, IV_WEB_MOD_CONTROL, DrmHostShortcut::kZoomReset},
  };
  for (const auto& tc : cases) {
    iv_web_key ev{};
    ev.struct_size = sizeof(ev);
    ev.phase = IV_WEB_KEY_BEFORE_PAGE;
    ev.key_code = tc.code;
    ev.mods = tc.mods;
    ev.down = 1;
    ev.key = MakeTextLit("\xD1\x86");  // Non-ASCII forces hardware key fallback.
    Check(ClassifyWebViewDrmKey(tc.backend, ev) == tc.want,
          "10h hardware key fallback table");
  }
}

// ---------------------------------------------------------------------------
// 11. Slice M2: CHIPS full path, P2-1/P2-2, and Fable R2 9 mutant killers
// ---------------------------------------------------------------------------
void TestM2ChipsP2AndMutantKillers() {
  int dummy_parent = 1;

  // 11a. CHIPS delete + PSL normalization + non-https skip + invalid empty+csa reject.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    auto psl = [](std::string_view site) -> std::string {
      if (site == "https://www.netflix.com") return "netflix.com";
      if (site == "https://netflix.com") return "netflix.com";
      return {};
    };
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay,
                                 nullptr, psl);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    auto keep = MakeCookie("keep", "v2", "netflix.com", false);
    keep.partition_site = "netflix.com";
    p.initial_cookies = {keep};
    Check(host.Attach(&dummy_parent, p, &del), "11a Attach");

    // Store initially has: stale CHIPS cookie on https://www.netflix.com (normalized to netflix.com),
    // plus an http:// partitioned cookie (must be skipped, not cause failure or delete).
    fake.ResolveLastRead(
        IV_WEB_OK,
        {
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "stale_chips", "old",
             ".netflix.com", "/", "https://www.netflix.com", 0},
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "http_chips", "x",
             ".netflix.com", "/", "http://netflix.com", 0},
            {0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "opaque_chips", "y",
             ".netflix.com", "/", "null", 0},
        });
    Check(fake.deleted_keys.size() == 1 &&
              fake.deleted_keys[0].name == "stale_chips" &&
              fake.deleted_keys[0].domain == ".netflix.com" &&
              fake.deleted_keys[0].partition_site == "https://netflix.com" &&
              fake.deleted_keys[0].partition_cross_site_ancestor == 0,
          "11a stale CHIPS deleted with PSL-normalized https:// partition_site; non-https skipped");
    fake.ResolveLastDelete(IV_WEB_OK);
    Check(fake.written_cookies.size() == 1 &&
              fake.written_cookies[0].partition_site == "https://netflix.com",
          "11a CHIPS written");
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "keep", "v2",
          ".netflix.com", "/", "https://www.netflix.com", 0}});
    Check(fake.views.size() == 1 && del.failed.empty(),
          "11a CHIPS PSL read-back matches");
  }

  // 11b. Empty partition_site with partition_cross_site_ancestor != 0 rejected on read.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11b Attach");
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "bad", "1",
          ".netflix.com", "/", "", 1}});
    Check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "11b empty partition_site + csa!=0 rejected as unread");
  }

  // 11c. WebView2 passes partition_cross_site_ancestor=1 to cookies_set (not blocked like WebKit).
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebView2);
    auto p = MakeParams(DrmContainerBackend::kWebView2, true, true);
    auto csa = MakeCookie("csa", "1", "netflix.com", false);
    csa.partition_site = "netflix.com";
    csa.partition_cross_site_ancestor = true;
    p.initial_cookies = {csa};
    Check(host.Attach(&dummy_parent, p, &del), "11c Attach WebView2");
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.written_cookies.size() == 1 &&
              fake.written_cookies[0].partition_site == "https://netflix.com" &&
              fake.written_cookies[0].partition_cross_site_ancestor == 1,
          "11c WebView2 forwards partition_cross_site_ancestor=1");
  }

  // 11d. P2-1 + P2-2 real DrmTabController integration:
  //   - In-flight /browse read completing after navigating to /watch/1 does NOT
  //     eat the 10s throttle window and immediately reads /watch/1.
  //   - PollPeriodicCookieWriteback triggers after 10s even with no pending flag.
  {
    struct MiniClient final : public DrmTabControllerClient {
      FakeWebViewApi* fake = nullptr;
      int64_t* now_sec = nullptr;
      int dummy = 42;
      std::vector<std::pair<std::string, DrmCookieList>> writes;

      std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
          DrmContainerBackend backend) override {
        return std::make_unique<DrmWebViewContainerHost>(
            &fake->api, backend, [this]() { return *now_sec; });
      }
      void* GetDrmNativeParentView() override { return &dummy; }
      DrmContainerBounds GetDrmContainerBounds() override {
        return {0, 0, 800, 600, 2.0f, 0};
      }
      std::string GetDrmUserAgent(DrmContainerBackend) override { return {}; }
      void DeleteDrmContainerHostSoon(std::unique_ptr<DrmContainerHost> h) override {
        h.reset();
      }
      void ScheduleDrmActivationTimeout(uint64_t) override {}
      DrmUrl CanonicalizeDrmUrl(std::string_view url) override {
        DrmUrl out;
        out.spec = std::string(url);
        const size_t sep = url.find("://");
        if (sep == std::string_view::npos) return out;
        out.scheme = std::string(url.substr(0, sep));
        const size_t hstart = sep + 3;
        const size_t pend = url.find('/', hstart);
        out.host = std::string(pend == std::string_view::npos
                                   ? url.substr(hstart)
                                   : url.substr(hstart, pend - hstart));
        out.path = pend == std::string_view::npos ? "/" : std::string(url.substr(pend));
        return out;
      }
      void SetChromiumPageParked(bool) override {}
      bool IsChromiumPageNavigating() override { return false; }
      void LoadUrlInChromium(const DrmUrl&) override {}
      bool DrmPageAreaHasKeyboard() override { return true; }
      void OnDrmContainerFocusChanged(bool) override {}
      void RunDrmHostShortcut(DrmHostShortcut) override {}
      void ReadProfileCookies(const DrmUrl&,
                              std::function<void(DrmCookieList)> cb) override {
        cb({MakeCookie("sid", "v1", "netflix.com", false)});
      }
      void WriteProfileCookies(const DrmUrl& url,
                               const DrmCookieList& set,
                               const DrmCookieList&) override {
        writes.push_back({url.spec, set});
      }
      int64_t NowUnixSec() override { return 1700000000; }
      void PersistDrmAutoSwitchOnEme() override {}
      void PersistDrmDenylistDomain(std::string_view) override {}
      void ShowDrmPrompt(const DrmPromptRequest&) override {}
      void HideDrmPrompt() override {}
      void OnDrmDisplayStateChanged() override {}
    };

    FakeWebViewApi fake;
    int64_t now = 100;
    MiniClient client;
    client.fake = &fake;
    client.now_sec = &now;
    DrmRoutingConfig cfg;
    cfg.auto_switch_dedicated_domains = true;
    DrmTabController ctrl(&client, DrmPlatform::kMacOS, true, false,
                          "profile-1", cfg, true);
    ctrl.OnChromiumNavigationCommitted(
        client.CanonicalizeDrmUrl("https://www.netflix.com/browse"),
        DrmNavigationSource::kBrowser);
    // Complete initial 4-step cookie reconcile.
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastWrite(IV_WEB_OK);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v1",
          ".netflix.com", "/", "", 0}});
    Check(fake.views.size() == 1, "11d view created");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);

    // Page finishes loading /browse -> starts writeback read #1.
    iv_web_state st1{};
    st1.struct_size = sizeof(st1);
    st1.url = MakeTextLit("https://www.netflix.com/browse");
    st1.loading = 0;
    fake.EmitState(0, st1);
    Check(fake.pending_reads.size() == 1 &&
              fake.pending_reads.back().url == "https://www.netflix.com/browse",
          "11d /browse writeback read in flight");

    // Before /browse read completes, page navigates to /watch/1.
    now = 101;
    iv_web_state st2{};
    st2.struct_size = sizeof(st2);
    st2.url = MakeTextLit("https://www.netflix.com/watch/1");
    st2.loading = 0;
    fake.EmitState(0, st2);
    Check(fake.pending_reads.size() == 1, "11d /watch/1 coalesced behind in-flight /browse");

    // Now /browse read finishes at t=102: must NOT eat 10s throttle, must immediately read /watch/1!
    now = 102;
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v1",
          ".netflix.com", "/", "", 0}});
    Check(fake.pending_reads.size() == 1 &&
              fake.pending_reads.back().url == "https://www.netflix.com/watch/1",
          "11d P2-1 stale /browse read immediately triggers /watch/1 read without 10s wait");

    // /watch/1 read completes with updated sid=v2 -> reaches WriteProfileCookies.
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v2",
          ".netflix.com", "/", "", 0}});
    Check(client.writes.size() == 1 &&
              client.writes[0].first == "https://www.netflix.com/watch/1" &&
              client.writes[0].second.size() == 1 &&
              client.writes[0].second[0].value == "v2",
          "11d P2-1 /watch/1 cookie update written to profile");

    // P2-2: PollPeriodicCookieWriteback before 10s -> no read.
    now = 102 + kDrmCookieReportMinIntervalSec - 1;
    ctrl.PollPeriodicCookieWriteback();
    Check(fake.pending_reads.empty(), "11d P2-2 periodic poll respects 10s window");

    // P2-2: PollPeriodicCookieWriteback at +10s with NO pending flag -> triggers read!
    now = 102 + kDrmCookieReportMinIntervalSec;
    ctrl.PollPeriodicCookieWriteback();
    Check(fake.pending_reads.size() == 1 &&
              fake.pending_reads.back().url == "https://www.netflix.com/watch/1",
          "11d P2-2 periodic poll triggers read after 10s without pending flag");
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v3",
          ".netflix.com", "/", "", 0}});
    Check(client.writes.size() == 2 && client.writes[1].second[0].value == "v3",
          "11d P2-2 periodic writeback delivers sid=v3");
  }

  // 11e. Fable R2 9 mutant killers:
  // (1) Visible but not yet active, and hidden while active, gate focus=true.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams();
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "11e-1 Attach");
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_FOCUS;
    st.focused = 1;
    fake.EmitState(0, st);
    Check(del.focus_events.empty(), "11e-1 visible but activating does not emit focus yet");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.focus_events.size() == 1 && del.focus_events[0],
          "11e-1 pending focus flushes once activated while visible");
    host.SetVisible(false);
    fake.EmitState(0, st);
    Check(del.focus_events.size() == 1, "11e-1 hidden while active suppresses focus=true");
  }

  // (2) Navigate after crash is a no-op.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    Check(host.Attach(&dummy_parent, MakeParams(), &del), "11e-2 Attach");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state crash{};
    crash.struct_size = sizeof(crash);
    crash.error = IV_WEB_ERROR_RENDERER_GONE;
    fake.EmitState(0, crash);
    Check(del.crashed.size() == 1 && !host.IsAlive(), "11e-2 crashed");
    host.Navigate("https://www.netflix.com/watch/99");
    Check(fake.loaded_urls.empty(), "11e-2 Navigate after crash does not call load");
  }

  // (3) SetVisible(true) during cookie reconcile creates view with visible=1.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initially_visible = false;
    Check(host.Attach(&dummy_parent, p, &del), "11e-3 Attach");
    host.SetVisible(true);
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.views.size() == 1 && fake.views[0].visible == 1,
          "11e-3 SetVisible(true) during reconcile creates visible view");
  }

  // (4) Reparent before view creation updates parent used by create().
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11e-4 Attach");
    int parent2 = 99;
    DrmContainerBounds b2{1, 2, 640, 480, 1.0f, 4};
    Check(host.Reparent(&parent2, b2), "11e-4 Reparent before view exists");
    Check(fake.reparent_calls.empty(), "11e-4 set_parent not called before view exists");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    Check(fake.views.size() == 1 && fake.views[0].parent == &parent2 &&
              fake.views[0].place.width == 640.0,
          "11e-4 view created under reparented parent & bounds");
  }

  // (5) SetVisible(false) clears pending_focus_ accumulated during activation.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams();
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "11e-5 Attach");
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.changed = IV_WEB_CHANGED_FOCUS;
    st.focused = 1;
    fake.EmitState(0, st);
    host.SetVisible(false);
    host.SetVisible(true);
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.focus_events.empty(), "11e-5 SetVisible(false) cleared pending_focus_");
  }

  // (6) Forced writeback on hide cancels in-flight same-host read and starts fresh read.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    int64_t now = 200;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay,
                                 [&]() { return now; });
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    p.initially_visible = true;
    Check(host.Attach(&dummy_parent, p, &del), "11e-6 Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    Check(fake.pending_reads.size() == 1, "11e-6 initial writeback in flight");
    const iv_web_request first_req = fake.pending_reads.back().req;
    host.SetVisible(false);
    Check(fake.cancelled_reqs.size() == 1 && fake.cancelled_reqs[0] == first_req,
          "11e-6 hide force-read cancels in-flight same-host read");
    Check(fake.pending_reads.size() == 2 && fake.pending_reads.back().req != first_req,
          "11e-6 hide force-read starts replacement read");
  }

  // (7) Failed writeback read auto-flushes coalesced pending writeback.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    int64_t now = 300;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay,
                                 [&]() { return now; });
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11e-7 Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    // Queue a pending writeback while first is in flight.
    st.loading = 1;
    fake.EmitState(0, st);
    st.loading = 0;
    fake.EmitState(0, st);
    Check(fake.pending_reads.size() == 1, "11e-7 second read coalesced");
    fake.ResolveLastRead(IV_WEB_FAILED, {});
    Check(fake.pending_reads.size() == 1,
          "11e-7 failed read immediately retries pending writeback");
  }

  // (8) Throttle key normalizes uppercase host to lowercase.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    int64_t now = 400;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay,
                                 [&]() { return now; });
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11e-8 Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("HTTPS://WWW.NETFLIX.COM/browse");
    st.loading = 0;
    fake.EmitState(0, st);
    fake.ResolveLastRead(IV_WEB_OK, {});
    // Same host in lowercase 1s later must hit the 10s throttle (no new read).
    now = 401;
    st.url = MakeTextLit("https://www.netflix.com/watch/1");
    fake.EmitState(0, st);
    Check(fake.pending_reads.empty(),
          "11e-8 mixed-case and lowercase host share throttle key");
  }

  // (9) file:/// URL with empty host never calls cookies_for_url.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11e-9 Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    const int calls_before = fake.cookies_for_url_calls;
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("file:///tmp/index.html");
    st.loading = 0;
    fake.EmitState(0, st);
    Check(fake.cookies_for_url_calls == calls_before,
          "11e-9 file:/// URL with empty host does not query cookie store");
  }

  // (10) NeedsPeriodicCookieWriteback: non-OTR is true, OTR is false.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost non_otr_host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(non_otr_host.Attach(&dummy_parent, p, &del), "11e-10 non-OTR Attach");
    Check(non_otr_host.NeedsPeriodicCookieWriteback(),
          "11e-10 non-OTR host needs periodic cookie writeback");

    DrmWebViewContainerHost otr_host(&fake.api);
    auto p_otr = MakeParams(DrmContainerBackend::kWebKitFairPlay, false, false);
    Check(otr_host.Attach(&dummy_parent, p_otr, &del), "11e-10 OTR Attach");
    Check(!otr_host.NeedsPeriodicCookieWriteback(),
          "11e-10 OTR host does not need periodic cookie writeback");
  }

  // (11) NormalizePartitionSite accepts uppercase HTTPS:// scheme.
  {
    FakeWebViewApi fake;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api);
    auto p = MakeParams(DrmContainerBackend::kWebKitFairPlay, true, true);
    Check(host.Attach(&dummy_parent, p, &del), "11e-11 Attach");
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.ResolveLastRead(IV_WEB_OK, {});
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state st{};
    st.struct_size = sizeof(st);
    st.url = MakeTextLit("https://www.netflix.com/watch/1");
    st.loading = 0;
    fake.EmitState(0, st);
    fake.ResolveLastRead(
        IV_WEB_OK,
        {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "chips_hi", "v1",
          ".netflix.com", "/", "HTTPS://NETFLIX.COM", 0}});
    Check(del.cookies.size() == 1 &&
              del.cookies[0].second.size() == 1 &&
              del.cookies[0].second[0].partition_site == "netflix.com",
          "11e-11 HTTPS://NETFLIX.COM normalizes to netflix.com");
  }

  // (12) DrmTabController::NeedsPeriodicCookieWriteback & PollPeriodicCookieWriteback
  // boundary matrix (kills all 4 mutants: normal active, OTR, crashed/inactive,
  // and host returning NeedsPeriodicCookieWriteback() == false).
  {
    struct NoPeriodicHost final : public DrmContainerHost {
      DrmWebViewContainerHost inner;
      NoPeriodicHost(const ZanWebViewApi* api, DrmContainerBackend b,
                     std::function<int64_t()> clock_fn)
          : inner(api, b, std::move(clock_fn)) {}
      DrmContainerBackend backend() const override { return inner.backend(); }
      bool ReportsCookies() const override { return inner.ReportsCookies(); }
      bool NeedsPeriodicCookieWriteback() const override { return false; }
      void PollPeriodicCookieWriteback() override {
        inner.PollPeriodicCookieWriteback();
      }
      bool Attach(void* p, const DrmContainerCreateParams& params,
                  DrmContainerHostDelegate* d) override {
        return inner.Attach(p, params, d);
      }
      void DetachAndDestroy() override { inner.DetachAndDestroy(); }
      void SetBounds(const DrmContainerBounds& b) override { inner.SetBounds(b); }
      void SetVisible(bool v) override { inner.SetVisible(v); }
      void SetMuted(bool m) override { inner.SetMuted(m); }
      void Focus() override { inner.Focus(); }
      void Navigate(std::string_view u) override { inner.Navigate(u); }
      void GoBack() override { inner.GoBack(); }
      void GoForward() override { inner.GoForward(); }
      void Reload(bool b) override { inner.Reload(b); }
      void Stop() override { inner.Stop(); }
      void SetZoomFactor(double z) override { inner.SetZoomFactor(z); }
      bool IsAlive() const override { return inner.IsAlive(); }
    };

    struct BoundaryClient final : public DrmTabControllerClient {
      FakeWebViewApi* fake = nullptr;
      int64_t* now_sec = nullptr;
      bool disable_periodic = false;
      int dummy = 42;

      std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
          DrmContainerBackend b) override {
        if (disable_periodic) {
          return std::make_unique<NoPeriodicHost>(
              &fake->api, b, [this]() { return *now_sec; });
        }
        return std::make_unique<DrmWebViewContainerHost>(
            &fake->api, b, [this]() { return *now_sec; });
      }
      void* GetDrmNativeParentView() override { return &dummy; }
      DrmContainerBounds GetDrmContainerBounds() override {
        return {0, 0, 800, 600, 2.0f, 0};
      }
      std::string GetDrmUserAgent(DrmContainerBackend) override { return {}; }
      void DeleteDrmContainerHostSoon(
          std::unique_ptr<DrmContainerHost> h) override {
        h.reset();
      }
      void ScheduleDrmActivationTimeout(uint64_t) override {}
      DrmUrl CanonicalizeDrmUrl(std::string_view url) override {
        DrmUrl out;
        out.spec = std::string(url);
        const size_t sep = url.find("://");
        if (sep == std::string_view::npos) return out;
        out.scheme = std::string(url.substr(0, sep));
        const size_t hstart = sep + 3;
        const size_t pend = url.find('/', hstart);
        out.host = std::string(pend == std::string_view::npos
                                   ? url.substr(hstart)
                                   : url.substr(hstart, pend - hstart));
        out.path = pend == std::string_view::npos
                       ? "/"
                       : std::string(url.substr(pend));
        return out;
      }
      void SetChromiumPageParked(bool) override {}
      bool IsChromiumPageNavigating() override { return false; }
      void LoadUrlInChromium(const DrmUrl&) override {}
      bool DrmPageAreaHasKeyboard() override { return true; }
      void OnDrmContainerFocusChanged(bool) override {}
      void RunDrmHostShortcut(DrmHostShortcut) override {}
      void ReadProfileCookies(
          const DrmUrl&,
          std::function<void(DrmCookieList)> cb) override {
        cb({MakeCookie("sid", "v1", "netflix.com", false)});
      }
      void WriteProfileCookies(const DrmUrl&,
                               const DrmCookieList&,
                               const DrmCookieList&) override {}
      int64_t NowUnixSec() override { return 1700000000; }
      void PersistDrmAutoSwitchOnEme() override {}
      void PersistDrmDenylistDomain(std::string_view) override {}
      void ShowDrmPrompt(const DrmPromptRequest&) override {}
      void HideDrmPrompt() override {}
      void OnDrmDisplayStateChanged() override {}
    };

    auto open_netflix = [](FakeWebViewApi& fake, DrmTabController& ctrl,
                           BoundaryClient& client, bool is_otr) {
      ctrl.OnChromiumNavigationCommitted(
          client.CanonicalizeDrmUrl("https://www.netflix.com/watch/1"),
          DrmNavigationSource::kBrowser);
      if (!is_otr) {
        fake.ResolveLastRead(IV_WEB_OK, {});
        fake.ResolveLastWrite(IV_WEB_OK);
        fake.ResolveLastRead(
            IV_WEB_OK,
            {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v1",
              ".netflix.com", "/", "", 0}});
      }
      fake.EmitOpened(0, IV_WEB_ERROR_NONE);
      iv_web_state st{};
      st.struct_size = sizeof(st);
      st.url = MakeTextLit("https://www.netflix.com/watch/1");
      st.loading = 0;
      fake.EmitState(0, st);
      if (!is_otr && !fake.pending_reads.empty()) {
        fake.ResolveLastRead(IV_WEB_OK, {});
      }
    };

    DrmRoutingConfig cfg;
    cfg.auto_switch_dedicated_domains = true;

    // 12a. Normal profile + active page + periodic-capable host -> true.
    {
      FakeWebViewApi fake;
      int64_t now = 500;
      BoundaryClient client;
      client.fake = &fake;
      client.now_sec = &now;
      DrmTabController ctrl(&client, DrmPlatform::kMacOS, true, false,
                            "profile-1", cfg, true);
      Check(!ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12a inactive tab does not need periodic writeback");
      // Activating window (host created, before OnDrmContainerActivated):
      // ContainerHasPage() is still false -> NeedsPeriodicCookieWriteback() must be false.
      ctrl.OnChromiumNavigationCommitted(
          client.CanonicalizeDrmUrl("https://www.netflix.com/watch/1"),
          DrmNavigationSource::kBrowser);
      fake.ResolveLastRead(IV_WEB_OK, {});
      fake.ResolveLastWrite(IV_WEB_OK);
      fake.ResolveLastRead(
          IV_WEB_OK,
          {{0, 1, 1, IV_WEB_SAME_SITE_LAX, 1800000000.0, "sid", "v1",
            ".netflix.com", "/", "", 0}});
      Check(ctrl.has_host() && ctrl.state() == DrmTabState::kActivating &&
                !ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12a activating container before OnDrmContainerActivated does not need periodic writeback");
      fake.EmitOpened(0, IV_WEB_ERROR_NONE);
      iv_web_state st_act{};
      st_act.struct_size = sizeof(st_act);
      st_act.url = MakeTextLit("https://www.netflix.com/watch/1");
      st_act.loading = 0;
      fake.EmitState(0, st_act);
      if (!fake.pending_reads.empty()) {
        fake.ResolveLastRead(IV_WEB_OK, {});
      }
      Check(ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12a normal active container needs periodic writeback");

      // 12c. After crash (ContainerHasPage() == false) -> false & poll is no-op.
      iv_web_state crash{};
      crash.struct_size = sizeof(crash);
      crash.error = IV_WEB_ERROR_RENDERER_GONE;
      fake.EmitState(0, crash);
      Check(!ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12c crashed container does not need periodic writeback");
      const int calls_before = fake.cookies_for_url_calls;
      now += kDrmCookieReportMinIntervalSec + 5;
      ctrl.PollPeriodicCookieWriteback();
      Check(fake.cookies_for_url_calls == calls_before &&
                fake.pending_reads.empty(),
            "11e-12c crashed container PollPeriodicCookieWriteback is a no-op");
    }

    // 12b. OTR profile + active page -> false.
    {
      FakeWebViewApi fake;
      int64_t now = 500;
      BoundaryClient client;
      client.fake = &fake;
      client.now_sec = &now;
      DrmTabController ctrl(&client, DrmPlatform::kMacOS, true, true,
                            "profile-otr", cfg, true);
      open_netflix(fake, ctrl, client, true);
      Check(!ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12b OTR active container does not need periodic writeback");
      const int calls_before = fake.cookies_for_url_calls;
      now += kDrmCookieReportMinIntervalSec + 5;
      ctrl.PollPeriodicCookieWriteback();
      Check(fake.cookies_for_url_calls == calls_before,
            "11e-12b OTR PollPeriodicCookieWriteback does not read cookies");
    }

    // 12d. Host with NeedsPeriodicCookieWriteback() == false -> controller returns false.
    {
      FakeWebViewApi fake;
      int64_t now = 500;
      BoundaryClient client;
      client.fake = &fake;
      client.now_sec = &now;
      client.disable_periodic = true;
      DrmTabController ctrl(&client, DrmPlatform::kMacOS, true, false,
                            "profile-1", cfg, true);
      open_netflix(fake, ctrl, client, false);
      Check(!ctrl.NeedsPeriodicCookieWriteback(),
            "11e-12d host without periodic writeback makes controller return false");
    }
  }
}

void TestWindowsRemoteWebView2Parity() {
  // 1. Platform-neutral IsDrmWebViewRuntimeReady gates Windows WebView2 caps.
  {
    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE |
                IV_WEB_CAN_HEAR | IV_WEB_CAN_ROUND | IV_WEB_CAN_ROUND_SOFT |
                IV_WEB_CAN_FULLSCREEN | IV_WEB_KEYS_BEFORE_PAGE;
    Check(IsDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: full caps ready");
    Check(IsMacDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: IsMacDrmWebViewRuntimeReady alias agrees");
    Check(!IsDrmWebViewRuntimeReady(nullptr),
          "win-wv2: nullptr not ready");
    fake.caps = 0;  // Simulates missing WebView2 Runtime (`runtime_present() == false`).
    Check(!IsDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: zero caps (missing WebView2 Runtime) fails open");
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_MUTE | IV_WEB_KEYS_BEFORE_PAGE;
    Check(!IsDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: missing IV_WEB_CAN_KEEP blocks readiness");
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_KEYS_BEFORE_PAGE;
    Check(!IsDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: missing IV_WEB_CAN_MUTE blocks readiness");
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE;
    Check(!IsDrmWebViewRuntimeReady(&fake.api),
          "win-wv2: missing IV_WEB_KEYS_BEFORE_PAGE blocks readiness");
  }

  // 2. Per-corner radii[4], non-finite clamping, and soft_corners on WebView2.
  {
    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE |
                IV_WEB_CAN_HEAR | IV_WEB_CAN_ROUND | IV_WEB_CAN_ROUND_SOFT |
                IV_WEB_CAN_FULLSCREEN | IV_WEB_KEYS_BEFORE_PAGE;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebView2);
    int parent_token = 1;
    DrmContainerCreateParams p = MakeParams(DrmContainerBackend::kWebView2, false);
    p.bounds.x = 12;
    p.bounds.y = 24;
    p.bounds.width = 800;
    p.bounds.height = 600;
    p.bounds.device_scale_factor = 1.5f;
    p.bounds.corner_radii_dip = {0.0f, 0.0f, 6.0f, 6.0f};  // Split View bottom corners.
    p.bounds.corner_radius_dip = 0;
    Check(host.Attach(&parent_token, p, &del), "win-wv2: attach with split radii");
    Check(fake.views.size() == 1, "win-wv2: view created");
    Check(fake.views[0].soft_corners == 1,
          "win-wv2: soft_corners enabled when IV_WEB_CAN_ROUND_SOFT present");
    Check(fake.views[0].place.radii[0] == 0.0 &&
              fake.views[0].place.radii[1] == 0.0 &&
              fake.views[0].place.radii[2] == 6.0 &&
              fake.views[0].place.radii[3] == 6.0,
          "win-wv2: split per-corner radii forwarded to iv_web_place");

    // Non-finite / negative corner radii clamp safely to 0.0.
    DrmContainerBounds bad_radii = p.bounds;
    bad_radii.corner_radii_dip = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(), -3.0f, 10.0f};
    host.SetBounds(bad_radii);
    Check(!fake.place_calls.empty(), "win-wv2: set_place called");
    const iv_web_place& last_p = fake.place_calls.back();
    Check(last_p.radii[0] == 0.0 && last_p.radii[1] == 0.0 &&
              last_p.radii[2] == 0.0 && last_p.radii[3] == 10.0,
          "win-wv2: non-finite/negative radii clamped to 0");

    // Legacy uniform corner_radius_dip fallback when corner_radii_dip is empty.
    DrmContainerBounds legacy = p.bounds;
    legacy.corner_radii_dip = {};
    legacy.corner_radius_dip = 10;
    host.SetBounds(legacy);
    const iv_web_place& leg_p = fake.place_calls.back();
    Check(leg_p.radii[0] == 10.0 && leg_p.radii[1] == 10.0 &&
              leg_p.radii[2] == 10.0 && leg_p.radii[3] == 10.0,
          "win-wv2: legacy uniform corner_radius_dip still supported");

    // 3. HTML5 fullscreen enter/exit forwarding on WebView2.
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    Check(del.activated.size() == 1, "win-wv2: activated");

    iv_web_state fs_on{};
    fs_on.struct_size = sizeof(fs_on);
    fs_on.changed = IV_WEB_CHANGED_FULLSCREEN;
    fs_on.fullscreen = 1;
    fake.EmitState(0, fs_on);
    Check(del.fullscreen_events.size() == 1 && del.fullscreen_events[0],
          "win-wv2: fullscreen enter forwarded to delegate");

    // Duplicate fullscreen=1 is ignored.
    fake.EmitState(0, fs_on);
    Check(del.fullscreen_events.size() == 1,
          "win-wv2: duplicate fullscreen=1 suppressed");

    iv_web_state fs_off{};
    fs_off.struct_size = sizeof(fs_off);
    fs_off.changed = IV_WEB_CHANGED_FULLSCREEN;
    fs_off.fullscreen = 0;
    fake.EmitState(0, fs_off);
    Check(del.fullscreen_events.size() == 2 && !del.fullscreen_events[1],
          "win-wv2: fullscreen exit forwarded to delegate");
    host.DetachAndDestroy();
  }

  // 4. soft_corners stays 0 and fullscreen is NOT forwarded on macOS WKWebView.
  {
    FakeWebViewApi fake;
    fake.caps = kFullMacCaps | IV_WEB_CAN_ROUND_SOFT | IV_WEB_CAN_FULLSCREEN;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebKitFairPlay);
    int parent_token = 1;
    Check(host.Attach(&parent_token,
                      MakeParams(DrmContainerBackend::kWebKitFairPlay, false),
                      &del),
          "mac-wk: attach");
    Check(fake.views[0].soft_corners == 0,
          "mac-wk: soft_corners stays 0 on macOS");
    fake.EmitOpened(0, IV_WEB_ERROR_NONE);
    iv_web_state fs_on{};
    fs_on.struct_size = sizeof(fs_on);
    fs_on.changed = IV_WEB_CHANGED_FULLSCREEN;
    fs_on.fullscreen = 1;
    fake.EmitState(0, fs_on);
    Check(del.fullscreen_events.empty(),
          "mac-wk: WKWebView fullscreen stays native, not forwarded");
    host.DetachAndDestroy();
  }

  // 5. ZanRemoteWinApi struct_size mixed-version gating for webview_api.
  {
    static FakeWebViewApi* s_fake = nullptr;
    FakeWebViewApi fake;
    s_fake = &fake;
    auto getter = []() -> const ZanWebViewApi* { return &s_fake->api; };

    ZanRemoteWinApi old_dll{};
    old_dll.struct_size = offsetof(ZanRemoteWinApi, webview_api);
    old_dll.webview_api = getter;
    const bool old_has_slot =
        old_dll.struct_size >=
            offsetof(ZanRemoteWinApi, webview_api) + sizeof(old_dll.webview_api) &&
        old_dll.webview_api != nullptr;
    Check(!old_has_slot,
          "win-remote-abi: old DLL without webview_api slot fails closed");

    ZanRemoteWinApi new_dll{};
    new_dll.struct_size = sizeof(ZanRemoteWinApi);
    new_dll.webview_api = getter;
    const bool new_has_slot =
        new_dll.struct_size >=
            offsetof(ZanRemoteWinApi, webview_api) + sizeof(new_dll.webview_api) &&
        new_dll.webview_api != nullptr;
    Check(new_has_slot && new_dll.webview_api() == &fake.api,
          "win-remote-abi: new DLL with webview_api slot exposes ZanWebViewApi");
    s_fake = nullptr;
  }

  // 6. #1465 fractional-DPI bottom-edge parity with win_webview.cpp:1197-1200.
  {
    auto win_webview_bottom_px = [](const iv_web_place& pl) -> int {
      const double s = pl.scale_known ? pl.scale : 1.0;
      const int vy = static_cast<int>(std::llround(pl.y * s));
      const int vh = static_cast<int>(std::llround(pl.height * s));
      return vy + vh;
    };
    auto win_webview_right_px = [](const iv_web_place& pl) -> int {
      const double s = pl.scale_known ? pl.scale : 1.0;
      const int vx = static_cast<int>(std::llround(pl.x * s));
      const int vw = static_cast<int>(std::llround(pl.width * s));
      return vx + vw;
    };

    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE |
                IV_WEB_CAN_HEAR | IV_WEB_CAN_ROUND | IV_WEB_CAN_ROUND_SOFT |
                IV_WEB_CAN_FULLSCREEN | IV_WEB_KEYS_BEFORE_PAGE;
    RecordingDelegate del;
    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebView2);
    int parent_token = 1;

    // 150% DPI: y=8, height=918, root=934 (8 DIP bottom gutter = 12 px).
    // client_height_px 1400 -> 1401 -> 1400 MUST yield bottom 1388 -> 1389 -> 1388.
    DrmContainerCreateParams p = MakeParams(DrmContainerBackend::kWebView2, false);
    p.bounds.x = 240;
    p.bounds.y = 8;
    p.bounds.width = 960;
    p.bounds.height = 918;
    p.bounds.device_scale_factor = 1.5f;
    p.bounds.root_width_dip = 1208;
    p.bounds.root_height_dip = 934;
    p.bounds.client_width_px = 1812;
    p.bounds.client_height_px = 1400;
    Check(host.Attach(&parent_token, p, &del), "win-dpi-150: attach");
    Check(win_webview_bottom_px(fake.views[0].place) == 1388,
          "win-dpi-150: initial create bottom == 1388 at client_h=1400");

    DrmContainerBounds b1401 = p.bounds;
    b1401.client_height_px = 1401;
    host.SetBounds(b1401);
    Check(!fake.place_calls.empty() &&
              win_webview_bottom_px(fake.place_calls.back()) == 1389,
          "win-dpi-150: SetBounds bottom == 1389 at client_h=1401");

    host.SetBounds(p.bounds);
    Check(win_webview_bottom_px(fake.place_calls.back()) == 1388,
          "win-dpi-150: SetBounds bottom == 1388 after 1401->1400");

    // 125% DPI: root_w=1000, root_h=800, 8 DIP trailing/bottom inset = 10 px,
    // client_px = (1249, 999) -> right=1239, bottom=989 without overshoot.
    DrmContainerBounds b125{};
    b125.x = 200;
    b125.y = 8;
    b125.width = 792;
    b125.height = 784;
    b125.device_scale_factor = 1.25f;
    b125.root_width_dip = 1000;
    b125.root_height_dip = 800;
    b125.client_width_px = 1249;
    b125.client_height_px = 999;
    host.SetBounds(b125);
    Check(win_webview_right_px(fake.place_calls.back()) == 1239 &&
              win_webview_bottom_px(fake.place_calls.back()) == 989,
          "win-dpi-125: SetBounds snaps trailing/bottom edges to 1239x989");

    // 175% DPI: root_w=1000, root_h=800, 8 DIP trailing/bottom inset = 14 px,
    // client_px = (1748, 1398) (2px smaller than round(1000*1.75)=1750) -> 1734x1384.
    DrmContainerBounds b175{};
    b175.x = 200;
    b175.y = 8;
    b175.width = 792;
    b175.height = 784;
    b175.device_scale_factor = 1.75f;
    b175.root_width_dip = 1000;
    b175.root_height_dip = 800;
    b175.client_width_px = 1748;
    b175.client_height_px = 1398;
    host.SetBounds(b175);
    Check(win_webview_right_px(fake.place_calls.back()) == 1734 &&
              win_webview_bottom_px(fake.place_calls.back()) == 1384,
          "win-dpi-175: SetBounds snaps trailing/bottom edges to 1734x1384");

    // Reparent also uses the same exact physical-pixel placement.
    int parent_token2 = 2;
    Check(host.Reparent(&parent_token2, b175), "win-dpi-175: reparent");
    Check(!fake.reparent_calls.empty() &&
              win_webview_right_px(fake.reparent_calls.back().second) == 1734 &&
              win_webview_bottom_px(fake.reparent_calls.back().second) == 1384,
          "win-dpi-175: Reparent preserves 1734x1384 edge snap");
    host.DetachAndDestroy();
  }

  // 7. Windows flyout sidebar Z-order protection (`iv_web_set_order`).
  {
    FakeWebViewApi fake;
    fake.caps = IV_WEB_CAN_SHOW | IV_WEB_CAN_KEEP | IV_WEB_CAN_MUTE |
                IV_WEB_CAN_HEAR | IV_WEB_CAN_ROUND | IV_WEB_CAN_ROUND_SOFT |
                IV_WEB_CAN_FULLSCREEN | IV_WEB_KEYS_BEFORE_PAGE;
    RecordingDelegate del;
    int parent1 = 10, parent2 = 20;
    int flyout1 = 101, flyout2 = 202;
    bool flyout1_visible = true;
    bool flyout2_visible = true;

    DrmWebViewContainerHost::OrderResolver resolver =
        [&](void* parent, void* self_view,
            bool visible) -> DrmWebViewOrderTarget {
      void* flyout = (parent == &parent1) ? &flyout1
                     : (parent == &parent2) ? &flyout2
                                            : nullptr;
      const bool flyout_vis =
          (parent == &parent1) ? flyout1_visible : flyout2_visible;
      const DrmWinPlaceDecision d = ComputeDrmWinPlaceDecision(
          visible, flyout != nullptr, flyout != self_view, flyout != nullptr,
          flyout != nullptr, flyout_vis);
      if (d.no_zorder) return {};
      return DrmWebViewOrderTarget{
          .apply = true,
          .sibling = d.insert_after_flyout ? flyout : nullptr,
          .above = d.insert_after_flyout ? -1 : 1,
      };
    };

    DrmWebViewContainerHost host(&fake.api, DrmContainerBackend::kWebView2, {},
                                 {}, resolver);

    // 7a. Created visible while flyout1 is open -> immediately ordered below flyout1.
    DrmContainerCreateParams p = MakeParams(DrmContainerBackend::kWebView2, false);
    p.initially_visible = true;
    Check(host.Attach(&parent1, p, &del), "win-zorder: attach visible");
    Check(fake.order_calls.size() == 1 &&
              fake.order_calls.back().sibling == &flyout1 &&
              fake.order_calls.back().above == -1,
          "win-zorder: CreateView places container below open flyout");

    // 7b. Hiding does NOT touch Z-order (`no_zorder == true`).
    host.SetVisible(false);
    Check(fake.order_calls.size() == 1,
          "win-zorder: SetVisible(false) skips set_order");

    // 7c. SetBounds while hidden does NOT touch Z-order.
    DrmContainerBounds resized = p.bounds;
    resized.width += 10;
    host.SetBounds(resized);
    Check(fake.order_calls.size() == 1,
          "win-zorder: SetBounds while hidden skips set_order");

    // 7d. Showing while flyout1 is hidden -> promoted to top (`above = +1`, null sibling).
    flyout1_visible = false;
    host.SetVisible(true);
    Check(fake.order_calls.size() == 2 &&
              fake.order_calls.back().sibling == nullptr &&
              fake.order_calls.back().above == 1,
          "win-zorder: SetVisible(true) without visible flyout promotes to top");

    // 7e. SetBounds while visible with flyout1 re-opened -> placed below flyout1.
    flyout1_visible = true;
    resized.width += 10;
    host.SetBounds(resized);
    Check(fake.order_calls.size() == 3 &&
              fake.order_calls.back().sibling == &flyout1 &&
              fake.order_calls.back().above == -1,
          "win-zorder: SetBounds while visible respects reopened flyout");

    // 7f. Reparent into parent2 with open flyout2 -> placed below flyout2.
    Check(host.Reparent(&parent2, resized), "win-zorder: reparent to parent2");
    Check(fake.order_calls.size() == 4 &&
              fake.order_calls.back().sibling == &flyout2 &&
              fake.order_calls.back().above == -1,
          "win-zorder: Reparent places container below new parent's flyout");
    host.DetachAndDestroy();
  }
}

}  // namespace

int main() {
  TestHiddenPreloadAndValidation();
  TestCookieReconciliation();
  TestCapabilitiesMask();
  TestShortcutClassification();
  TestFocusStateMachine();
  TestCrashAndErrors();
  TestCookieWriteback();
  TestReentrantDetachAllCallbacks();
  TestEndToEndWithRealController();
  TestEdgeCasesAndMutantKillers();
  TestM2ChipsP2AndMutantKillers();
  TestWindowsRemoteWebView2Parity();
  std::cout << "PASS: drm_webview_host_test (" << g_checks << " checks)\n";
  return 0;
}
