// Leak gate for `libzan_invar_shell.dylib`: a surface that is attached and detached gives its memory back.
//
// What a window closing, the idle Command Bar being reclaimed and a toast going away come to in the library is
// zan_invar_attach .. zan_invar_detach. Before Invar gave a hosted tree back once it was let go (AFK-surf/invar#912),
// every such pair left the whole tree behind: about 235 KB for a 100-tab sidebar, 150 KB for the opened overlay,
// 40 KB for a toast, round after round without end.
//
// For the sidebar (100 tabs), the overlay (opened) and the toast, one after the other in one process (or only the one
// ZAN_LEAK_SURFACE names, so that each can be measured in a process of its own, side by side): attach the
// surface, put its native view in a window, push a snapshot, wait for its GPU completion receipt, then detach. After
// ZAN_LEAK_WARM rounds that are not measured, three stretches of ZAN_LEAK_STRETCH rounds each, the process's memory
// (phys_footprint, what Activity Monitor shows as Memory) read at the start and at the end of each stretch.
//
// The number judged is a slope, KB a round, and it is the smallest of the three stretches' slopes. That is what tells
// a leak from the readings' own movement. A leak is paid every round, so every stretch rises by it. The readings also
// move by themselves, in steps, up as well as down, and more on a busy machine. The steps are not in the heap (the
// malloc zone's bytes in use do not show them) and they are larger and more frequent the larger the surface drawn:
// with a 960x640 overlay and a 240x800 sidebar, single stretches moved by up to 7 MB and 1.4 MB on a machine under
// heavy load, the 360x64 toast's by 0.2 MB. What they are was not established (the layer's drawables being kept and
// let go late would fit). That is why the windows are small (what is given back does not depend on their size) and
// why the first 100 rounds are left out (the readings settle by several hundred KB in them).
//
// One step up lifts one stretch and not the other two, so the smallest of three is untouched by it; a surface whose
// smallest stretch is over ZAN_LEAK_LIMIT_KB is measured once more and fails only when it is over again. A failure
// is six stretches in a row, each over the limit. In the default short form (no ZAN_LEAK_LONG, ZAN_LEAK_STRETCH or
// ZAN_LEAK_LIMIT_KB set, covering both `mode 0` and `ZAN_LEAK_BOTH=1`), a surface that is over after those six
// 60-round stretches is confirmed on the same warm window with one authoritative long form (400-round stretches,
// 3 KB/round) using symmetric 2.0s run-loop quiescing before stretch 1 and after every stretch (never mixing 0.05s and
// 2.0s readings in the same slope): normal passes pay zero extra time, and a confirmation round clears only when BOTH
// the 3-stretch median AND the 1200-round net slope are at most 3 KB/round (so a single reclamation drop in one
// 400-round stretch cannot hide a steady leak across the other two; as with any finite-window slope gate, a leak
// smaller than the 3 KB/round threshold or offset by larger reclamation drops across multiple stretches can still pass).
// Short readings, `long_confirm` readings (including `median_kb_per_round`, `net_kb_per_round`, and `quiesce_sec`),
// and diagnostic `task_vm_info` / `malloc_zone_statistics` breakdowns are recorded in JSON; judgment uses only
// `phys_footprint` against the original limits.
//
// The limits are where the alarm is raised, not the size of leak the gate finds. A step down in one stretch hides,
// in that stretch, a leak smaller than itself, and the smallest stretch is the one judged: a leak near the limit, or
// one on a surface whose readings step a lot (the overlay's do most), can pass. The short form (stretches of 60
// rounds, limit 10 KB a round) is for a surface that keeps its tree, as all three did before the fix, the least of
// them four times the limit. ZAN_LEAK_LONG=1 measures stretches of 400 rounds against 3 KB a round, where a step
// weighs a seventh as much; the pull request that added the gate lists what each form caught and let through when a
// known amount was kept on one surface and on all three.
//
// Nothing passes by not being measured: a setting that is not a whole number in its range, a surface that does not
// attach and a memory reading that fails each end the run with an error (which surface, which stretch).
//
// ZAN_LEAK_BOTH=1 judges both forms in one process: after the warm rounds, each surface is judged in the short form
// (with its own second measurement) and, when it passes, at once in the long form on the same window (with its own
// second measurement), so the long form pays no second start and no second warm-up. When a surface exceeds the short
// limit twice in a row, it is confirmed with the stricter 400-round form (`median <= 3` and `net <= 3`, symmetric
// 2.0s quiesce); a cleared confirmation also populates the long JSON line without re-measuring 1200 rounds. It cannot
// be combined with ZAN_LEAK_LONG, ZAN_LEAK_STRETCH or ZAN_LEAK_LIMIT_KB, and it prints the short form's JSON line, then
// the long form's when a surface cleared into the long form.
//
// Settings (environment): ZAN_LEAK_BOTH 0 or 1; ZAN_LEAK_LONG 0 or 1; ZAN_LEAK_WARM rounds before the first reading (100);
// ZAN_LEAK_STRETCH rounds a stretch, at least 1 (60, long 400); ZAN_LEAK_LIMIT_KB at least 1 (10, long 3);
// ZAN_LEAK_SURFACE sidebar, overlay or toast to measure that one alone (unset: all three). Each surface is measured
// the same way alone as among the three: its own window, its own warm rounds and stretches, and phys_footprint is
// the process's own, so another process measuring beside it is not in its readings.
// To check the gate itself: ZAN_LEAK_SELFTEST_KB=<n> makes it keep n KB every round, on the surface named by
// ZAN_LEAK_SELFTEST_SURFACE (sidebar, overlay or toast) or on all three measured; ZAN_LEAK_SELFTEST_BLIND=<n> makes
// its n-th memory reading fail. A self-test surface that ZAN_LEAK_SURFACE leaves out ends the run with an error (the
// memory kept would never be measured, and the run would pass).
//
// The window is borderless, fully transparent, takes no mouse and is ordered to the back; the app never activates and
// no window is made key, so nothing comes to the front or takes the keyboard.
//
// Usage: appkit_leak_gate <libzan_invar_shell.dylib>
// Prints one JSON line last (with ZAN_LEAK_BOTH=1, the short form's and then the long form's), and only when every
// surface was measured (the one named, or all three); exit 0 when each is under the limit, 80 when one is over; 2 for a wrong usage or setting, 3 when the library does not load, 4 when a
// surface does not attach or present a frame, 5 when the process's memory cannot be read.

