// Pure C/C++20 leak-gate judgment, long-confirmation policy, and JSON/message formatting shared by
// `ui/scripts/appkit_leak_gate.m` and `ui/scripts/appkit_leak_judge_test.cc`.
#ifndef ZAN_APPKIT_LEAK_JUDGE_H_
#define ZAN_APPKIT_LEAK_JUDGE_H_

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum {
  ZAN_LEAK_STRETCHES = 3,
  ZAN_LEAK_LONG_STRETCH = 400,
  ZAN_LEAK_LONG_LIMIT_KB = 3,
};

#define ZAN_LEAK_QUIESCE_SEC 0.05
#define ZAN_LEAK_CONFIRM_QUIESCE_SEC 2.0

typedef struct {
  double phys_kb;
  double internal_kb;
  double compressed_kb;
  double external_kb;
  double reusable_kb;
  double purgeable_pmap_kb;
  double malloc_in_use_kb;
  double malloc_alloc_kb;
} ZanLeakMemSnap;

typedef struct {
  bool valid;
  ZanLeakMemSnap start;
  ZanLeakMemSnap end;
} ZanLeakMemDiag;

typedef struct {
  double first[ZAN_LEAK_STRETCHES];
  double again[ZAN_LEAK_STRETCHES];
  ZanLeakMemDiag diag_first;
  ZanLeakMemDiag diag_again;
  double quiesce_sec;
  double least;
  double least2;
  double median;
  double median2;
  double net;
  double net2;
  bool retried;
  bool over;
} ZanLeakJudgeResult;

typedef void (*ZanLeakMeasureFn)(void *ctx, int stretch, int measurement, double quiesce_sec,
                                 double slopes[ZAN_LEAK_STRETCHES], ZanLeakMemDiag *diag_out);

typedef struct {
  char *data;
  size_t cap;
  size_t len;
  bool truncated;
} ZanLeakStrBuf;

static inline void zan_leak_buf_init(ZanLeakStrBuf *b, char *storage, size_t cap) {
  b->data = storage;
  b->cap = cap;
  b->len = 0;
  b->truncated = false;
  if (cap > 0) b->data[0] = '\0';
}

static inline void zan_leak_buf_appendf(ZanLeakStrBuf *b, const char *fmt, ...) {
  if (b->cap == 0 || b->len + 1 >= b->cap) {
    b->truncated = true;
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b->data + b->len, b->cap - b->len, fmt, ap);
  va_end(ap);
  if (n < 0) {
    b->truncated = true;
    return;
  }
  if ((size_t)n >= b->cap - b->len) {
    b->len = b->cap - 1;
    b->truncated = true;
    return;
  }
  b->len += (size_t)n;
}

static inline double zan_leak_min3(const double s[ZAN_LEAK_STRETCHES]) {
  double m = s[0];
  if (s[1] < m) m = s[1];
  if (s[2] < m) m = s[2];
  return m;
}

static inline double zan_leak_median3(const double s[ZAN_LEAK_STRETCHES]) {
  double a = s[0], b = s[1], c = s[2], t;
  if (a > b) { t = a; a = b; b = t; }
  if (b > c) { t = b; b = c; c = t; }
  if (a > b) { b = a; }
  return b;
}

static inline double zan_leak_net3(const double s[ZAN_LEAK_STRETCHES]) {
  return (s[0] + s[1] + s[2]) / (double)ZAN_LEAK_STRETCHES;
}

// Enable long confirmation whenever the short default form runs (both `mode 0` and `ZAN_LEAK_BOTH=1`),
// while leaving explicit ZAN_LEAK_LONG=1, ZAN_LEAK_STRETCH, and ZAN_LEAK_LIMIT_KB overrides unchanged.
static inline bool zan_leak_should_confirm_long(bool is_long, bool is_both,
                                                bool has_explicit_stretch,
                                                bool has_explicit_limit_kb) {
  (void)is_both;
  return !is_long && !has_explicit_stretch && !has_explicit_limit_kb;
}

