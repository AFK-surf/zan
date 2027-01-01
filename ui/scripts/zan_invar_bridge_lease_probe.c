// zan_invar_bridge.c compiled as it is, its Pion and Invar calls stubbed
// (Mock host), run by zan_invar_bridge_lease_test.py: what a Peek rail's
// attach hands Pion (its host's token as its lease: 1..INT32_MAX, never an
// address; refused without one or without invoke_json), what any other
// attach hands (nothing of its context), and what an id given out again keeps
// of its last host (nothing).
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "zan_invar_abi.h"

static int32_t g_pion_lease = -1;
static int g_pion_attaches = 0;
static int32_t g_next_attach_sid = 5;
static int32_t g_last_detached_sid = -1;
static int g_detach_saw_active = -1;
static void* g_invoked_ctx = 0;
static int g_invokes = 0;

int32_t zan_pion_attach(const char* k, int32_t c, int32_t lease) {
  (void)k;
  (void)c;
  ++g_pion_attaches;
  g_pion_lease = lease;
  return g_next_attach_sid;
}
typedef void (*probe_pion_panic_hook_fn)(const char* msg,
                                         const char* file,
                                         int32_t line);
static probe_pion_panic_hook_fn g_pion_panic_hook = 0;
static int g_pion_panic_hook_before_init = 0;
void pion_set_panic_hook(probe_pion_panic_hook_fn hook) {
  g_pion_panic_hook = hook;
}
int32_t zan_pion_init(void) {
  g_pion_panic_hook_before_init = (g_pion_panic_hook != 0);
  return 1;
}
int32_t zan_pion_attach_texture(const char* k, int32_t pw, int32_t ph, double s, int32_t c) {
  (void)k; (void)pw; (void)ph; (void)s; (void)c;
  return -1;
}
void* zan_pion_container(int32_t s) { (void)s; return 0; }
void zan_pion_push_snapshot(int32_t s, const char* j) { (void)s; (void)j; }
void zan_pion_invoke_reply(int32_t s, int64_t r, int32_t ok, const char* j) { (void)s; (void)r; (void)ok; (void)j; }
void zan_pion_set_insets(int32_t s, int32_t t, int32_t l) { (void)s; (void)t; (void)l; }
void zan_pion_set_sidebar_corners(int32_t s, int32_t t, int32_t b) { (void)s; (void)t; (void)b; }
void zan_pion_detach(int32_t s);
void zan_pion_tick(void) {}
void zan_pion_set_host_pump(int32_t a) { (void)a; }
static int g_put_site_icon_calls = 0;
static int32_t g_put_site_icon_last_len = -1;
void zan_pion_put_site_icon(const char* k, const char* h, const uint8_t* p, int32_t n) {
  (void)k; (void)h; (void)p;
  ++g_put_site_icon_calls;
  g_put_site_icon_last_len = n;
}
void* mb_embed_view(int32_t w) { (void)w; return 0; }
#if defined(__APPLE__) || defined(_WIN32)
typedef int32_t (*probe_unhandled_key_fn)(int32_t wid,
                                          int32_t keycode,
                                          int32_t mods,
                                          void* context);
