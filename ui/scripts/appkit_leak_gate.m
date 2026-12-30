// Leak gate for `libzan_remote.dylib`: a surface that is attached and detached gives its memory back.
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
// ZAN_LEAK_SURFACE sidebar, overlay, toast or sidebar_rail to measure that one alone (unset: all four). Each surface
// is measured the same way alone as among the four: its own window, its own warm rounds and stretches, and
// phys_footprint is the process's own, so another process measuring beside it is not in its readings.
// To check the gate itself: ZAN_LEAK_SELFTEST_KB=<n> makes it keep n KB every round, on the surface named by
// ZAN_LEAK_SELFTEST_SURFACE (sidebar, overlay or toast) or on all three legacy surfaces measured;
// ZAN_LEAK_SELFTEST_BLIND=<n> makes its n-th memory reading fail. A self-test surface that ZAN_LEAK_SURFACE leaves out
// ends the run with an error (the memory kept would never be measured, and the run would pass).
//
// The window is borderless, fully transparent, takes no mouse and is ordered to the back; the app never activates and
// no window is made key, so nothing comes to the front or takes the keyboard.
//
// Usage: appkit_leak_gate <libzan_remote.dylib>
// Prints one JSON line last (with ZAN_LEAK_BOTH=1, the short form's and then the long form's), and only when every
// surface was measured (the one named, or all three); exit 0 when each is under the limit, 80 when one is over; 2 for a wrong usage or setting, 3 when the library does not load, 4 when a
// surface does not attach or present a frame, 5 when the process's memory cannot be read.