#include "zan_invar_abi.h"
#include "appkit_leak_judge.h"
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <dlfcn.h>
#import <mach/mach.h>
#import <malloc/malloc.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SIDEBAR, OVERLAY, TOAST, KINDS, STRETCHES = ZAN_LEAK_STRETCHES };
static const char *const kind_names[KINDS] = {"sidebar", "overlay", "toast"};

static void on_invoke(void *ctx, uint64_t req, const char *m, uint32_t n, const char *p, uint32_t l) {
  (void)ctx; (void)req; (void)m; (void)n; (void)p; (void)l;
}
static void on_drag_rects(void *ctx, const ZanInvarRect *r, uint32_t n) { (void)ctx; (void)r; (void)n; }

static void pump(double sec) {
  NSDate *until = [NSDate dateWithTimeIntervalSinceNow:sec];
  while (until.timeIntervalSinceNow > 0) {
    [[NSRunLoop mainRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.004]];
  }
}

// One FAIL line, whatever a setting's value holds (a line break in it is printed as a space).
static _Noreturn void die(int code, const char *fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  for (char *c = msg; *c; c++) {
    if (*c == '\n' || *c == '\r') *c = ' ';
  }
  fprintf(stderr, "FAIL: Leak gate: %s\n", msg);
  exit(code);
}

static int selftest_kb, selftest_kind = KINDS, selftest_blind, readings;

// The process's memory snapshot (judgment uses only `phys_footprint`; the remaining `task_vm_info` and
// `malloc_zone_statistics` fields are diagnostic observability), read before stretch 1 (`stretch` 0) or after stretch
// `stretch` of the first or second measurement of a surface (with ZAN_LEAK_BOTH=1, or a short-mode long confirmation,
// the long form's are the third and fourth). A reading that fails ends the run: taken as 0 it made every slope 0, and a pass.
static double read_mem_kb(int kind, int measurement, int stretch, ZanLeakMemSnap *snap_out) {
  task_vm_info_data_t info;
  memset(&info, 0, sizeof(info));
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  kern_return_t kr = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count);
  if (++readings == selftest_blind) kr = KERN_FAILURE;
  if (kr != KERN_SUCCESS || count < TASK_VM_INFO_REV1_COUNT || info.phys_footprint == 0) {
    die(5, "%s: the process's memory could not be read %s stretch %d of measurement %d (task_info returned %d)",
        kind_names[kind], stretch ? "after" : "before", stretch ? stretch : 1, measurement, kr);
  }
  double phys = (double)info.phys_footprint / 1024.0;
  if (snap_out) {
    malloc_statistics_t ms;
    memset(&ms, 0, sizeof(ms));
    malloc_zone_statistics(NULL, &ms);
    snap_out->phys_kb = phys;
    snap_out->internal_kb = (double)info.internal / 1024.0;
    snap_out->compressed_kb = (double)info.compressed / 1024.0;
    snap_out->external_kb = (double)info.external / 1024.0;
    snap_out->reusable_kb = (double)info.reusable / 1024.0;
    snap_out->purgeable_pmap_kb = (double)info.purgeable_volatile_pmap / 1024.0;
    snap_out->malloc_in_use_kb = (double)ms.size_in_use / 1024.0;
    snap_out->malloc_alloc_kb = (double)ms.size_allocated / 1024.0;
  }
  return phys;
}

