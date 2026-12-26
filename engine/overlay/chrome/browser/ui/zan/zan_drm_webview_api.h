#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_API_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_API_H_

// Pure C11/ObjC/C++20-compatible ABI header for Invar's standalone C web view
// (`iv_webview.h` ABI v1, matching AFK-surf/invar@e860338298aa7c548729957d3947a5d98fff9706
// `packages/host/native/iv_webview.h`) and Zan's `ZanWebViewApi` function table.
//
// Intentional pinned C ABI v1 contract header:
// Keeping this self-contained contract header under chrome/browser/ui/zan/ avoids
// coupling every routine Invar pin bump into Chromium overlay GN rebuilds. Layout
// and enum parity against upstream `ui/deps/invar/packages/host/native/iv_webview.h`
// is mechanically enforced by `ui/scripts/webview_abi_parity_test.c` (227 dual-TU
// sizeof/offsetof/enum checks + compile-time _Static_assert checks); update this
// header only when `iv_webview.h` bumps or extends its C ABI.
//
// Include order: when both headers are included in one TU, #include "iv_webview.h"
// MUST precede #include "zan_drm_webview_api.h" so `#ifndef IV_WEBVIEW_H` is skipped.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef IV_WEBVIEW_H

#define IV_WEB_ABI_V1 1u

typedef uint64_t iv_web_view;
typedef uint64_t iv_web_store;
typedef uint64_t iv_web_request;

typedef enum {
  IV_WEB_OK = 0, IV_WEB_INVALID = 1, IV_WEB_WRONG_THREAD = 2, IV_WEB_GONE = 3,
  IV_WEB_UNAVAILABLE = 4, IV_WEB_UNSUPPORTED = 5, IV_WEB_FAILED = 6,
} iv_web_result;

typedef struct { const char *utf8; size_t length; } iv_web_text;

enum {
  IV_WEB_CAN_SHOW = 1u << 0, IV_WEB_CAN_KEEP = 1u << 1, IV_WEB_CAN_MUTE = 1u << 2,
  IV_WEB_CAN_HEAR = 1u << 3, IV_WEB_CAN_ROUND = 1u << 4, IV_WEB_CAN_ROUND_SOFT = 1u << 5,
  IV_WEB_CAN_FULLSCREEN = 1u << 6, IV_WEB_KEYS_BEFORE_PAGE = 1u << 7,
  IV_WEB_KEYS_AFTER_PAGE = 1u << 8, IV_WEB_CAN_POPUP = 1u << 9,
};

typedef struct {
  uint32_t struct_size;
  int32_t persistent;
  iv_web_text name;
} iv_web_store_options;

enum {
  IV_WEB_SAME_SITE_UNSPECIFIED = 0, IV_WEB_SAME_SITE_NONE = 1,
  IV_WEB_SAME_SITE_LAX = 2, IV_WEB_SAME_SITE_STRICT = 3,
};

typedef struct {
  uint32_t struct_size;
  int32_t host_only, secure, http_only, same_site;
  double expires_unix;
  iv_web_text name, value, domain, path;
  iv_web_text partition_site;
  int32_t partition_cross_site_ancestor;
} iv_web_cookie;

typedef void (*iv_web_done_fn)(void *context, iv_web_request request, iv_web_result result);
typedef void (*iv_web_cookies_fn)(void *context, iv_web_request request, iv_web_result result,
                                  const iv_web_cookie *cookies, size_t count);

typedef struct {
  uint32_t struct_size;
  iv_web_text name, domain, path;
  iv_web_text partition_site;
  int32_t partition_cross_site_ancestor;
} iv_web_cookie_key;

enum {
  IV_WEB_ERROR_NONE = 0, IV_WEB_ERROR_LOAD = 1, IV_WEB_ERROR_RENDERER_GONE = 2,
  IV_WEB_ERROR_BROWSER_GONE = 3, IV_WEB_ERROR_UNRESPONSIVE = 4,
  IV_WEB_ERROR_CREATE = 5, IV_WEB_ERROR_STORE_CLEARED = 6,
};

enum {
  IV_WEB_CHANGED_URL = 1u << 0, IV_WEB_CHANGED_TITLE = 1u << 1, IV_WEB_CHANGED_ICON = 1u << 2,
  IV_WEB_CHANGED_HISTORY = 1u << 3, IV_WEB_CHANGED_LOADING = 1u << 4,
  IV_WEB_CHANGED_ERROR = 1u << 5, IV_WEB_CHANGED_FOCUS = 1u << 6,
  IV_WEB_CHANGED_FULLSCREEN = 1u << 7, IV_WEB_CHANGED_AUDIBLE = 1u << 8,
};

