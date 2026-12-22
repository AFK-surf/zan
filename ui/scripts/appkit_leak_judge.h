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

typedef struct {
  double first[ZAN_LEAK_STRETCHES];
  double again[ZAN_LEAK_STRETCHES];
  double least;
  double least2;
  double median;
  double median2;
  double net;
  double net2;
  bool retried;
  bool over;
} ZanLeakJudgeResult;

typedef void (*ZanLeakMeasureFn)(void *ctx, int stretch, int measurement, double slopes[ZAN_LEAK_STRETCHES]);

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

static inline bool zan_leak_should_confirm_long(bool is_long, bool is_both,
                                                bool has_explicit_stretch,
                                                bool has_explicit_limit_kb) {
  return !is_long && !is_both && !has_explicit_stretch && !has_explicit_limit_kb;
}

// Measure three stretches, and three more when the first round fails its rule:
// - Standard mode (`require_median_and_net == false`): a round fails when `min(s) > limit`.
// - Long confirmation (`require_median_and_net == true`, after six consecutive short stretches exceeded the short
//   limit): a round clears only when BOTH `median(s) <= limit` AND `net(s) <= limit`, so a single reclamation drop
//   inside one 400-round stretch cannot mask a steady leak across the other two stretches.
static inline ZanLeakJudgeResult zan_leak_run_judge(ZanLeakMeasureFn measure_fn, void *ctx,
                                                    int stretch, double limit, int measurement,
                                                    bool require_median_and_net) {
  ZanLeakJudgeResult r;
  memset(&r, 0, sizeof(r));
  measure_fn(ctx, stretch, measurement, r.first);
  r.least = zan_leak_min3(r.first);
  r.median = zan_leak_median3(r.first);
  r.net = zan_leak_net3(r.first);
  bool over1 = require_median_and_net ? (r.median > limit || r.net > limit) : (r.least > limit);
  r.retried = over1;
  if (over1) {
    measure_fn(ctx, stretch, measurement + 1, r.again);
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

static inline void zan_leak_append_stretches_json(ZanLeakStrBuf *out, const ZanLeakJudgeResult *r,
                                                  bool include_confirm_stats) {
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
// appends any FAIL/NOTE line to `msg_out`, and returns true iff the surface fails.
static inline bool zan_leak_judge_surface(ZanLeakMeasureFn measure_fn, void *ctx,
                                          const char *surface_name, int stretch, double limit,
                                          int measurement, bool confirm_long, bool need_comma,
                                          ZanLeakStrBuf *json_out, ZanLeakStrBuf *msg_out) {
  ZanLeakJudgeResult r = zan_leak_run_judge(measure_fn, ctx, stretch, limit, measurement, false);
  bool over = r.over;
  bool ran_confirm = false;
  ZanLeakJudgeResult lc;
  memset(&lc, 0, sizeof(lc));
  if (r.over && confirm_long) {
    ran_confirm = true;
    lc = zan_leak_run_judge(measure_fn, ctx, ZAN_LEAK_LONG_STRETCH, (double)ZAN_LEAK_LONG_LIMIT_KB,
                            measurement + 2, true);
    over = lc.over;
    if (over) {
      zan_leak_format_confirm_fail(msg_out, surface_name, &lc, (double)ZAN_LEAK_LONG_LIMIT_KB);
    } else {
      double final_median = lc.retried ? lc.median2 : lc.median;
      double final_net = lc.retried ? lc.net2 : lc.net;
      zan_leak_buf_appendf(msg_out,
                           "NOTE: Leak gate: %s short stretches exceeded %.0f KB/round (%.1f %.1f %.1f, then %.1f %.1f %.1f), "
                           "cleared by long confirmation (median %.1f, net %.1f KB/round over %d-round stretches; limit %d)\n",
                           surface_name, limit,
                           r.first[0], r.first[1], r.first[2],
                           r.again[0], r.again[1], r.again[2],
                           final_median, final_net, ZAN_LEAK_LONG_STRETCH, ZAN_LEAK_LONG_LIMIT_KB);
    }
  } else if (over) {
    zan_leak_format_standard_fail(msg_out, surface_name, &r, limit);
  }
  zan_leak_buf_appendf(json_out, "%s\"%s\":{", need_comma ? "," : "", surface_name);
  zan_leak_append_stretches_json(json_out, &r, false);
  if (ran_confirm) {
    zan_leak_buf_appendf(json_out, ",\"long_confirm\":{\"stretch\":%d,\"limit_kb_per_round\":%d,",
                         ZAN_LEAK_LONG_STRETCH, ZAN_LEAK_LONG_LIMIT_KB);
    zan_leak_append_stretches_json(json_out, &lc, true);
    zan_leak_buf_appendf(json_out, ",\"over\":%s}", lc.over ? "true" : "false");
  }
  zan_leak_buf_appendf(json_out, ",\"over\":%s}", over ? "true" : "false");
  return over;
}

#endif  // ZAN_APPKIT_LEAK_JUDGE_H_