static probe_unhandled_key_fn g_unhandled_key_fn = 0;
static void* g_unhandled_key_ctx = 0;
static void* g_unhandled_ctx = 0;
static uint32_t g_unhandled_code = 0;
static uint32_t g_unhandled_mods = 0;
static int g_unhandled_calls = 0;
static int32_t g_unhandled_ret = 0;
void mb_embed_set_unhandled_key_handler(probe_unhandled_key_fn fn,
                                        void* context) {
  g_unhandled_key_fn = fn;
  g_unhandled_key_ctx = context;
}
static int32_t ProbeUnhandledKey(void* ctx, uint32_t code, uint32_t mods) {
  g_unhandled_ctx = ctx;
  g_unhandled_code = code;
  g_unhandled_mods = mods;
  ++g_unhandled_calls;
  return g_unhandled_ret;
}
#endif
#if defined(_WIN32) || defined(__APPLE__)
// Invar's Order #1/#2 & receipt hooks (win.h / mac_embed.h), recorded.
static zan_invar_presented_fn g_presented_fn = 0;
static int32_t g_receipt_wid = 0;
static uint64_t g_receipt_cancelled = 0;
static int32_t g_present_now_wid = 0;
static int g_present_now_calls = 0;
static int32_t g_set_flags_wid = 0;
static int32_t g_set_flags_val = 0;
static int g_set_flags_calls = 0;
static int32_t g_clear_visual_wid = 0;
static int g_clear_visual_calls = 0;
static int32_t g_present_now_ex_wid = 0;
static uint32_t g_present_now_ex_flags = 0;
static int g_present_now_ex_calls = 0;
static int32_t g_cloak_wid = 0;
static int32_t g_cloak_on = 0;
static int g_cloak_calls = 0;
static int32_t g_set_bounds_wid = 0;
static int32_t g_set_bounds_x = 0;
static int32_t g_set_bounds_y = 0;
static int32_t g_set_bounds_w = 0;
static int32_t g_set_bounds_h = 0;
static int g_set_bounds_calls = 0;
void mb_embed_set_flags(int32_t wid, int32_t flags) {
  g_set_flags_wid = wid;
  g_set_flags_val = flags;
  ++g_set_flags_calls;
}
void mb_embed_set_presented_callback(zan_invar_presented_fn fn) { g_presented_fn = fn; }
uint64_t mb_embed_request_presented(int32_t wid) {
  g_receipt_wid = wid;
  return 77;
}
void mb_embed_cancel_presented(int32_t wid, uint64_t ticket) {
  g_receipt_wid = wid;
  g_receipt_cancelled = ticket;
}
int32_t mb_embed_present_now(int32_t wid) {
  g_present_now_wid = wid;
  ++g_present_now_calls;
  return 1;
}
int32_t mb_embed_clear_visual(int32_t wid) {
  g_clear_visual_wid = wid;
  ++g_clear_visual_calls;
  return 1;
}
int32_t mb_embed_present_now_ex(int32_t wid, uint32_t flags) {
  g_present_now_ex_wid = wid;
  g_present_now_ex_flags = flags;
  ++g_present_now_ex_calls;
  return 1;
}
int32_t mb_embed_set_root_cloaked(int32_t wid, int32_t cloaked) {
  g_cloak_wid = wid;
  g_cloak_on = cloaked;
  ++g_cloak_calls;
  return 1;
}
int32_t mb_embed_set_bounds(int32_t wid, int32_t x, int32_t y, int32_t w, int32_t h) {
  g_set_bounds_wid = wid;
  g_set_bounds_x = x;
  g_set_bounds_y = y;
  g_set_bounds_w = w;
  g_set_bounds_h = h;
  ++g_set_bounds_calls;
  return 1;
}
static void Presented(int32_t wid, uint64_t ticket) { (void)wid; (void)ticket; }
#endif
#if defined(_WIN32)
static int input_calls;
static int g_frame_demand;
int mb_embed_needs_frame(void) { return g_frame_demand; }
void* mb_render_device_acquire(uint64_t* gen_out) { (void)gen_out; return 0; }
int mb_render_is_software_fallback(void) { return 0; }
void mb_embed_resize_texture(int32_t wid, int32_t pw, int32_t ph, double scale) {
  (void)wid; (void)pw; (void)ph; (void)scale;
}
void mb_embed_set_texture_visible(int32_t wid, int32_t visible) { (void)wid; (void)visible; }
void mb_embed_set_texture_ready_callback(
    void (*fn)(int32_t, int32_t, void*, uint64_t, int32_t, int32_t, uint64_t)) {
  (void)fn;
}
int32_t mb_embed_release_texture_slot(int32_t wid, int32_t slot_idx, uint64_t gen,
                                      uint64_t frame_serial) {
  (void)wid; (void)slot_idx; (void)gen; (void)frame_serial;
  return 0;
}
void mb_embed_inject_key(int32_t sid,
                         int32_t code,
                         int32_t mods,
                         int32_t is_up) {
  (void)sid;
  (void)code;
  (void)mods;
  (void)is_up;
  ++input_calls;
}
int32_t mb_embed_inject_vk(int32_t wid,
                           uint32_t vk,
                           uint32_t lparam,
                           int32_t is_up) {
  (void)wid;
  (void)vk;
  (void)lparam;
  (void)is_up;
  ++input_calls;
  return 1;
}
void mb_embed_inject_text(int32_t sid,
                          int32_t kind,
                          const uint16_t* utf16,
                          int32_t len,
                          int32_t sel_start,
                          int32_t sel_len) {
  (void)sid;
  (void)kind;
  (void)utf16;
  (void)len;
  (void)sel_start;
  (void)sel_len;
  ++input_calls;
}
void mb_embed_inject_focus(int32_t sid, int32_t focused) {
  (void)sid;
  (void)focused;
  ++input_calls;
}
int32_t mb_embed_get_ime_state(int32_t sid,
                               int32_t* active,
                               double* x,
                               double* y,
                               double* w,
                               double* h) {
  (void)sid;
  (void)active;
  (void)x;
  (void)y;
  (void)w;
  (void)h;
  ++input_calls;
  return 1;
}
int32_t mb_embed_get_ime_action(int32_t wid) {
  (void)wid;
  ++input_calls;
  return 4;
}
void mb_embed_inject_pointer(int32_t wid, int32_t kind, double x, double y, int32_t button) {
  (void)wid; (void)kind; (void)x; (void)y; (void)button;
}
void mb_embed_inject_wheel(int32_t wid, double x, double y, double dx, double dy, int32_t mods) {
  (void)wid; (void)x; (void)y; (void)dx; (void)dy; (void)mods;
}
int32_t mb_embed_get_cursor(int32_t wid) { (void)wid; return 0; }
void mb_render_set_preferred_adapter_luid(uint32_t low_part, int32_t high_part) {
  (void)low_part; (void)high_part;
}
int mb_render_warm_embed_sync(void) { return 1; }
int mb_render_warm_embed_status(void) { return 0; }
int mb_render_warm_embed_wait(void) { return 1; }
void mb_render_warm_embed_discard(void) {}
static zan_invar_prepared_fn g_prepared_fn = 0;
static int32_t g_prepare_wid = 0;
static int g_prepare_calls = 0;
static int32_t g_cancel_prepare_wid = 0;
static uint64_t g_cancel_prepare_ticket = 0;
static int g_cancel_prepare_calls = 0;
void mb_embed_set_prepared_callback(zan_invar_prepared_fn fn) {
  g_prepared_fn = fn;
}
uint64_t mb_embed_prepare_show(int32_t wid) {
  g_prepare_wid = wid;
  ++g_prepare_calls;
  return 88;
}
void mb_embed_cancel_prepare(int32_t wid, uint64_t ticket) {
  g_cancel_prepare_wid = wid;
  g_cancel_prepare_ticket = ticket;
  ++g_cancel_prepare_calls;
}
static void Prepared(int32_t wid, uint64_t ticket, int32_t how) {
  (void)wid; (void)ticket; (void)how;
}
#endif