typedef struct {
  uint32_t struct_size;
  uint32_t changed;
  iv_web_text url;
  iv_web_text title, icon_url;
  double progress;
  int32_t can_go_back, can_go_forward, loading;
  int32_t error;
  iv_web_text error_text;
  int32_t focused, fullscreen, audible;
} iv_web_state;

enum { IV_WEB_KEY_BEFORE_PAGE = 0, IV_WEB_KEY_AFTER_PAGE = 1 };
enum { IV_WEB_MOD_SHIFT = 1, IV_WEB_MOD_CONTROL = 2, IV_WEB_MOD_ALT = 4, IV_WEB_MOD_COMMAND = 8 };

typedef struct {
  uint32_t struct_size;
  int32_t phase;
  uint32_t key_code;
  uint32_t mods;
  int32_t down, repeat;
  iv_web_text key;
} iv_web_key;

typedef struct {
  uint32_t struct_size;
  int32_t user_gesture, redirect;
  iv_web_text url;
} iv_web_navigation;

enum {
  IV_WEB_UI_CONTEXT_MENU = 1u << 0, IV_WEB_UI_KEYS = 1u << 1,
  IV_WEB_UI_DEVELOPER_TOOLS = 1u << 2, IV_WEB_UI_AUTOFILL = 1u << 3,
  IV_WEB_UI_STATUS = 1u << 4, IV_WEB_UI_ERROR_PAGE = 1u << 5, IV_WEB_UI_SWIPE = 1u << 6,
};

enum {
  IV_WEB_ASK_ALERT = 1u << 0, IV_WEB_ASK_CONFIRM = 1u << 1, IV_WEB_ASK_PROMPT = 1u << 2,
  IV_WEB_ASK_LEAVE_PAGE = 1u << 3, IV_WEB_ASK_PERMISSION = 1u << 4,
  IV_WEB_ASK_FILES = 1u << 5, IV_WEB_ASK_LOGIN = 1u << 6, IV_WEB_ASK_CERTIFICATE = 1u << 7,
  IV_WEB_ASK_DOWNLOAD = 1u << 8, IV_WEB_ASK_CONTEXT_MENU = 1u << 9,
  IV_WEB_ASK_EXTERNAL = 1u << 10,
};

enum {
  IV_WEB_PERMIT_CAMERA = 1u << 0, IV_WEB_PERMIT_MICROPHONE = 1u << 1,
  IV_WEB_PERMIT_LOCATION = 1u << 2, IV_WEB_PERMIT_NOTIFICATIONS = 1u << 3,
  IV_WEB_PERMIT_CLIPBOARD_READ = 1u << 4, IV_WEB_PERMIT_SCREEN = 1u << 5,
  IV_WEB_PERMIT_OTHER = 1u << 30,
};

typedef struct {
  uint32_t struct_size;
  uint32_t kind;
  uint64_t id;
  iv_web_text origin;
  int32_t main_frame, user_gesture;
  uint32_t permissions;
  int32_t multiple, folders;
  iv_web_text text, initial, url, suggested_name, mime;
  int64_t size;
  double x, y;
} iv_web_ask;

typedef struct {
  uint32_t struct_size;
  int32_t yes;
  uint32_t permissions;
  iv_web_text text, user, password;
  const iv_web_text *paths;
  size_t path_count;
} iv_web_answer_values;

struct iv_web_popup_request;
struct iv_web_popup;

typedef struct {
  uint32_t struct_size, abi_version;
  void *context;
  void (*state)(void *context, iv_web_view view, const iv_web_state *state);
  void (*opened)(void *context, iv_web_view view, int32_t error, iv_web_text why);
  int32_t (*key)(void *context, iv_web_view view, const iv_web_key *key);
  int32_t (*navigate)(void *context, iv_web_view view, const iv_web_navigation *navigation);
  void (*new_window)(void *context, iv_web_view view, const iv_web_navigation *navigation);
  void (*leave_focus)(void *context, iv_web_view view, int32_t direction);
  void (*ask)(void *context, iv_web_view view, const iv_web_ask *ask);
  void (*ask_gone)(void *context, iv_web_view view, uint64_t id);
  int32_t (*popup)(void *context, iv_web_view opener,
                   const struct iv_web_popup_request *request, struct iv_web_popup *popup);
  void (*close_asked)(void *context, iv_web_view view);
} iv_web_callbacks;

typedef struct {
  uint32_t struct_size;
  uint32_t scale_known;
  double x, y, width, height;
  double scale;
  double radii[4];
  double clip_x, clip_y, clip_width, clip_height;
} iv_web_place;

