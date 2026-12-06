#ifndef ZAN_ENGINE_H_
#define ZAN_ENGINE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#if defined(ZAN_ENGINE_IMPLEMENTATION)
#define ZAN_API __declspec(dllexport)
#else
#define ZAN_API __declspec(dllimport)
#endif
#else
#define ZAN_API __attribute__((visibility("default")))
#endif

#define ZAN_ENGINE_ABI_VERSION 1

typedef struct ZanEngine ZanEngine;
typedef struct ZanProfile ZanProfile;
typedef struct ZanBrowser ZanBrowser;

typedef int64_t ZanTabId;

typedef struct ZanRect {
  int32_t x;
  int32_t y;
  int32_t width;
  int32_t height;
} ZanRect;

typedef struct ZanExtensionActionInfo {
  const char* id;
  const char* title;
  const char* badge_text;
  const uint8_t* icon_png;
  size_t icon_png_len;
  bool enabled;
} ZanExtensionActionInfo;

typedef struct ZanCallbacks {
  void* user_data;
  void (*on_tab_updated)(void* user_data,
                         ZanTabId tab_id,
                         const char* url,
                         const char* title,
                         bool is_loading);
  void (*on_tab_activated)(void* user_data, ZanTabId tab_id);
  void (*on_tab_closed)(void* user_data, ZanTabId tab_id);
  void (*on_extensions_changed)(void* user_data);
  bool (*get_extension_anchor_rect)(void* user_data,
                                    const char* extension_id,
                                    ZanRect* out_screen_rect);
} ZanCallbacks;

typedef struct ZanInitConfig {
  uint32_t abi_version;
  const char* user_data_dir;
  const char* locale;
  ZanCallbacks callbacks;
} ZanInitConfig;

ZAN_API ZanEngine* zan_engine_create(const ZanInitConfig* config);
ZAN_API void zan_engine_destroy(ZanEngine* engine);

ZAN_API ZanProfile* zan_profile_default(ZanEngine* engine);
ZAN_API ZanBrowser* zan_browser_create(ZanProfile* profile, void* native_parent_window);
ZAN_API void zan_browser_destroy(ZanBrowser* browser);

ZAN_API ZanTabId zan_tab_create(ZanBrowser* browser, const char* url, bool activate);
ZAN_API void zan_tab_close(ZanBrowser* browser, ZanTabId tab_id);
ZAN_API void zan_tab_activate(ZanBrowser* browser, ZanTabId tab_id);
ZAN_API void zan_tab_navigate(ZanBrowser* browser, ZanTabId tab_id, const char* url);

ZAN_API void zan_tab_set_bounds(ZanBrowser* browser, ZanTabId tab_id, ZanRect bounds, bool visible);

ZAN_API size_t zan_extension_list_count(ZanBrowser* browser);
ZAN_API bool zan_extension_list_get(ZanBrowser* browser,
                                    size_t index,
                                    ZanExtensionActionInfo* out_info);
ZAN_API bool zan_extension_trigger_action(ZanBrowser* browser,
                                          const char* extension_id,
                                          ZanRect anchor_screen_rect);

#ifdef __cplusplus
}
#endif

#endif