#include "../packages/zan_shell/src/zan_invar_bridge.c"

static int g_detach_calls = 0;
void zan_pion_detach(int32_t s) {
  ++g_detach_calls;
  g_last_detached_sid = s;
  if (s > 0 && s < ZAN_MAX_SURFACES) {
    g_detach_saw_active = g_hosts[s].active;
  }
}
static int g_detach_in_call_tells = 0;
static void DetachInCall(void* ctx, uint64_t req, const char* m, uint32_t ml, const char* p, uint32_t pl) {
  (void)ctx; (void)req; (void)m; (void)ml; (void)p; (void)pl;
  ++g_detach_in_call_tells;
  zan_invar_detach(5);
}
static const ZanInvarHostVtable detach_in_call_vt = {sizeof(ZanInvarHostVtable), 0, DetachInCall, 0, 0};

static void Invoke(void* ctx, uint64_t req, const char* m, uint32_t ml, const char* p, uint32_t pl) {
  (void)req; (void)m; (void)ml; (void)p; (void)pl;
  g_invoked_ctx = ctx;
  ++g_invokes;
}
static void StaleReady(void* ctx, int32_t sid, int32_t slot, void* h, uint64_t gen, int32_t pw, int32_t ph,
                       uint64_t fs) {
  (void)ctx; (void)sid; (void)slot; (void)h; (void)gen; (void)pw; (void)ph; (void)fs;
}

static void* g_closed_ctx = 0;
static int g_closed_saw_active = -1;
static int g_closed_calls = 0;
static void Reenter(void* ctx, uint64_t req, const char* m, uint32_t ml, const char* p, uint32_t pl);
static const ZanInvarHostVtable reenter_vt = {sizeof(ZanInvarHostVtable), 0, Reenter, 0, 0};
static void Reenter(void* ctx, uint64_t req, const char* m, uint32_t ml, const char* p, uint32_t pl) {
  (void)req; (void)m; (void)ml; (void)p; (void)pl;
  ++g_closed_calls;
  g_closed_ctx = ctx;
  g_closed_saw_active = g_hosts[5].active;
  zan_invar_attach("peek_rail", 9, 1, &reenter_vt, (void*)(uintptr_t)22);  // B takes id 5 in the call
}

static int g_bad = 0;
static void Check(int ok, const char* what) {
  if (!ok) {
    printf("ZAN_INVAR_BRIDGE_LEASE_FAIL: %s\n", what);
    ++g_bad;
  }
}

static int Refused(const char* kind, const ZanInvarHostVtable* vt, uintptr_t ctx) {
  const int before = g_pion_attaches;
  return zan_invar_attach(kind, (uint32_t)strlen(kind), 1, vt, (void*)ctx) == -1 && g_pion_attaches == before;
}

static ZanInvarRect drag_rects[16];
static uint32_t drag_count;
static void DragRects(void* ctx, const ZanInvarRect* rects, uint32_t count) {
  Check(ctx == drag_rects && count <= 16, "drag callback context and bound");
  drag_count = count;
  memcpy(drag_rects, rects, count * sizeof(*rects));
}