typedef struct {
  uint32_t struct_size;
  int32_t visible;
  void *parent;
  iv_web_store store;
  const iv_web_place *place;
  iv_web_text url;
  const iv_web_cookie *cookies;
  size_t cookie_count;
  int32_t muted, background_playback;
  uint32_t background_rgba;
  int32_t accept_drops, soft_corners;
  iv_web_text user_agent;
  const iv_web_callbacks *callbacks;
  uint32_t asks, engine_ui;
} iv_web_options;

enum { IV_WEB_POPUP_NAME = 1u << 0, IV_WEB_POPUP_POSITION = 1u << 1, IV_WEB_POPUP_SIZE = 1u << 2 };

typedef struct iv_web_popup_request {
  uint32_t struct_size;
  int32_t user_gesture;
  iv_web_view view;
  uint32_t known;
  iv_web_text url, name;
  double x, y, width, height;
} iv_web_popup_request;

typedef struct iv_web_popup {
  uint32_t struct_size;
  int32_t visible;
  void *parent;
  iv_web_place *place;
  const iv_web_callbacks *callbacks;
  uint32_t asks, engine_ui;
  int32_t muted, background_playback, accept_drops, soft_corners;
  uint32_t background_rgba;
} iv_web_popup;

#endif /* IV_WEBVIEW_H */

#define ZAN_WEBVIEW_API_V1 1u

typedef struct ZanWebViewApi {
  uint32_t struct_size;
  uint32_t abi_version;
  uint32_t (*capabilities)(void);
  uint32_t (*ask_kinds)(void);
  iv_web_result (*store_open)(const iv_web_store_options *options, iv_web_store *out);
  iv_web_result (*store_close)(iv_web_store store);
  iv_web_result (*cookies_for_url)(iv_web_store store, iv_web_text url, iv_web_cookies_fn done,
                                   void *context, iv_web_request *out);
  iv_web_result (*cookies_set)(iv_web_store store, const iv_web_cookie *cookies, size_t count,
                               iv_web_done_fn done, void *context, iv_web_request *out);
  iv_web_result (*cookies_delete)(iv_web_store store, const iv_web_cookie_key *keys, size_t count,
                                  iv_web_done_fn done, void *context, iv_web_request *out);
  iv_web_result (*store_clear)(iv_web_store store, iv_web_done_fn done,
                               void *context, iv_web_request *out);
  iv_web_result (*cancel)(iv_web_request request);
  iv_web_result (*create)(const iv_web_options *options, iv_web_view *out);
  iv_web_result (*destroy)(iv_web_view view);
  iv_web_result (*set_place)(iv_web_view view, const iv_web_place *place);
  iv_web_result (*set_visible)(iv_web_view view, int32_t visible);
  iv_web_result (*set_parent)(iv_web_view view, void *parent, const iv_web_place *place);
  iv_web_result (*set_order)(iv_web_view view, void *sibling, int32_t above);
  void *(*native_view)(iv_web_view view);
  iv_web_result (*parent_moved)(void *parent);
  iv_web_result (*load)(iv_web_view view, iv_web_text url);
  iv_web_result (*go)(iv_web_view view, int32_t step);
  iv_web_result (*reload)(iv_web_view view, int32_t past_cache);
  iv_web_result (*stop)(iv_web_view view);
  iv_web_result (*set_zoom)(iv_web_view view, double zoom);
  iv_web_result (*set_muted)(iv_web_view view, int32_t muted);
  iv_web_result (*set_background_playback)(iv_web_view view, int32_t on);
  iv_web_result (*focus)(iv_web_view view);
  iv_web_result (*exit_fullscreen)(iv_web_view view);
  iv_web_result (*answer)(iv_web_view view, uint64_t id, const iv_web_answer_values *answer);
} ZanWebViewApi;

// Steps across an `iv_web_cookie` array by `base->struct_size` per `iv_webview.h`
// forward-compatibility without pointer arithmetic (`-Wunsafe-buffer-usage`).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((unused))
#endif
static inline const iv_web_cookie *zan_wv_cookie_at(const iv_web_cookie *base, size_t index) {
  if (!base) return NULL;
  if (index == 0) return base;
  size_t step = base->struct_size ? (size_t)base->struct_size : sizeof(iv_web_cookie);
  if (step < sizeof(iv_web_cookie) || index > (SIZE_MAX / step)) return NULL;
  return (const iv_web_cookie *)((uintptr_t)base + index * step);
}

#ifdef __cplusplus
}
#endif

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_API_H_