// Measure three stretches, and three more when the first round fails its rule:
// - Standard mode (`require_median_and_net == false`): a round fails when `min(s) > limit`.
// - Long confirmation (`require_median_and_net == true`, after six consecutive short stretches exceeded the short
//   limit): uses symmetric `quiesce_sec` before stretch 1 and after every stretch, and clears only when BOTH
//   `median(s) <= limit` AND `net(s) <= limit`, so a single reclamation drop inside one 400-round stretch cannot
//   mask a steady leak across the other two stretches.
static inline ZanLeakJudgeResult zan_leak_run_judge(ZanLeakMeasureFn measure_fn, void *ctx,
                                                    int stretch, double limit, int measurement,
                                                    double quiesce_sec, bool require_median_and_net) {
  ZanLeakJudgeResult r;
  memset(&r, 0, sizeof(r));
  r.quiesce_sec = quiesce_sec;
  measure_fn(ctx, stretch, measurement, quiesce_sec, r.first, &r.diag_first);
  r.least = zan_leak_min3(r.first);
  r.median = zan_leak_median3(r.first);
  r.net = zan_leak_net3(r.first);
  bool over1 = require_median_and_net ? (r.median > limit || r.net > limit) : (r.least > limit);
  r.retried = over1;
  if (over1) {
    measure_fn(ctx, stretch, measurement + 1, quiesce_sec, r.again, &r.diag_again);
    r.least2 = zan_leak_min3(r.again);
    r.median2 = zan_leak_median3(r.again);
    r.net2 = zan_leak_net3(r.again);
  } else {
    r.least2 = r.least;
    r.median2 = r.median;
    r.net2 = r.net;
  }
  bool over2 = require_median_and_net ? (r.median2 > limit || r.net2 > limit) : (r.least2 > limit);
  r.over = over1 && over2;
  return r;
}

static inline void zan_leak_append_mem_diag_json(ZanLeakStrBuf *out, const ZanLeakMemDiag *d, int stretch) {
  if (!d->valid || stretch <= 0) return;
  double rounds = (double)(ZAN_LEAK_STRETCHES * stretch);
  zan_leak_buf_appendf(
      out,
      ",\"vm_kb_per_round\":{\"phys\":%.1f,\"internal\":%.1f,\"compressed\":%.1f,\"external\":%.1f,"
      "\"reusable\":%.1f,\"purgeable_pmap\":%.1f,\"malloc_in_use\":%.1f,\"malloc_alloc\":%.1f}"
      ",\"vm_end_kb\":{\"phys\":%.0f,\"internal\":%.0f,\"compressed\":%.0f,\"external\":%.0f,"
      "\"reusable\":%.0f,\"purgeable_pmap\":%.0f,\"malloc_in_use\":%.0f,\"malloc_alloc\":%.0f}",
      (d->end.phys_kb - d->start.phys_kb) / rounds,
      (d->end.internal_kb - d->start.internal_kb) / rounds,
      (d->end.compressed_kb - d->start.compressed_kb) / rounds,
      (d->end.external_kb - d->start.external_kb) / rounds,
      (d->end.reusable_kb - d->start.reusable_kb) / rounds,
      (d->end.purgeable_pmap_kb - d->start.purgeable_pmap_kb) / rounds,
      (d->end.malloc_in_use_kb - d->start.malloc_in_use_kb) / rounds,
      (d->end.malloc_alloc_kb - d->start.malloc_alloc_kb) / rounds,
      d->end.phys_kb, d->end.internal_kb, d->end.compressed_kb, d->end.external_kb,
      d->end.reusable_kb, d->end.purgeable_pmap_kb, d->end.malloc_in_use_kb, d->end.malloc_alloc_kb);
}

static inline void zan_leak_append_stretches_json(ZanLeakStrBuf *out, const ZanLeakJudgeResult *r,
                                                  int stretch, bool include_confirm_stats) {
  zan_leak_buf_appendf(out, "\"kb_per_round\":%.1f", r->least);
  if (include_confirm_stats) {
    double final_median = r->retried ? r->median2 : r->median;
    double final_net = r->retried ? r->net2 : r->net;
    zan_leak_buf_appendf(out, ",\"median_kb_per_round\":%.1f,\"net_kb_per_round\":%.1f", final_median, final_net);
  }
  zan_leak_buf_appendf(out, ",\"stretches\":[%.1f,%.1f,%.1f]", r->first[0], r->first[1], r->first[2]);
  if (r->retried) {
    zan_leak_buf_appendf(out, ",\"again\":[%.1f,%.1f,%.1f]", r->again[0], r->again[1], r->again[2]);
  }
  zan_leak_buf_appendf(out, ",\"quiesce_sec\":%.2f", r->quiesce_sec);
  zan_leak_append_mem_diag_json(out, r->retried ? &r->diag_again : &r->diag_first, stretch);
}

static inline void zan_leak_format_standard_fail(ZanLeakStrBuf *msg, const char *surface_name,
                                                 const ZanLeakJudgeResult *r, double limit) {
  double least = r->least < r->least2 ? r->least : r->least2;
  zan_leak_buf_appendf(msg,
                       "FAIL: Leak gate: %s keeps at least %.1f KB a round once attached and detached, in every stretch "
                       "(%.1f %.1f %.1f, then %.1f %.1f %.1f; limit %.0f)\n",
                       surface_name, least,
                       r->first[0], r->first[1], r->first[2],
                       r->again[0], r->again[1], r->again[2], limit);
}