static int ContainsPixel(ZanInvarRect r, int x, int y) {
  return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void CheckDragCoverage(int sid, ZanInvarRect bar, ZanInvarRect card) {
  zan_bridge_set_drag_around_rects(sid, 100, 80, bar.x, bar.y, bar.w, bar.h,
                                   card.x, card.y, card.w, card.h);
  for (int y = 0; y < 80; ++y) {
    for (int x = 0; x < 100; ++x) {
      int hits = 0;
      for (uint32_t i = 0; i < drag_count; ++i)
        hits += ContainsPixel(drag_rects[i], x, y);
      Check(hits == !(ContainsPixel(bar, x, y) || ContainsPixel(card, x, y)),
            "each background pixel covered once, cards never covered");
    }
  }
}

static void TestDragRects(void) {
  const ZanInvarHostVtable vt = {sizeof(ZanInvarHostVtable), 0, Invoke, DragRects, 0};
  const int sid = zan_invar_attach("ntp", 3, 0, &vt, drag_rects);
  zan_bridge_set_drag_around_rect(sid, 100, 80, 10, 20, 70, 30);
  Check(drag_count == 4, "four drag strips");
  const ZanInvarRect bar = {10, 20, 70, 30};
  CheckDragCoverage(sid, bar, (ZanInvarRect){0});
  Check(drag_count == 4, "empty second hole preserves four strips");
  CheckDragCoverage(sid, bar, (ZanInvarRect){72, 54, 24, 22});
  Check(drag_count > 4, "two cards need more than four strips");
  CheckDragCoverage(sid, bar, (ZanInvarRect){60, 36, 30, 30});
  CheckDragCoverage(sid, (ZanInvarRect){-10, -8, 50, 40},
                    (ZanInvarRect){65, 40, 55, 50});
  zan_bridge_set_drag_around_rects(sid, 100, 80, 10, 20, 70, 30, NAN, 1, 2, 3);
  Check(drag_count == 0, "invalid second hole clears all strips");
  zan_bridge_set_drag_around_rect(sid, 100, 80, 0, 0, 0, 0);
  Check(drag_count == 1 && drag_rects[0].w == 100 && drag_rects[0].h == 80, "full drag");
  zan_bridge_set_drag_around_rect(sid, 100, 80, -20, -10, 40, 30);
  Check(drag_count == 2 && drag_rects[0].y == 20 && drag_rects[1].x == 20, "clipped exclusion");
  zan_bridge_set_drag_around_rect(sid, 100, 80, NAN, 0, 10, 20);
  Check(drag_count == 0, "invalid coordinate clears previous strips");
  zan_bridge_set_drag_around_rect(sid, 100, 80, 0, 0, 100, 80);
  Check(drag_count == 0, "full exclusion");
  zan_invar_detach(sid);

  // Top toolbar capability bit (1u << 14), Arc Peek rail bit (1u << 15), omnibox delta bit (1u << 7).
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_TOP_TOOLBAR) != 0,
        "top_toolbar capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PEEK_ARC_RAIL) != 0,
        "peek_arc_rail capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PEEK_HEADER) != 0,
        "peek_header capability stays advertised for compatibility");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PEEK_BAR) != 0,
        "peek_bar capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PERMISSION_PROMPT) != 0,
        "permission_prompt capability advertised");
  Check(ZAN_INVAR_CAP_PERMISSION_PROMPT == (1u << 28),
        "permission_prompt capability matches ABI bit 28");
  Check((zan_invar_capabilities() & (1u << 29)) != 0,
        "live_pages capability advertised (bit 29)");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_OMNIBOX_DELTA) != 0,
        "omnibox_delta capability advertised");
  const int tb_sid = zan_invar_attach("top_toolbar", 11, 0, &vt, drag_rects);
  Check(tb_sid == 5, "top_toolbar attaches cleanly");
  zan_bridge_set_drag_rects2(tb_sid, 206, 0, 6, 40, 420, 0, 560, 40);
  Check(drag_count == 2 &&
            drag_rects[0].x == 206 && drag_rects[0].w == 6 && drag_rects[0].h == 40 &&
            drag_rects[1].x == 420 && drag_rects[1].w == 560 && drag_rects[1].h == 40,
        "set_drag_rects2 delivers both gap and spacer rects");
  zan_bridge_set_drag_rects2(tb_sid, 0, 0, 0, 0, 452, 0, 560, 40);
  Check(drag_count == 1 && drag_rects[0].x == 452 && drag_rects[0].w == 560,
        "set_drag_rects2 filters empty rect");
  zan_bridge_set_drag_rects2(tb_sid, NAN, 0, 6, 40, 0, 0, 0, 0);
  Check(drag_count == 0, "set_drag_rects2 clears on invalid/empty rects");
  zan_invar_detach(tb_sid);
  zan_bridge_set_drag_rects2(tb_sid, 206, 0, 6, 40, 420, 0, 560, 40);
  Check(drag_count == 0, "detached top_toolbar ignores late set_drag_rects2");
}