// A setting: unset or empty is `dflt`; anything but a whole number from `lo` to `hi` ends the run (atoi read "oops"
// as 0, and a run of no rounds passed).
static int env_int(const char *name, int dflt, int lo, int hi) {
  const char *v = getenv(name);
  if (!v || !*v) return dflt;
  char *end = NULL;
  errno = 0;
  long n = strtol(v, &end, 10);
  if (*v < '0' || *v > '9' || errno || *end || n < lo || n > hi) {
    die(2, "%s=%s is not a whole number from %d to %d", name, v, lo, hi);
  }
  return (int)n;
}

// A surface named by setting `name`: unset or empty is KINDS (none named); anything but a surface's name ends the run.
static int env_kind(const char *name) {
  const char *v = getenv(name);
  if (!v || !*v) return KINDS;
  for (int kind = 0; kind < KINDS; kind++) {
    if (!strcmp(v, kind_names[kind])) return kind;
  }
  die(2, "%s=%s is not sidebar, overlay or toast", name, v);
}

static NSString *snapshot(int kind, const char *rail_pres) {
  if (kind == TOAST) return @"{\"toastOnly\":true,\"toast\":{\"message\":\"Link copied to the clipboard\",\"pad\":8}}";
  NSMutableString *s = [NSMutableString string];
  [s appendString:@"{\"windowId\":\"gate\",\"activeProfileId\":\"Default\",\"activeSpaceId\":\"sp-work\",\"activeTabId\":150,"
                   "\"activeUrl\":\"https://site0.example.com/page/0\",\"sidebarWidth\":240,"
                   "\"profiles\":[{\"id\":\"Default\",\"name\":\"Personal\"}],"
                   "\"spaces\":[{\"id\":\"sp-work\",\"name\":\"Work\",\"profileId\":\"Default\"}],"
                   "\"favorites\":[{\"id\":\"f1\",\"title\":\"GitHub\",\"url\":\"https://github.com\"},"
                   "{\"id\":\"f2\",\"title\":\"Linear\",\"url\":\"https://linear.app\"}],"];
  if (rail_pres) {
    [s appendFormat:@"\"topToolbarVisible\":true,\"sidebarPresentation\":\"%s\",\"collapsedIconRailPref\":true,"
                     "\"collapsedIconRailWidth\":52,\"railInPlace\":true,\"sidebarExpandedWidth\":244,"
                     "\"sidebarSide\":\"left\",\"sidebarSidePref\":\"left\",\"windowWidth\":1100,\"windowHeight\":800,"
                     "\"hostCaps\":{\"collapsedIconRailV1\":true,\"railInPlaceV1\":true,\"sidebarSideV1\":true},", rail_pres];
  }
  if (kind == OVERLAY) {
    [s appendString:@"\"overlay\":{\"open\":true,\"seq\":1,\"intent\":\"newTab\",\"scope\":\"all\",\"initialQuery\":\"\"},"];
  }
  [s appendString:@"\"tabs\":["];
  for (int i = 0; i < 100; i++) {
    [s appendFormat:@"%s{\"id\":%d,\"title\":\"Tab %d: a page title\",\"url\":\"https://site%d.example.com/page/%d\",\"spaceId\":\"sp-work\"}",
                    i ? "," : "", 100 + i, i, i % 17, i];
  }
  [s appendString:@"]}"];
  return s;
}

static zan_invar_attach_fn attach_fn;
static zan_invar_native_view_fn view_fn;
static zan_invar_push_snapshot_fn push_fn;
static zan_invar_request_presented_fn request_presented_fn;
static zan_invar_cancel_presented_fn cancel_presented_fn;
static zan_invar_detach_fn detach_fn;
static ZanInvarHostVtable vt;
static void *volatile selftest_kept;

