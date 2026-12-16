#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_API_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_API_H_

#include "zan_invar_abi.h"

typedef struct {
  uint64_t epoch, generation, serial;
  uint32_t surface, slot;
} ZanSidebarLease;

// The NSData view is valid only until the callback returns.
typedef int (*ZanSidebarPacket)(void*, ZanSidebarLease, void* data, uint32_t flags);

typedef struct {
  int (*start)(void*, void (*wake)(void*), ZanSidebarPacket, uint64_t);
  zan_invar_attach_fn attach;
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
  void (*retire)(ZanSidebarLease, int canceled);
} ZanSidebarApi;

#endif