int main(void) {
  const ZanInvarHostVtable vt = {sizeof(ZanInvarHostVtable), 0, Invoke, 0, 0};
  // The frozen 3b's display-only vtable: no invoke_json.
  const ZanInvarHostVtable display_only = {sizeof(ZanInvarHostVtable), 0, 0, 0, 0};
  zan_invar_init(ZAN_INVAR_ABI_VERSION);
  Check(g_pion_panic_hook != 0 && g_pion_panic_hook_before_init == 1,
        "zan_invar_init registers Pion panic hook before zan_pion_init");
  TestDragRects();

  // Site icon payload cap (<= 256 KiB accepted, > 256 KiB rejected):
  static uint8_t icon_buf[256u * 1024u + 1u];
  g_put_site_icon_calls = 0;
  g_put_site_icon_last_len = -1;
  zan_invar_put_site_icon("p:Default\x1f""github.com", 20, "h1", 2, icon_buf, 256u * 1024u);
  Check(g_put_site_icon_calls == 1 && g_put_site_icon_last_len == (int32_t)(256u * 1024u),
        "put_site_icon accepts payload up to 256 KiB");
  zan_invar_put_site_icon("p:Default\x1f""github.com", 20, "h2", 2, icon_buf, 256u * 1024u + 1u);
  Check(g_put_site_icon_calls == 1, "put_site_icon rejects payload > 256 KiB");
  zan_invar_put_site_icon("p:Default\x1f""github.com", 20, "h3", 2, NULL, 16u);
  Check(g_put_site_icon_calls == 1, "put_site_icon rejects NULL bytes with non-zero len");
  zan_invar_put_site_icon("p:Default\x1f""*", 11, "", 0, NULL, 0u);
  Check(g_put_site_icon_calls == 2 && g_put_site_icon_last_len == 0,
        "put_site_icon still allows 0-byte scope clear");

  Check(zan_invar_attach("peek_rail", 9, 1, &vt, (void*)(uintptr_t)7) == 5 && g_pion_lease == 7,
        "a rail's token handed to Pion as its lease");
  Check(zan_invar_attach("peek_rail", 9, 1, &vt, (void*)(uintptr_t)INT32_MAX) == 5 && g_pion_lease == INT32_MAX,
        "the upper bound handed as it is");
  Check(Refused("peek_rail", &vt, 0), "a rail with token 0 refused");
  Check(Refused("peek_rail", &vt, (uintptr_t)INT32_MAX + 1u), "a rail token past INT32_MAX refused");
  Check(Refused("peek_rail", &vt, (uintptr_t)&g_bad), "a rail context that is an address refused");
  Check(Refused("peek_rail", &display_only, 7), "a rail without invoke_json (the old display-only vtable) refused");

  int local = 0;
  Check(zan_invar_attach("sidebar", 7, 0, &vt, &local) == 5 && g_pion_lease == 0 && g_hosts[5].host_ctx == &local,
        "a sidebar: its context kept here, never handed on");
  Check(zan_invar_attach("toast", 5, 1, &display_only, &local) == 5 && g_pion_lease == 0,
        "other kinds attach without invoke_json as before");

  g_next_attach_sid = ZAN_MAX_SURFACES;
  g_last_detached_sid = -1;
  Check(zan_invar_attach("sidebar", 7, 0, &vt, &local) == -1 && g_last_detached_sid == ZAN_MAX_SURFACES,
        "sid >= ZAN_MAX_SURFACES detached before returning -1");
  g_next_attach_sid = 5;

  g_hosts[5].on_texture_ready = StaleReady;
  g_hosts[5].active = 1;
  zan_invar_attach("peek_rail", 9, 1, &vt, (void*)(uintptr_t)9);
  Check(g_hosts[5].on_texture_ready == 0, "an attach keeps nothing of the id's last host (its texture callback)");

  zan_bridge_invoke_json(5, 1, "peekRailDrawn", 13, "{}", 2);
  Check(g_invoked_ctx == (void*)(uintptr_t)9, "a tell reaches the id's current host");
  zan_invar_detach(5);
  Check(g_detach_saw_active == 0, "detach: the host's entry cleared before Pion's");
  const int invokes = g_invokes;
  zan_bridge_invoke_json(5, 2, "peekRailGone", 12, "{}", 2);
  Check(g_invokes == invokes, "after a detach a late tell reaches nobody");

  // Invar closes an id: the entry let go of first, the kept callback told after; a host attaching again in the call
  // (taking the same id) keeps its entry; with no method nothing is told; a bad id is ignored.
  zan_invar_attach("peek_rail", 9, 1, &reenter_vt, (void*)(uintptr_t)21);
  zan_bridge_surface_closed(5, "peekRailGone", 12, "{\"lease\":21}", 13);
  Check(g_closed_ctx == (void*)(uintptr_t)21 && g_closed_saw_active == 0, "told with the kept context after the entry went");
  Check(g_hosts[5].active && g_hosts[5].host_ctx == (void*)(uintptr_t)22, "B, attached in the call, keeps its entry");
  const int before_close = g_closed_calls;
  zan_bridge_surface_closed(5, 0, 0, 0, 0);
  Check(!g_hosts[5].active && g_closed_calls == before_close, "no method: entry let go of, nobody told");
  zan_bridge_surface_closed(0, "peekRailGone", 12, "{}", 2);
  zan_bridge_surface_closed(ZAN_MAX_SURFACES, "peekRailGone", 12, "{}", 2);
  Check(g_closed_calls == before_close, "bad ids ignored");

  // A rail's gone, and its host detaching the id explicitly inside that call: Pion's detach once, the entry clear,
  // nothing told twice.
  g_detach_calls = 0;
  zan_invar_attach("peek_rail", 9, 1, &detach_in_call_vt, (void*)(uintptr_t)31);
  const int calls_before = g_detach_in_call_tells;
  zan_bridge_surface_closed(5, "peekRailGone", 12, "{\"lease\":31}", 13);
  Check(g_detach_in_call_tells == calls_before + 1 && g_detach_calls == 1 && !g_hosts[5].active,
        "an explicit detach in the gone call: once, entry clear");
  // A non-rail with invoke_json (a sidebar) closed by Invar: its entry and texture callback go, its host is not called.
  zan_invar_attach("sidebar", 7, 0, &vt, &local);
  g_hosts[5].on_texture_ready = StaleReady;
  const int invokes_before = g_invokes;
  zan_bridge_surface_closed(5, 0, 0, 0, 0);
  Check(!g_hosts[5].active && !g_hosts[5].on_texture_ready && g_invokes == invokes_before,
        "a non-rail's close: nothing told, nothing of it kept");

#if defined(_WIN32)
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_TEXTURE_TEXT_INPUT) != 0,
        "texture text capability advertised");
  zan_invar_inject_focus(0, 1);
  zan_invar_inject_key(ZAN_MAX_SURFACES, 1, 0, 0);
  Check(zan_invar_inject_vk(ZAN_MAX_SURFACES, 0x20u, 0, 0) == 0 &&
            zan_invar_inject_vk(5, 0x20u, 0, 0) == 0,
        "invalid/inactive inject_vk dropped");
  zan_invar_inject_text(1, 1, NULL, 1, 0, 0);
  Check(!zan_invar_get_ime_state(-1, NULL, NULL, NULL, NULL, NULL) &&
            zan_invar_get_ime_action(-1) == 0 &&
            zan_invar_get_ime_action(5) == 0 && !input_calls,
        "invalid texture input dropped");
  zan_invar_attach("sidebar", 7, 0, &vt, &local);
  Check(zan_invar_inject_vk(5, 0x20u, 0x00390001u, 0) == 1 &&
            zan_invar_get_ime_action(5) == 4 && input_calls == 2,
        "active surface forwards inject_vk and get_ime_action");
  zan_invar_detach(5);
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_FRAME_DEMAND) != 0, "frame demand capability advertised");
  g_frame_demand = 1;
  Check(zan_invar_needs_frame() == 1, "pending frame forwarded");
  g_frame_demand = 0;
  Check(zan_invar_needs_frame() == 0, "idle state forwarded");