// Rounds and receipt callbacks both run on the main thread.
static int32_t presented_sid;
static uint64_t presented_ticket;
static BOOL presented_done;

static void on_presented(int32_t sid, uint64_t ticket) {
  if (sid == presented_sid && ticket == presented_ticket) presented_done = YES;
}

static void push_and_wait_frame(int sid, const char *name, NSString *snap) {
  const char *json = snap.UTF8String;
  push_fn(sid, json, (uint32_t)strlen(json));
  presented_sid = sid;
  presented_done = NO;
  presented_ticket = request_presented_fn(sid);
  if (!presented_ticket) die(4, "%s could not request frame receipt", name);

  // Requesting the receipt schedules the next frame. Keep the view attached
  // until the main thread receives its matching GPU completion.
  double deadline = CACurrentMediaTime() + 5.0;
  while (!presented_done) {
    if (CACurrentMediaTime() >= deadline) {
      cancel_presented_fn(sid, presented_ticket);
      die(4, "%s frame completion timed out", name);
    }
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.005, true);
  }
  presented_sid = 0;
  presented_ticket = 0;
}

// One attach, one or more snapshots with GPU receipts, detach.
static void one_round(NSWindow *win, int kind, NSArray<NSString *> *snaps) {
  @autoreleasepool {
    const char *name = kind_names[kind];
    int sid = attach_fn(name, (uint32_t)strlen(name), kind == SIDEBAR ? 0 : 1, &vt, "gate");
    NSView *box = sid > 0 ? (__bridge NSView *)view_fn(sid) : nil;
    if (!box) die(4, "%s could not be attached", name);
    box.frame = win.contentView.bounds;
    [win.contentView addSubview:box];
    for (NSString *snap in snaps) {
      push_and_wait_frame(sid, name, snap);
    }
    [box removeFromSuperview];
    detach_fn(sid);
    // Run ready cleanup work without sleeping. Bound the drain in case sources keep firing.
    for (int i = 0; i < 16; i++) {
      if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) != kCFRunLoopRunHandledSource) break;
    }
  }
  if (selftest_kb > 0 && (selftest_kind == KINDS || selftest_kind == kind)) {
    // (kept on a chain the compiler cannot see the end of, or it would drop the allocation)
    size_t bytes = (size_t)selftest_kb * 1024;
    void **p = malloc(bytes);
    if (!p) die(5, "the self-test could not keep %d KB", selftest_kb);
    *p = selftest_kept;
    // Use one SplitMix64 stream across rounds. Under memory pressure macOS can compress
    // uniform memset pages, potentially hiding the synthetic leak in phys_footprint.
    _Static_assert(sizeof(void *) == sizeof(uint64_t), "expected 64-bit pointers");
    static uint64_t selftest_rng;
    uint64_t *words = (uint64_t *)(p + 1);
    for (size_t i = 0; i < (bytes - sizeof(*p)) / sizeof(*words); i++) {
      uint64_t z = (selftest_rng += 0x9e3779b97f4a7c15ULL);
      z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
      z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
      words[i] = z ^ (z >> 31);
    }
    selftest_kept = p;
  }
}

// Three stretches of `stretch` rounds with symmetric `quiesce_sec` before stretch 1 and after every stretch:
// each one's KB a round into `slope`; returns the smallest of them.
static double measure(NSWindow *win, int kind, NSArray<NSString *> *snaps, NSArray<NSString *> *alt_snaps, int stretch, int measurement,
                      double quiesce_sec, double slope[STRETCHES], ZanLeakMemDiag *diag_out) {
  double least = 0;
  ZanLeakMemSnap start_snap, end_snap;
  memset(&start_snap, 0, sizeof(start_snap));
  memset(&end_snap, 0, sizeof(end_snap));
  pump(quiesce_sec);
  double before = read_mem_kb(kind, measurement, 0, &start_snap);
  for (int s = 0; s < STRETCHES; s++) {
    for (int k = 0; k < stretch; k++) one_round(win, kind, (alt_snaps != nil && (k & 1)) ? alt_snaps : snaps);
    pump(quiesce_sec);
    double after = read_mem_kb(kind, measurement, s + 1, s == STRETCHES - 1 ? &end_snap : NULL);
    slope[s] = (after - before) / (double)stretch;
    if (s == 0 || slope[s] < least) least = slope[s];
    before = after;
  }
  if (diag_out) {
    diag_out->valid = true;
    diag_out->start = start_snap;
    diag_out->end = end_snap;
  }
  return least;
}