#include "zan_remote_api.h"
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
enum { SURF_SIDEBAR, SURF_OVERLAY, SURF_TOAST, SURF_SIDEBAR_RAIL, SURF_ALL };
static const char *const surface_names[SURF_ALL] = {"sidebar", "overlay", "toast", "sidebar_rail"};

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
static double read_mem_kb(const char *label, int measurement, int stretch, ZanLeakMemSnap *snap_out) {
  task_vm_info_data_t info;
  memset(&info, 0, sizeof(info));
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  kern_return_t kr = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count);
  if (++readings == selftest_blind) kr = KERN_FAILURE;
  if (kr != KERN_SUCCESS || count < TASK_VM_INFO_REV1_COUNT || info.phys_footprint == 0) {
    die(5, "%s: the process's memory could not be read %s stretch %d of measurement %d (task_info returned %d)",
        label, stretch ? "after" : "before", stretch ? stretch : 1, measurement, kr);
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

// A measured surface named by ZAN_LEAK_SURFACE: unset or empty is SURF_ALL (all four); else must match surface_names.
static int env_surface(const char *name) {
  const char *v = getenv(name);
  if (!v || !*v) return SURF_ALL;
  for (int s = 0; s < SURF_ALL; s++) {
    if (!strcmp(v, surface_names[s])) return s;
  }
  die(2, "%s=%s is not sidebar, overlay, toast or sidebar_rail", name, v);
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
                     "\"collapsedIconRailWidth\":52,\"railInPlace\":true,\"sidebarExpandedWidth\":240,"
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

static const ZanRemoteApi *remote_api;
static ZanInvarHostVtable vt;
static void *volatile selftest_kept;

// Rounds and packet callbacks both run on the main thread.
static int32_t expected_sid;
static ZanRemoteLease last_lease;
static BOOL packet_received;

static void on_wake(void *ctx) { (void)ctx; }
static int on_enqueue(void *ctx, ZanRemoteLease lease, void *data, uint32_t flags) {
  (void)ctx;
  (void)flags;
  if ((int32_t)lease.surface == expected_sid && data && ((__bridge NSData *)data).length > 0) {
    last_lease = lease;
    packet_received = YES;
  }
  return 1;
}

// One attach, one or more snapshots producing remote frame packets, retire, detach.
static void one_round(NSWindow *win, int kind, BOOL allow_selftest, NSArray<NSString *> *snaps) {
  @autoreleasepool {
    const char *name = kind_names[kind];
    int sid = remote_api->attach(name, (uint32_t)strlen(name), kind == SIDEBAR ? 0 : 1, &vt, "gate");
    NSView *box = sid > 0 ? (__bridge NSView *)remote_api->view(sid) : nil;
    if (!box) die(4, "%s could not be attached", name);
    NSRect bounds = win.contentView.bounds;
    box.frame = bounds;
    [win.contentView addSubview:box];
    if (!remote_api->resize(sid, bounds.size.width, bounds.size.height, 2.0)) {
      die(4, "%s resize failed", name);
    }
    for (NSString *snap in snaps) {
      const char *json = snap.UTF8String;
      remote_api->snapshot(sid, json, (uint32_t)strlen(json));
      expected_sid = sid;
      packet_received = NO;
      remote_api->invalidate(sid);
      double now_ms = NSProcessInfo.processInfo.systemUptime * 1000.0;
      if (!remote_api->tick(now_ms) || !packet_received) {
        die(4, "%s did not produce a remote frame packet", name);
      }
      remote_api->retire(last_lease, 0);
      expected_sid = 0;
    }
    [box removeFromSuperview];
    remote_api->detach(sid);
    // Run ready cleanup work without sleeping. Bound the drain in case sources keep firing.
    for (int i = 0; i < 16; i++) {
      if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) != kCFRunLoopRunHandledSource) break;
    }
  }
  if (allow_selftest && selftest_kb > 0 && (selftest_kind == KINDS || selftest_kind == kind)) {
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
static double measure(NSWindow *win, int kind, const char *label, BOOL allow_selftest, NSArray<NSString *> *snaps,
                      int stretch, int measurement, double quiesce_sec, double slope[STRETCHES], ZanLeakMemDiag *diag_out) {
  double least = 0;
  ZanLeakMemSnap start_snap, end_snap;
  memset(&start_snap, 0, sizeof(start_snap));
  memset(&end_snap, 0, sizeof(end_snap));
  pump(quiesce_sec);
  double before = read_mem_kb(label, measurement, 0, &start_snap);
  for (int s = 0; s < STRETCHES; s++) {
    for (int k = 0; k < stretch; k++) one_round(win, kind, allow_selftest, snaps);
    pump(quiesce_sec);
    double after = read_mem_kb(label, measurement, s + 1, s == STRETCHES - 1 ? &end_snap : NULL);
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
  const char *label;
  BOOL allow_selftest;
  NSArray<NSString *> *__unsafe_unretained snaps;
} MeasureCtx;

static void measure_cb(void *ctx, int stretch, int measurement, double quiesce_sec,
                       double slopes[ZAN_LEAK_STRETCHES], ZanLeakMemDiag *diag_out) {
  MeasureCtx *mc = (MeasureCtx *)ctx;
  (void)measure(mc->win, mc->kind, mc->label, mc->allow_selftest, mc->snaps, stretch, measurement, quiesce_sec, slopes, diag_out);
}

// One form judged on a surface whose window has had its warm rounds (delegates judgment, long confirmation,
// and JSON/stderr formatting to `appkit_leak_judge.h`). Returns YES when the surface fails.
static BOOL judge(NSWindow *win, int kind, const char *label, BOOL allow_selftest, NSArray<NSString *> *snaps,
                  int stretch, double limit, int measurement,
                  BOOL confirm_long, NSMutableString *out, NSMutableString *long_out, BOOL *ran_confirm_pass_out) {
  MeasureCtx ctx = {win, kind, label, allow_selftest, snaps};
  char json_storage[4096], long_json_storage[4096], msg_storage[4096];
  ZanLeakStrBuf json_buf, long_json_buf, msg_buf;
  zan_leak_buf_init(&json_buf, json_storage, sizeof(json_storage));
  zan_leak_buf_init(&long_json_buf, long_json_storage, sizeof(long_json_storage));
  zan_leak_buf_init(&msg_buf, msg_storage, sizeof(msg_storage));
  bool ran_confirm_pass = false;
  bool over = zan_leak_judge_surface(measure_cb, &ctx, label, stretch, limit, measurement,
                                     confirm_long ? true : false, out.length > 0, &json_buf, &msg_buf,
                                     long_out != nil && long_out.length > 0,
                                     long_out != nil ? &long_json_buf : NULL, &ran_confirm_pass);
  if (json_buf.truncated || long_json_buf.truncated || msg_buf.truncated) {
    die(5, "%s: leak gate output buffer truncated", label);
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
      fprintf(stderr, "Usage: %s <libzan_remote.dylib>\n", argv[0]);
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
    int only = env_surface("ZAN_LEAK_SURFACE");
    if ((only == SURF_SIDEBAR_RAIL && selftest_kind != KINDS) ||
        (only != SURF_ALL && only != SURF_SIDEBAR_RAIL && selftest_kind != KINDS && selftest_kind != only)) {
      die(2, "ZAN_LEAK_SELFTEST_SURFACE=%s is not measured with ZAN_LEAK_SURFACE=%s",
          kind_names[selftest_kind], surface_names[only]);
    }
    if (only == SURF_SIDEBAR_RAIL && selftest_kb > 0 && selftest_kind == KINDS) {
      die(2, "ZAN_LEAK_SELFTEST_KB=%d is not measured with ZAN_LEAK_SURFACE=%s",
          selftest_kb, surface_names[only]);
    }
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

    void *lib = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!lib) {
      fprintf(stderr, "FAIL: dlopen(%s): %s\n", argv[1], dlerror());
      return 3;
    }
    const ZanRemoteApi *(*get_api)(void) = dlsym(lib, "zan_remote_v1");
    remote_api = get_api ? get_api() : NULL;
    if (!remote_api || !remote_api->start || !remote_api->attach || !remote_api->view ||
        !remote_api->resize || !remote_api->snapshot || !remote_api->invalidate ||
        !remote_api->tick || !remote_api->retire || !remote_api->detach ||
        !remote_api->start(NULL, on_wake, on_enqueue, 1,
                           ZAN_REMOTE_SIDEBAR | ZAN_REMOTE_OVERLAY | ZAN_REMOTE_TOAST)) {
      fprintf(stderr, "FAIL: remote ABI symbol lookup or start failed\n");
      return 3;
    }
    vt = (ZanInvarHostVtable){sizeof(vt), 0, on_invoke, on_drag_rects, NULL};

    static const NSSize sizes[KINDS] = {{240, 200}, {320, 160}, {360, 64}};
    // (with ZAN_LEAK_BOTH=1, `stretch` and `limit` are the short form's; the long form uses LONG_STRETCH / LONG_LIMIT_KB)
    NSMutableString *out = [NSMutableString string], *out_long = [NSMutableString string];
    BOOL ok = YES, ok_long = YES;
    // Run legacy `sidebar`, `overlay`, `toast` first (preserving exact reading indices for `ZAN_LEAK_SELFTEST_BLIND`),
    // then judge `sidebar_rail` independently (no alternating dilution, window width matches `sidebarExpandedWidth: 240`).
    typedef struct {
      int kind;
      int surface;
      const char *label;
      BOOL rail_path;
    } GateCase;
    static const GateCase cases[] = {
      {SIDEBAR, SURF_SIDEBAR, "sidebar", NO},
      {OVERLAY, SURF_OVERLAY, "overlay", NO},
      {TOAST, SURF_TOAST, "toast", NO},
      {SIDEBAR, SURF_SIDEBAR_RAIL, "sidebar_rail", YES},
    };
    const int ncases = (int)(sizeof(cases) / sizeof(cases[0]));
    for (int ci = 0; ci < ncases; ci++) {
      int kind = cases[ci].kind;
      if (only != SURF_ALL && cases[ci].surface != only) continue;
      BOOL allow_selftest = !cases[ci].rail_path;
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
      NSArray<NSString *> *snaps = cases[ci].rail_path
          ? @[snapshot(kind, "pinned"), snapshot(kind, "rail"), snapshot(kind, "floating")]
          : @[snapshot(kind, NULL)];
      for (int k = 0; k < warm; k++) one_round(win, kind, allow_selftest, snaps);
      BOOL ran_confirm_pass = NO;
      if (judge(win, kind, cases[ci].label, allow_selftest, snaps, stretch, limit, 1, confirm_long, out, is_both ? out_long : nil, &ran_confirm_pass)) {
        ok = NO;
      } else if (is_both && !ran_confirm_pass &&
                 judge(win, kind, cases[ci].label, allow_selftest, snaps, ZAN_LEAK_LONG_STRETCH, ZAN_LEAK_LONG_LIMIT_KB, 3, NO, out_long, nil, NULL)) {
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