#else
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_FRAME_DEMAND) == 0, "no frame demand without the query");
#endif

#if defined(_WIN32) || defined(__APPLE__)
  // Invar's receipt of a frame presented: asked only of an id attached here, as Invar's own; its callback and its
  // withdrawal passed through as they are.
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PRESENTED) != 0, "receipts said");
  zan_invar_set_presented_callback(Presented);
  Check(g_presented_fn == Presented, "the callback is Invar's");
  g_receipt_wid = 0;
  Check(zan_invar_request_presented(5) == 0 && g_receipt_wid == 0, "an id not attached here: no ticket, Invar not asked");
  Check(zan_invar_request_presented(0) == 0 && zan_invar_request_presented(ZAN_MAX_SURFACES) == 0 && g_receipt_wid == 0,
        "bad ids: no ticket");
  zan_invar_attach("peek_rail", 9, 1, &vt, (void*)(uintptr_t)41);
  Check(zan_invar_request_presented(5) == 77 && g_receipt_wid == 5, "an attached id: Invar's ticket for its window");
  zan_invar_cancel_presented(5, 77);
  Check(g_receipt_cancelled == 77, "withdrawn as asked");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PRESENT_NOW) != 0, "present_now capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_DRAG_CARD) != 0, "drag_card capability advertised");
  g_present_now_wid = 0;
  g_present_now_calls = 0;
  Check(zan_invar_present_now(0) == 0 && zan_invar_present_now(ZAN_MAX_SURFACES) == 0 && g_present_now_calls == 0,
        "present_now rejects invalid surface_id without calling Invar");
  Check(zan_invar_present_now(5) == 1 && g_present_now_wid == 5 && g_present_now_calls == 1,
        "present_now forwards active surface_id to mb_embed_present_now");
  g_clear_visual_wid = 0;
  g_clear_visual_calls = 0;
  g_present_now_ex_wid = 0;
  g_present_now_ex_flags = 0;
  g_present_now_ex_calls = 0;
  g_set_flags_wid = 0;
  g_set_flags_val = 0;
  g_set_flags_calls = 0;
  g_cloak_wid = 0;
  g_cloak_on = 0;
  g_cloak_calls = 0;
  g_set_bounds_wid = 0;
  g_set_bounds_x = 0;
  g_set_bounds_y = 0;
  g_set_bounds_w = 0;
  g_set_bounds_h = 0;
  g_set_bounds_calls = 0;
  Check(zan_invar_clear_visual(0) == 0 && zan_invar_clear_visual(ZAN_MAX_SURFACES) == 0 && g_clear_visual_calls == 0,
        "clear_visual rejects invalid surface_id without calling Invar");
  Check(zan_invar_clear_visual(5) == 1 && g_clear_visual_wid == 5 && g_clear_visual_calls == 1,
        "clear_visual forwards active surface_id to mb_embed_clear_visual on both Win and macOS");
  const uint32_t ex_flags = ZAN_INVAR_PRESENT_NO_DWM_FLUSH | ZAN_INVAR_PRESENT_SYNC_PARENT;
  Check(zan_invar_present_now_ex(0, ex_flags) == 0 &&
            zan_invar_present_now_ex(ZAN_MAX_SURFACES, ex_flags) == 0 &&
            g_present_now_ex_calls == 0,
        "present_now_ex rejects invalid surface_id without calling Invar");
  Check(zan_invar_present_now_ex(5, ex_flags) == 1 &&
            g_present_now_ex_wid == 5 &&
            g_present_now_ex_flags == ex_flags &&
            g_present_now_ex_calls == 1,
        "present_now_ex forwards active surface_id and flags to mb_embed_present_now_ex on both Win and macOS");
  Check(zan_invar_set_root_cloaked(0, 1) == 0 && g_cloak_calls == 0,
        "set_root_cloaked rejects invalid surface_id");
  Check(zan_invar_set_root_cloaked(5, 1) == 1 && g_cloak_calls == 1 &&
            g_cloak_wid == 5 && g_cloak_on == 1,
        "set_root_cloaked forwards active surface_id and cloaked");
  Check(zan_invar_set_bounds(0, 4, 8, 240, 800) == 0 &&
            zan_invar_set_bounds(ZAN_MAX_SURFACES, 4, 8, 240, 800) == 0 &&
            g_set_bounds_calls == 0,
        "set_bounds rejects invalid surface_id without calling Invar");
  Check(zan_invar_set_bounds(5, 4, 8, 240, 800) == 1 &&
            g_set_bounds_calls == 1 && g_set_bounds_wid == 5 &&
            g_set_bounds_x == 4 && g_set_bounds_y == 8 &&
            g_set_bounds_w == 240 && g_set_bounds_h == 800,
        "set_bounds forwards active surface_id and bounds to mb_embed_set_bounds");
  zan_invar_detach(5);
  Check(zan_invar_present_now(5) == 0 && g_present_now_calls == 1,
        "present_now returns 0 for detached/inactive surface_id without calling Invar");
  Check(zan_invar_clear_visual(5) == 0,
        "clear_visual returns 0 for detached/inactive surface_id");
  Check(zan_invar_present_now_ex(5, ex_flags) == 0,
        "present_now_ex returns 0 for detached/inactive surface_id");
  Check(zan_invar_set_root_cloaked(5, 1) == 0,
        "set_root_cloaked returns 0 for detached/inactive surface_id");
  Check(zan_invar_set_bounds(5, 4, 8, 240, 800) == 0 && g_set_bounds_calls == 1,
        "set_bounds returns 0 for detached/inactive surface_id without calling Invar");