typedef struct {
  NSWindow *__unsafe_unretained win;
  int kind;
  NSArray<NSString *> *__unsafe_unretained snaps;
  NSArray<NSString *> *__unsafe_unretained alt_snaps;
} MeasureCtx;

static void measure_cb(void *ctx, int stretch, int measurement, double quiesce_sec,
                       double slopes[ZAN_LEAK_STRETCHES], ZanLeakMemDiag *diag_out) {
  MeasureCtx *mc = (MeasureCtx *)ctx;
  (void)measure(mc->win, mc->kind, mc->snaps, mc->alt_snaps, stretch, measurement, quiesce_sec, slopes, diag_out);
}

// One form judged on a surface whose window has had its warm rounds (delegates judgment, long confirmation,
// and JSON/stderr formatting to `appkit_leak_judge.h`). Returns YES when the surface fails.
static BOOL judge(NSWindow *win, int kind, NSArray<NSString *> *snaps, NSArray<NSString *> *alt_snaps,
                  int stretch, double limit, int measurement,
                  BOOL confirm_long, NSMutableString *out, NSMutableString *long_out, BOOL *ran_confirm_pass_out) {
  MeasureCtx ctx = {win, kind, snaps, alt_snaps};
  char json_storage[4096], long_json_storage[4096], msg_storage[4096];
  ZanLeakStrBuf json_buf, long_json_buf, msg_buf;
  zan_leak_buf_init(&json_buf, json_storage, sizeof(json_storage));
  zan_leak_buf_init(&long_json_buf, long_json_storage, sizeof(long_json_storage));
  zan_leak_buf_init(&msg_buf, msg_storage, sizeof(msg_storage));
  bool ran_confirm_pass = false;
  bool over = zan_leak_judge_surface(measure_cb, &ctx, kind_names[kind], stretch, limit, measurement,
                                     confirm_long ? true : false, out.length > 0, &json_buf, &msg_buf,
                                     long_out != nil && long_out.length > 0,
                                     long_out != nil ? &long_json_buf : NULL, &ran_confirm_pass);
  if (json_buf.truncated || long_json_buf.truncated || msg_buf.truncated) {
    die(5, "%s: leak gate output buffer truncated", kind_names[kind]);
  }
  if (msg_buf.len > 0) fputs(msg_buf.data, stderr);
  [out appendFormat:@"%s", json_buf.data];
  if (long_out != nil && long_json_buf.len > 0) [long_out appendFormat:@"%s", long_json_buf.data];
  if (ran_confirm_pass_out) *ran_confirm_pass_out = ran_confirm_pass ? YES : NO;
  return over ? YES : NO;
}

static const char *nonempty_env(const char *name) {
  const char *v = getenv(name);
  return v && *v ? v : NULL;
}