static inline void zan_leak_format_confirm_fail(ZanLeakStrBuf *msg, const char *surface_name,
                                                const ZanLeakJudgeResult *lc, double limit) {
  double worst1 = lc->median > lc->net ? lc->median : lc->net;
  double worst2 = lc->median2 > lc->net2 ? lc->median2 : lc->net2;
  double confirmed_kb = worst1 < worst2 ? worst1 : worst2;
  zan_leak_buf_appendf(msg,
                       "FAIL: Leak gate: %s keeps at least %.1f KB a round (median %.1f/%.1f, net %.1f/%.1f) "
                       "in long confirmation (%.1f %.1f %.1f, then %.1f %.1f %.1f; limit %.0f)\n",
                       surface_name, confirmed_kb,
                       lc->median, lc->median2, lc->net, lc->net2,
                       lc->first[0], lc->first[1], lc->first[2],
                       lc->again[0], lc->again[1], lc->again[2], limit);
}

// Judge one surface on a warmed window. Appends `"<surface>":{...}` to `json_out` (preceded by `,` if `need_comma`),
// appends any FAIL/NOTE line to `msg_out`, and returns true iff the surface fails. When `confirm_long` ran and cleared
// the surface, `*ran_confirm_pass_out` (if non-null) is set to true and the confirmed long result is also appended to
// `long_json_out` (if non-null, preceded by `,` if `long_need_comma`) so `ZAN_LEAK_BOTH=1` emits both JSON lines
// without measuring 3x400 rounds twice.
static inline bool zan_leak_judge_surface(ZanLeakMeasureFn measure_fn, void *ctx,
                                          const char *surface_name, int stretch, double limit,
                                          int measurement, bool confirm_long, bool need_comma,
                                          ZanLeakStrBuf *json_out, ZanLeakStrBuf *msg_out,
                                          bool long_need_comma, ZanLeakStrBuf *long_json_out,
                                          bool *ran_confirm_pass_out) {
  if (ran_confirm_pass_out) *ran_confirm_pass_out = false;
  ZanLeakJudgeResult r = zan_leak_run_judge(measure_fn, ctx, stretch, limit, measurement,
                                            ZAN_LEAK_QUIESCE_SEC, false);
  bool over = r.over;
  bool ran_confirm = false;
  ZanLeakJudgeResult lc;
  memset(&lc, 0, sizeof(lc));
  if (r.over && confirm_long) {
    ran_confirm = true;
    lc = zan_leak_run_judge(measure_fn, ctx, ZAN_LEAK_LONG_STRETCH, (double)ZAN_LEAK_LONG_LIMIT_KB,
                            measurement + 2, ZAN_LEAK_CONFIRM_QUIESCE_SEC, true);
    over = lc.over;
    if (over) {
      zan_leak_format_confirm_fail(msg_out, surface_name, &lc, (double)ZAN_LEAK_LONG_LIMIT_KB);
    } else {
      if (ran_confirm_pass_out) *ran_confirm_pass_out = true;
      double final_median = lc.retried ? lc.median2 : lc.median;
      double final_net = lc.retried ? lc.net2 : lc.net;
      zan_leak_buf_appendf(msg_out,
                           "NOTE: Leak gate: %s short stretches exceeded %.0f KB/round (%.1f %.1f %.1f, then %.1f %.1f %.1f), "
                           "cleared by long confirmation (median %.1f, net %.1f KB/round over %d-round stretches, quiesce %.2fs; limit %d)\n",
                           surface_name, limit,
                           r.first[0], r.first[1], r.first[2],
                           r.again[0], r.again[1], r.again[2],
                           final_median, final_net, ZAN_LEAK_LONG_STRETCH, lc.quiesce_sec, ZAN_LEAK_LONG_LIMIT_KB);
    }
  } else if (over) {
    zan_leak_format_standard_fail(msg_out, surface_name, &r, limit);
  }
  zan_leak_buf_appendf(json_out, "%s\"%s\":{", need_comma ? "," : "", surface_name);
  zan_leak_append_stretches_json(json_out, &r, stretch, false);
  if (ran_confirm) {
    zan_leak_buf_appendf(json_out, ",\"long_confirm\":{\"stretch\":%d,\"limit_kb_per_round\":%d,",
                         ZAN_LEAK_LONG_STRETCH, ZAN_LEAK_LONG_LIMIT_KB);
    zan_leak_append_stretches_json(json_out, &lc, ZAN_LEAK_LONG_STRETCH, true);
    zan_leak_buf_appendf(json_out, ",\"over\":%s}", lc.over ? "true" : "false");
    if (long_json_out && !over) {
      zan_leak_buf_appendf(long_json_out, "%s\"%s\":{", long_need_comma ? "," : "", surface_name);
      zan_leak_append_stretches_json(long_json_out, &lc, ZAN_LEAK_LONG_STRETCH, true);
      zan_leak_buf_appendf(long_json_out, ",\"over\":false}");
    }
  }
  zan_leak_buf_appendf(json_out, ",\"over\":%s}", over ? "true" : "false");
  return over;
}

#endif  // ZAN_APPKIT_LEAK_JUDGE_H_