#else
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PRESENTED) == 0, "no receipts where Invar has none");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PRESENT_NOW) == 0, "no present_now where Invar has none");
  Check(zan_invar_present_now(5) == 0, "present_now returns 0 on unsupported platforms");
  Check(zan_invar_clear_visual(5) == 0, "clear_visual returns 0 on unsupported platforms");
  Check(zan_invar_present_now_ex(5, ZAN_INVAR_PRESENT_NO_DWM_FLUSH) == 0,
        "present_now_ex returns 0 on unsupported platforms");
  Check(zan_invar_set_root_cloaked(5, 1) == 0, "set_root_cloaked returns 0 on unsupported platforms");
  Check(zan_invar_set_bounds(5, 4, 8, 240, 800) == 0, "set_bounds returns 0 on unsupported platforms");
#endif

  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_LITTLE_ZAN_BAR) != 0,
        "little_zan_bar capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL) != 0,
        "collapsed_icon_rail capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_FOLDER_DELETE_ASK) != 0,
        "folder_delete_ask capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_DRM_CONTAINER) != 0,
        "drm_container capability advertised");
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_DOWNLOAD_HOLD) != 0,
        "download_hold capability advertised");
  Check(ZAN_INVAR_CAP_RAIL_IN_PLACE == (1u << 25),
        "rail_in_place capability bit is 1u << 25");
  Check(ZAN_RAIL_IN_PLACE_RELEASED == 1,
        "rail_in_place release gate is enabled");
  // Verify the single release-gate constant `ZAN_RAIL_IN_PLACE_RELEASED`:
  // when 0, only exact `ZAN_RAIL_IN_PLACE_DEV=1` enables bit 25; when 1, bit 25
  // is advertised by default regardless of the dev env override.
#if defined(_WIN32) && (!defined(__STDC_HOSTED__) || __STDC_HOSTED__ == 0)
extern int _putenv_s(const char* name, const char* value);
#endif
  {
    const int released = (ZAN_RAIL_IN_PLACE_RELEASED != 0);
    const char* cases[][2] = {
      { NULL, "default" },
      { "1", "env-1" },
      { "0", "env-zero" },
      { "true", "env-true" },
      { "10", "env-10" },
      { " 1", "env-space" },
      { "1 ", "env-trailing-space" },
      { "", "env-empty" },
    };
    const int dev_expect[] = { 0, 1, 0, 0, 0, 0, 0, 0 };
    for (size_t i = 0; i < sizeof(dev_expect) / sizeof(dev_expect[0]); ++i) {
#if defined(_WIN32)
      _putenv_s("ZAN_RAIL_IN_PLACE_DEV", cases[i][0] ? cases[i][0] : "");
#else
      if (cases[i][0]) {
        setenv("ZAN_RAIL_IN_PLACE_DEV", cases[i][0], 1);
      } else {
        unsetenv("ZAN_RAIL_IN_PLACE_DEV");
      }
#endif
      const int want = released ? 1 : dev_expect[i];
      const int got_on = (zan_invar_capabilities() & ZAN_INVAR_CAP_RAIL_IN_PLACE) != 0;
      Check(got_on == want, cases[i][1]);
    }
#if defined(_WIN32)
    _putenv_s("ZAN_RAIL_IN_PLACE_DEV", "");
#else
    unsetenv("ZAN_RAIL_IN_PLACE_DEV");
#endif
  }
