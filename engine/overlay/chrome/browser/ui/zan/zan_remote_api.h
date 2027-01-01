#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_API_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_API_H_

#include <math.h>

#include "zan_diag_abi.h"
#include "zan_invar_abi.h"
#include "zan_drm_webview_api.h"

enum {
  ZAN_REMOTE_SIDEBAR = 1u << 0,
  ZAN_REMOTE_OVERLAY = 1u << 1,
  ZAN_REMOTE_NTP = 1u << 2,
  ZAN_REMOTE_TOAST = 1u << 3,
  ZAN_REMOTE_DRAG_CARD = 1u << 4,
  ZAN_REMOTE_PEEK_RAIL = 1u << 5,
  ZAN_REMOTE_CONTEXT_MENU = 1u << 6,
  ZAN_REMOTE_LITTLE_ZAN = 1u << 7,
  ZAN_REMOTE_TOP_TOOLBAR = 1u << 8,
  ZAN_REMOTE_SPLIT_HEADER = 1u << 9,
  ZAN_REMOTE_SPACE_TIP = 1u << 10,
  ZAN_REMOTE_DOWNLOAD_FLIGHT = 1u << 11,
  ZAN_REMOTE_PERMISSION_PROMPT = 1u << 12,
  ZAN_REMOTE_LIVE_PAGES = 1u << 13,
};

// Not a surface: the host's GPU service drives `zan_gpu_v2` and returns each
// frame's device report through `report`. The UI may then run custom
// shaders, layer renders, meshes and 3D passes on the device. Both
// libraries of one bundle are built from one revision, so a UI library that
// answers ZAN_REMOTE_WITH_REPORTS is paired with a device that grants them.
// Defined as a macro rather than an enum constant for strict ISO C11 `-pedantic`.
#define ZAN_REMOTE_DEVICE_REPORTS (1u << 31)

static const struct {
  const char* name;
  uint32_t bit;
} kZanRemoteKinds[] = {
    {"sidebar", ZAN_REMOTE_SIDEBAR},
    {"overlay", ZAN_REMOTE_OVERLAY},
    {"ntp", ZAN_REMOTE_NTP},
    {"toast", ZAN_REMOTE_TOAST},
    {"drag_card", ZAN_REMOTE_DRAG_CARD},
    {"peek_rail", ZAN_REMOTE_PEEK_RAIL},
    {"context_menu", ZAN_REMOTE_CONTEXT_MENU},
    {"little_zan_bar", ZAN_REMOTE_LITTLE_ZAN},
    {"top_toolbar", ZAN_REMOTE_TOP_TOOLBAR},
    {"split_header", ZAN_REMOTE_SPLIT_HEADER},
    {"space_tip", ZAN_REMOTE_SPACE_TIP},
    {"download_flight", ZAN_REMOTE_DOWNLOAD_FLIGHT},
    {"permission_prompt", ZAN_REMOTE_PERMISSION_PROMPT},
    {"live_pages_rail", ZAN_REMOTE_LIVE_PAGES},
};

typedef struct {
  uint64_t epoch, generation, serial;
  uint32_t surface, slot;
} ZanRemoteLease;

typedef struct {
  int x, y, width, height;
  uint8_t shade;
} ZanRemoteRegion;

// Match iv_layout_extent for both full and cropped textures. Rounding the
// float product of size and scale can lose the last pixel (700 DIP at 1.08f).
static inline int ZanRemotePixelExtent(double origin, double size, double scale) {
  return (int)(ceil((origin + size) * scale) - floor(origin * scale));
}

// The NSData view is valid only until the callback returns.
typedef int (*ZanRemotePacket)(void*, ZanRemoteLease, void* data, uint32_t flags);

// start() reports which capabilities and appended fields are present.
enum {
  ZAN_REMOTE_WITH_RECEIPTS = 2,
  ZAN_REMOTE_WITH_DIAGNOSTICS = 3,
  ZAN_REMOTE_WITH_LAZY_BOOST_CSS = 4,
  ZAN_REMOTE_WITH_OMNIBOX_DELTA = 5,
  ZAN_REMOTE_WITH_SPLIT_HEADER = 6,
  ZAN_REMOTE_WITH_REPORTS = 7,
  ZAN_REMOTE_WITH_PAUSED = 8,
  ZAN_REMOTE_WITH_SPACE_TIP = 9,
  ZAN_REMOTE_WITH_CAPABILITIES = 10,
  ZAN_REMOTE_WITH_WEBVIEW = 11,
};

typedef struct {
  int (*start)(void*, void (*wake)(void*), ZanRemotePacket, uint64_t, uint32_t kinds);
  zan_invar_attach_fn attach;
  zan_invar_attach_ex_fn attach_ex;
  zan_invar_native_view_fn view;
  zan_invar_push_snapshot_fn snapshot;
  zan_invar_invoke_reply_fn reply;
  zan_invar_set_insets_fn insets;
  zan_invar_put_site_icon_fn icon;
  zan_invar_detach_fn detach;
  int (*resize)(int, double, double, double);
  int (*tick)(double);
  int (*restart)(uint64_t);
  void (*invalidate)(int);
  void (*retire)(ZanRemoteLease, int canceled);
  ZanRemoteRegion (*region)(int);
  int (*resize_region)(int, double, double, double, ZanRemoteRegion);
  uint64_t (*request)(int);
  void (*cancel)(int, uint64_t);
  uint64_t (*presented)(ZanRemoteLease);
  ZanDiagApi diagnostics;  // Only at level >= ZAN_REMOTE_WITH_DIAGNOSTICS.
  // Only at level ZAN_REMOTE_WITH_REPORTS: a device report (at most 8192
  // bytes), in the order the device gave them. Main thread, never from a
  // packet callback.
  void (*report)(const uint8_t* bytes, size_t length);
  // Only at level >= ZAN_REMOTE_WITH_PAUSED: pause/resume per-surface ticking
  // and starvation tracking while a surface is parked, rebinding, or busy.
  void (*set_paused)(int id, int paused);
  // Only at level >= ZAN_REMOTE_WITH_CAPABILITIES: forward UI `ZAN_INVAR_CAP_*`.
  zan_invar_capabilities_fn capabilities;
  // Only at level >= ZAN_REMOTE_WITH_WEBVIEW: lazily initialized standalone
  // WKWebView ABI v1 function table (NULL if initialization fails).
  const ZanWebViewApi* (*webview_api)(void);
} ZanRemoteApi;

#endif
