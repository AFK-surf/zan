#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_API_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_API_H_

#include "zan_invar_abi.h"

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
};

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
};

typedef struct {
  uint64_t epoch, generation, serial;
  uint32_t surface, slot;
} ZanRemoteLease;

typedef struct {
  int x, y, width, height;
  uint8_t shade;
} ZanRemoteRegion;

// The NSData view is valid only until the callback returns.
typedef int (*ZanRemotePacket)(void*, ZanRemoteLease, void* data, uint32_t flags);

// start() returns this level when the receipt functions are available.
// Keep the v1 prefix intact for shipped shells.
enum { ZAN_REMOTE_WITH_RECEIPTS = 2 };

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
} ZanRemoteApi;

#endif