#if defined(_WIN32)
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PREPARE_SHOW) != 0,
        "prepare_show capability advertised on Windows");
  zan_invar_set_prepared_callback(Prepared);
  Check(g_prepared_fn == Prepared,
        "set_prepared_callback forwards to mb_embed_set_prepared_callback");
  Check(zan_invar_prepare_show(0) == 0 &&
            zan_invar_prepare_show(ZAN_MAX_SURFACES) == 0 &&
            g_prepare_calls == 0,
        "prepare_show rejects invalid/out-of-range surface_id without calling Invar");
  zan_invar_cancel_prepare(5, 0);
  zan_invar_cancel_prepare(0, 88);
  zan_invar_cancel_prepare(ZAN_MAX_SURFACES, 88);
  Check(g_cancel_prepare_calls == 0,
        "cancel_prepare ignores ticket==0 and invalid/out-of-range surface_id");
  Check(zan_invar_prepare_show(5) == 0 && g_prepare_calls == 0,
        "prepare_show rejects inactive surface_id without calling Invar");
  int prep_ctx = 0;
  const ZanInvarHostVtable prep_vt = {
      sizeof(ZanInvarHostVtable), 0u, Invoke, 0, 0};
  g_next_attach_sid = 5;
  Check(zan_invar_attach("drm_container", 13, 1, &prep_vt, &prep_ctx) == 5,
        "drm_container attaches cleanly for prepare_show check");
  Check(zan_invar_prepare_show(5) == 88 && g_prepare_calls == 1 &&
            g_prepare_wid == 5,
        "prepare_show forwards active surface_id to mb_embed_prepare_show");
  zan_invar_cancel_prepare(5, 88);
  Check(g_cancel_prepare_calls == 1 && g_cancel_prepare_wid == 5 &&
            g_cancel_prepare_ticket == 88,
        "cancel_prepare forwards active surface_id and ticket");
  zan_invar_detach(5);
  Check(zan_invar_prepare_show(5) == 0 && g_prepare_calls == 1,
        "prepare_show returns 0 after detach without calling Invar");
#else
  Check((zan_invar_capabilities() & ZAN_INVAR_CAP_PREPARE_SHOW) == 0,
        "prepare_show capability not advertised off Windows");
  Check(zan_invar_prepare_show(5) == 0,
        "prepare_show returns 0 off Windows");
#endif
#if defined(__APPLE__) || defined(_WIN32)
#if defined(_WIN32)
  Check(g_unhandled_key_fn == 0,
        "init does not register mb_embed_set_unhandled_key_handler on Windows before a consuming host attaches");
#else
  Check(g_unhandled_key_fn != 0,
        "init registers mb_embed_set_unhandled_key_handler on macOS");
#endif
  int legacy_ctx = 0;
  const ZanInvarHostVtable legacy_vt = {
      sizeof(ZanInvarHostVtable), 0u, Invoke, 0, ProbeUnhandledKey};
  Check(zan_invar_attach("little_zan_bar", 14, 1, &legacy_vt, &legacy_ctx) == 5,
        "legacy host (host_flags=0) attaches cleanly");
#if defined(_WIN32)
  Check(g_unhandled_key_fn == 0,
        "legacy Windows host (host_flags=0) does not register mb_embed_set_unhandled_key_handler");
#endif
  int lz_ctx = 0;
  const ZanInvarHostVtable lz_vt = {
      sizeof(ZanInvarHostVtable), ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES,
      Invoke, 0, ProbeUnhandledKey};
  g_next_attach_sid = 6;
  Check(zan_invar_attach("sidebar", 7, 1, &lz_vt, &lz_ctx) == 6,
        "consuming host attaches cleanly");
  Check(g_unhandled_key_fn != 0,
        "consuming host registers mb_embed_set_unhandled_key_handler");
  g_unhandled_calls = 0;
  g_unhandled_ret = 1;
  Check(g_unhandled_key_fn(5, 6, 8, g_unhandled_key_ctx) == 0,
        "legacy surface (host_flags=0) never consumes shortcut");
#if defined(_WIN32)
  Check(g_unhandled_calls == 0,
        "legacy Windows surface callback not invoked through consuming handler");
#else
  Check(g_unhandled_calls == 1 && g_unhandled_ctx == &legacy_ctx,
        "legacy macOS surface still receives void callback without consuming");
#endif
  g_unhandled_calls = 0;
  g_unhandled_ret = 0;
  Check(g_unhandled_key_fn(6, 31, 8, g_unhandled_key_ctx) == 0,
        "unhandled key returns 0 when host passes through");
  Check(g_unhandled_calls == 1 && g_unhandled_ctx == &lz_ctx &&
            g_unhandled_code == 31u && g_unhandled_mods == 8u,
        "unhandled key forwards to active consuming host_vtable");
  g_unhandled_ret = 1;
  Check(g_unhandled_key_fn(6, 6, 8, g_unhandled_key_ctx) == 1,
        "unhandled key returns 1 when host consumes shortcut");
  Check(g_unhandled_key_fn(0, 13, 8, g_unhandled_key_ctx) == 0,
        "invalid wid 0 returns 0");
  Check(g_unhandled_key_fn(ZAN_MAX_SURFACES, 13, 8, g_unhandled_key_ctx) == 0,
        "out-of-range wid returns 0");
  zan_invar_detach(5);
  zan_invar_detach(6);
  Check(g_unhandled_key_fn(6, 53, 0, g_unhandled_key_ctx) == 0,
        "detached surface returns 0");
  Check(g_unhandled_calls == 2,
        "unhandled key ignores bad/detached surface ids");
#endif
  if (g_bad) {
    printf("zan_invar_bridge_lease_probe: FAIL (%d)\n", g_bad);
    return 1;
  }
  printf("ZAN_INVAR_BRIDGE_LEASE_PASS\n");
  return 0;
}
