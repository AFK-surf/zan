// Optional local diagnostic ingress. Plain C, independent of the UI-thread-only
// embed vtable. The recipient copies arguments before returning.
#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DIAG_ABI_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DIAG_ABI_H_
#include <stdint.h>

typedef struct ZanDiagFrame {
  char build_id[48];  // Native binary ID, ASCII hex. Never a module path.
  uint64_t rva;
} ZanDiagFrame;

typedef struct ZanDiagEvent {
  int64_t utc_ms;
  uint64_t sequence;
  int64_t duration_us;
  uint32_t kind;    // 1 browser, 2 GPU, 3 renderer.
  uint32_t phase;   // 2 replied, or 4 interrupted (child only, no duration).
  uint32_t action;  // Same closed enum as local frame records.
  uint32_t frame_count;
  ZanDiagFrame frames[32];
} ZanDiagEvent;

// Called on UI once after load. The Crashpad database directory is never
// serialized.
typedef void (*zan_diag_setup_fn)(const char* crash_dir_utf8,
                                  uint32_t capabilities);
// Called on the watchdog sequence. No Pion or UI code may run on this path.
typedef void (*zan_diag_event_fn)(const ZanDiagEvent* event);
// A separate symbol keeps the original event layout valid for older UI packages.
typedef void (*zan_diag_heartbeat_fn)(const ZanDiagEvent*, int64_t previous_ack_gap_us, int64_t previous_ack_utc_ms);
// A single numeric scene hint, safe to query from any thread.
typedef uint32_t (*zan_diag_action_fn)(void);

typedef struct {
  zan_diag_setup_fn setup;
  zan_diag_event_fn event;
  void (*mark)(uint32_t);
  zan_diag_action_fn action;
  zan_diag_heartbeat_fn heartbeat;
  zan_diag_event_fn child;
} ZanDiagApi;
#endif