int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 2) {
      fprintf(stderr, "Usage: %s <libzan_invar_shell.dylib>\n", argv[0]);
      return 2;
    }
    int is_both = env_int("ZAN_LEAK_BOTH", 0, 0, 1);
    if (is_both && (nonempty_env("ZAN_LEAK_LONG") || nonempty_env("ZAN_LEAK_STRETCH") || nonempty_env("ZAN_LEAK_LIMIT_KB"))) {
      die(2, "ZAN_LEAK_BOTH=1 cannot be combined with ZAN_LEAK_LONG, ZAN_LEAK_STRETCH or ZAN_LEAK_LIMIT_KB");
    }
    int is_long = env_int("ZAN_LEAK_LONG", 0, 0, 1);
    BOOL confirm_long = zan_leak_should_confirm_long(is_long != 0, is_both != 0,
                                                     nonempty_env("ZAN_LEAK_STRETCH") != NULL,
                                                     nonempty_env("ZAN_LEAK_LIMIT_KB") != NULL) ? YES : NO;
    int warm = env_int("ZAN_LEAK_WARM", 100, 0, 100000), stretch = env_int("ZAN_LEAK_STRETCH", is_long ? ZAN_LEAK_LONG_STRETCH : 60, 1, 100000);
    double limit = (double)env_int("ZAN_LEAK_LIMIT_KB", is_long ? ZAN_LEAK_LONG_LIMIT_KB : 10, 1, 1000000);
    selftest_kb = env_int("ZAN_LEAK_SELFTEST_KB", 0, 0, 4096);
    selftest_blind = env_int("ZAN_LEAK_SELFTEST_BLIND", 0, 0, 1000000);
    selftest_kind = env_kind("ZAN_LEAK_SELFTEST_SURFACE");
    int only = env_kind("ZAN_LEAK_SURFACE");
    if (only != KINDS && selftest_kind != KINDS && selftest_kind != only) {
      die(2, "ZAN_LEAK_SELFTEST_SURFACE=%s is not measured with ZAN_LEAK_SURFACE=%s", kind_names[selftest_kind],
          kind_names[only]);
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    void *lib = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!lib) {
      fprintf(stderr, "FAIL: dlopen(%s): %s\n", argv[1], dlerror());
      return 3;
    }
    zan_invar_init_fn init = dlsym(lib, "zan_invar_init");
    attach_fn = dlsym(lib, "zan_invar_attach");
    view_fn = dlsym(lib, "zan_invar_native_view");
    push_fn = dlsym(lib, "zan_invar_push_snapshot");
    zan_invar_set_presented_callback_fn set_presented_callback = dlsym(lib, "zan_invar_set_presented_callback");
    request_presented_fn = dlsym(lib, "zan_invar_request_presented");
    cancel_presented_fn = dlsym(lib, "zan_invar_cancel_presented");
    detach_fn = dlsym(lib, "zan_invar_detach");
    if (!init || !attach_fn || !view_fn || !push_fn || !detach_fn ||
        !set_presented_callback || !request_presented_fn || !cancel_presented_fn || init(ZAN_INVAR_ABI_VERSION) != 1) {
      fprintf(stderr, "FAIL: ABI symbol lookup or init failed\n");
      return 3;
    }
    set_presented_callback(on_presented);
    vt = (ZanInvarHostVtable){sizeof(vt), 0, on_invoke, on_drag_rects, NULL};

    static const NSSize sizes[KINDS] = {{240, 200}, {320, 160}, {360, 64}};
    // (with ZAN_LEAK_BOTH=1, `stretch` and `limit` are the short form's; the long form uses LONG_STRETCH / LONG_LIMIT_KB)
    NSMutableString *out = [NSMutableString string], *out_long = [NSMutableString string];
    BOOL ok = YES, ok_long = YES;
    for (int kind = 0; kind < KINDS; kind++) {
      if (only != KINDS && kind != only) continue;
      NSWindow *win = [[NSWindow alloc] initWithContentRect:NSMakeRect(40, 40, sizes[kind].width, sizes[kind].height)
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
      win.releasedWhenClosed = NO;
      win.alphaValue = 0.0;
      win.opaque = NO;
      win.ignoresMouseEvents = YES;
      win.hasShadow = NO;
      [win orderBack:nil];
      NSArray<NSString *> *snaps = @[snapshot(kind, NULL)];
      NSArray<NSString *> *alt_snaps = (kind == SIDEBAR)
          ? @[snapshot(kind, "pinned"), snapshot(kind, "rail"), snapshot(kind, "floating")]
          : nil;
      for (int k = 0; k < warm; k++) one_round(win, kind, (alt_snaps != nil && (k & 1)) ? alt_snaps : snaps);
      BOOL ran_confirm_pass = NO;
      if (judge(win, kind, snaps, alt_snaps, stretch, limit, 1, confirm_long, out, is_both ? out_long : nil, &ran_confirm_pass)) {
        ok = NO;
      } else if (is_both && !ran_confirm_pass &&
                 judge(win, kind, snaps, alt_snaps, ZAN_LEAK_LONG_STRETCH, ZAN_LEAK_LONG_LIMIT_KB, 3, NO, out_long, nil, NULL)) {
        // (the long form on the same window, warm and settled: only for a surface the short form passed without
        // already clearing long confirmation, so one surface never has two FAIL lines or double-runs 1200 rounds)
        ok_long = NO;
      }
      [win close];
    }
    printf("{\"ok\":%s,\"limit_kb_per_round\":%.0f,\"warm\":%d,\"stretch\":%d,%s}\n", ok ? "true" : "false", limit, warm, stretch,
           out.UTF8String);
    if (out_long.length) {
      printf("{\"ok\":%s,\"limit_kb_per_round\":%d,\"warm\":%d,\"stretch\":%d,%s}\n", ok_long ? "true" : "false", ZAN_LEAK_LONG_LIMIT_KB,
             warm, ZAN_LEAK_LONG_STRETCH, out_long.UTF8String);
    }
    ok = ok && ok_long;
    return ok ? 0 : 80;
  }
}
