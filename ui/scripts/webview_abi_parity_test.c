// Mechanical C11 ABI layout & enum parity probe between Chromium overlay's
// `zan_drm_webview_api.h` and upstream `ui/deps/invar/packages/host/native/iv_webview.h`.
// Compiled twice (-DABI_UPSTREAM vs -DABI_MIRROR) and linked with -DABI_DRIVER.

#include <stddef.h>
#include <stdint.h>

typedef struct {
  const char *name;
  size_t value;
} AbiMetric;

#if defined(ABI_UPSTREAM) || defined(ABI_MIRROR)

#if defined(ABI_UPSTREAM)
#include "iv_webview.h"
#define ABI_FN upstream_abi_metrics
#else
#include "zan_drm_webview_api.h"
#define ABI_FN mirror_abi_metrics
#endif

// Compile-time C11 _Static_assert invariants checked in BOTH upstream and mirror TUs.
_Static_assert(IV_WEB_ABI_V1 == 1u, "IV_WEB_ABI_V1 must be 1u");
_Static_assert(sizeof(iv_web_view) == sizeof(uint64_t), "iv_web_view must be 64-bit");
_Static_assert(sizeof(iv_web_store) == sizeof(uint64_t), "iv_web_store must be 64-bit");
_Static_assert(sizeof(iv_web_request) == sizeof(uint64_t), "iv_web_request must be 64-bit");
_Static_assert(sizeof(iv_web_text) > 0, "iv_web_text must be non-empty");
_Static_assert(sizeof(iv_web_store_options) > 0, "iv_web_store_options must be non-empty");
_Static_assert(sizeof(iv_web_cookie) > 0, "iv_web_cookie must be non-empty");
_Static_assert(sizeof(iv_web_cookie_key) > 0, "iv_web_cookie_key must be non-empty");
_Static_assert(sizeof(iv_web_state) > 0, "iv_web_state must be non-empty");
_Static_assert(sizeof(iv_web_key) > 0, "iv_web_key must be non-empty");
_Static_assert(sizeof(iv_web_navigation) > 0, "iv_web_navigation must be non-empty");
_Static_assert(sizeof(iv_web_ask) > 0, "iv_web_ask must be non-empty");
_Static_assert(sizeof(iv_web_answer_values) > 0, "iv_web_answer_values must be non-empty");
_Static_assert(sizeof(iv_web_callbacks) > 0, "iv_web_callbacks must be non-empty");
_Static_assert(sizeof(iv_web_place) > 0, "iv_web_place must be non-empty");
_Static_assert(sizeof(iv_web_options) > 0, "iv_web_options must be non-empty");
_Static_assert(sizeof(iv_web_popup_request) > 0, "iv_web_popup_request must be non-empty");
_Static_assert(sizeof(iv_web_popup) > 0, "iv_web_popup must be non-empty");
_Static_assert(offsetof(iv_web_cookie, struct_size) == 0,
               "iv_web_cookie.struct_size must be at offset 0");
_Static_assert(offsetof(iv_web_cookie, partition_site) > offsetof(iv_web_cookie, path),
               "iv_web_cookie.partition_site must follow path");
_Static_assert(offsetof(iv_web_cookie, partition_cross_site_ancestor) >
                   offsetof(iv_web_cookie, partition_site),
               "iv_web_cookie.partition_cross_site_ancestor must follow partition_site");
_Static_assert(offsetof(iv_web_cookie_key, struct_size) == 0,
               "iv_web_cookie_key.struct_size must be at offset 0");
_Static_assert(offsetof(iv_web_cookie_key, partition_site) > offsetof(iv_web_cookie_key, path),
               "iv_web_cookie_key.partition_site must follow path");
_Static_assert(offsetof(iv_web_cookie_key, partition_cross_site_ancestor) >
                   offsetof(iv_web_cookie_key, partition_site),
               "iv_web_cookie_key.partition_cross_site_ancestor must follow partition_site");
_Static_assert(offsetof(iv_web_state, struct_size) == 0,
               "iv_web_state.struct_size must be at offset 0");
_Static_assert(offsetof(iv_web_callbacks, struct_size) == 0,
               "iv_web_callbacks.struct_size must be at offset 0");
_Static_assert(offsetof(iv_web_options, struct_size) == 0,
               "iv_web_options.struct_size must be at offset 0");

#define SZ(T) { "sizeof(" #T ")", sizeof(T) }
#define OFF(T, F) { "offsetof(" #T "," #F ")", offsetof(T, F) }
#define VAL(E) { "enum(" #E ")", (size_t)(E) }

const AbiMetric *ABI_FN(size_t *out_count) {
  static const AbiMetric metrics[] = {
      VAL(IV_WEB_ABI_V1),
      SZ(iv_web_view), SZ(iv_web_store), SZ(iv_web_request), SZ(iv_web_result),
      VAL(IV_WEB_OK), VAL(IV_WEB_INVALID), VAL(IV_WEB_WRONG_THREAD),
      VAL(IV_WEB_GONE), VAL(IV_WEB_UNAVAILABLE), VAL(IV_WEB_UNSUPPORTED),
      VAL(IV_WEB_FAILED),
      VAL(IV_WEB_CAN_SHOW), VAL(IV_WEB_CAN_KEEP), VAL(IV_WEB_CAN_MUTE),
      VAL(IV_WEB_CAN_HEAR), VAL(IV_WEB_CAN_ROUND), VAL(IV_WEB_CAN_ROUND_SOFT),
      VAL(IV_WEB_CAN_FULLSCREEN), VAL(IV_WEB_KEYS_BEFORE_PAGE),
      VAL(IV_WEB_KEYS_AFTER_PAGE), VAL(IV_WEB_CAN_POPUP),
      VAL(IV_WEB_SAME_SITE_UNSPECIFIED), VAL(IV_WEB_SAME_SITE_NONE),
      VAL(IV_WEB_SAME_SITE_LAX), VAL(IV_WEB_SAME_SITE_STRICT),
      VAL(IV_WEB_ERROR_NONE), VAL(IV_WEB_ERROR_LOAD),
      VAL(IV_WEB_ERROR_RENDERER_GONE), VAL(IV_WEB_ERROR_BROWSER_GONE),
      VAL(IV_WEB_ERROR_UNRESPONSIVE), VAL(IV_WEB_ERROR_CREATE),
      VAL(IV_WEB_ERROR_STORE_CLEARED),
      VAL(IV_WEB_CHANGED_URL), VAL(IV_WEB_CHANGED_TITLE),
      VAL(IV_WEB_CHANGED_ICON), VAL(IV_WEB_CHANGED_HISTORY),
      VAL(IV_WEB_CHANGED_LOADING), VAL(IV_WEB_CHANGED_ERROR),
      VAL(IV_WEB_CHANGED_FOCUS), VAL(IV_WEB_CHANGED_FULLSCREEN),
      VAL(IV_WEB_CHANGED_AUDIBLE),
      VAL(IV_WEB_KEY_BEFORE_PAGE), VAL(IV_WEB_KEY_AFTER_PAGE),
      VAL(IV_WEB_MOD_SHIFT), VAL(IV_WEB_MOD_CONTROL),
      VAL(IV_WEB_MOD_ALT), VAL(IV_WEB_MOD_COMMAND),
      VAL(IV_WEB_UI_CONTEXT_MENU), VAL(IV_WEB_UI_KEYS),
      VAL(IV_WEB_UI_DEVELOPER_TOOLS), VAL(IV_WEB_UI_AUTOFILL),
      VAL(IV_WEB_UI_STATUS), VAL(IV_WEB_UI_ERROR_PAGE), VAL(IV_WEB_UI_SWIPE),
      VAL(IV_WEB_ASK_ALERT), VAL(IV_WEB_ASK_CONFIRM), VAL(IV_WEB_ASK_PROMPT),
      VAL(IV_WEB_ASK_LEAVE_PAGE), VAL(IV_WEB_ASK_PERMISSION),
      VAL(IV_WEB_ASK_FILES), VAL(IV_WEB_ASK_LOGIN),
      VAL(IV_WEB_ASK_CERTIFICATE), VAL(IV_WEB_ASK_DOWNLOAD),
      VAL(IV_WEB_ASK_CONTEXT_MENU), VAL(IV_WEB_ASK_EXTERNAL),
      VAL(IV_WEB_PERMIT_CAMERA), VAL(IV_WEB_PERMIT_MICROPHONE),
      VAL(IV_WEB_PERMIT_LOCATION), VAL(IV_WEB_PERMIT_NOTIFICATIONS),
      VAL(IV_WEB_PERMIT_CLIPBOARD_READ), VAL(IV_WEB_PERMIT_SCREEN),
      VAL(IV_WEB_PERMIT_OTHER),
      VAL(IV_WEB_POPUP_NAME), VAL(IV_WEB_POPUP_POSITION), VAL(IV_WEB_POPUP_SIZE),

      // 1. iv_web_text
      SZ(iv_web_text),
      OFF(iv_web_text, utf8), OFF(iv_web_text, length),

      // 2. iv_web_store_options
      SZ(iv_web_store_options),
      OFF(iv_web_store_options, struct_size),
      OFF(iv_web_store_options, persistent),
      OFF(iv_web_store_options, name),

      // 3. iv_web_cookie
      SZ(iv_web_cookie),
      OFF(iv_web_cookie, struct_size),
      OFF(iv_web_cookie, host_only), OFF(iv_web_cookie, secure),
      OFF(iv_web_cookie, http_only), OFF(iv_web_cookie, same_site),
      OFF(iv_web_cookie, expires_unix),
      OFF(iv_web_cookie, name), OFF(iv_web_cookie, value),
      OFF(iv_web_cookie, domain), OFF(iv_web_cookie, path),
      OFF(iv_web_cookie, partition_site),
      OFF(iv_web_cookie, partition_cross_site_ancestor),

      // 4. iv_web_cookie_key
      SZ(iv_web_cookie_key),
      OFF(iv_web_cookie_key, struct_size),
      OFF(iv_web_cookie_key, name), OFF(iv_web_cookie_key, domain),
      OFF(iv_web_cookie_key, path),
      OFF(iv_web_cookie_key, partition_site),
      OFF(iv_web_cookie_key, partition_cross_site_ancestor),

      // 5. iv_web_state
      SZ(iv_web_state),
      OFF(iv_web_state, struct_size), OFF(iv_web_state, changed),
      OFF(iv_web_state, url), OFF(iv_web_state, title),
      OFF(iv_web_state, icon_url), OFF(iv_web_state, progress),
      OFF(iv_web_state, can_go_back), OFF(iv_web_state, can_go_forward),
      OFF(iv_web_state, loading), OFF(iv_web_state, error),
      OFF(iv_web_state, error_text), OFF(iv_web_state, focused),
      OFF(iv_web_state, fullscreen), OFF(iv_web_state, audible),

      // 6. iv_web_key
      SZ(iv_web_key),
      OFF(iv_web_key, struct_size), OFF(iv_web_key, phase),
      OFF(iv_web_key, key_code), OFF(iv_web_key, mods),
      OFF(iv_web_key, down), OFF(iv_web_key, repeat),
      OFF(iv_web_key, key),

      // 7. iv_web_navigation
      SZ(iv_web_navigation),
      OFF(iv_web_navigation, struct_size),
      OFF(iv_web_navigation, user_gesture),
      OFF(iv_web_navigation, redirect),
      OFF(iv_web_navigation, url),

      // 8. iv_web_ask
      SZ(iv_web_ask),
      OFF(iv_web_ask, struct_size), OFF(iv_web_ask, kind),
      OFF(iv_web_ask, id), OFF(iv_web_ask, origin),
      OFF(iv_web_ask, main_frame), OFF(iv_web_ask, user_gesture),
      OFF(iv_web_ask, permissions), OFF(iv_web_ask, multiple),
      OFF(iv_web_ask, folders), OFF(iv_web_ask, text),
      OFF(iv_web_ask, initial), OFF(iv_web_ask, url),
      OFF(iv_web_ask, suggested_name), OFF(iv_web_ask, mime),
      OFF(iv_web_ask, size), OFF(iv_web_ask, x), OFF(iv_web_ask, y),

      // 9. iv_web_answer_values
      SZ(iv_web_answer_values),
      OFF(iv_web_answer_values, struct_size),
      OFF(iv_web_answer_values, yes),
      OFF(iv_web_answer_values, permissions),
      OFF(iv_web_answer_values, text), OFF(iv_web_answer_values, user),
      OFF(iv_web_answer_values, password), OFF(iv_web_answer_values, paths),
      OFF(iv_web_answer_values, path_count),

      // 10. iv_web_callbacks
      SZ(iv_web_callbacks),
      OFF(iv_web_callbacks, struct_size), OFF(iv_web_callbacks, abi_version),
      OFF(iv_web_callbacks, context), OFF(iv_web_callbacks, state),
      OFF(iv_web_callbacks, opened), OFF(iv_web_callbacks, key),
      OFF(iv_web_callbacks, navigate), OFF(iv_web_callbacks, new_window),
      OFF(iv_web_callbacks, leave_focus), OFF(iv_web_callbacks, ask),
      OFF(iv_web_callbacks, ask_gone), OFF(iv_web_callbacks, popup),
      OFF(iv_web_callbacks, close_asked),

      // 11. iv_web_place
      SZ(iv_web_place),
      OFF(iv_web_place, struct_size), OFF(iv_web_place, scale_known),
      OFF(iv_web_place, x), OFF(iv_web_place, y),
      OFF(iv_web_place, width), OFF(iv_web_place, height),
      OFF(iv_web_place, scale), OFF(iv_web_place, radii),
      OFF(iv_web_place, clip_x), OFF(iv_web_place, clip_y),
      OFF(iv_web_place, clip_width), OFF(iv_web_place, clip_height),

      // 12. iv_web_options
      SZ(iv_web_options),
      OFF(iv_web_options, struct_size), OFF(iv_web_options, visible),
      OFF(iv_web_options, parent), OFF(iv_web_options, store),
      OFF(iv_web_options, place), OFF(iv_web_options, url),
      OFF(iv_web_options, cookies), OFF(iv_web_options, cookie_count),
      OFF(iv_web_options, muted), OFF(iv_web_options, background_playback),
      OFF(iv_web_options, background_rgba), OFF(iv_web_options, accept_drops),
      OFF(iv_web_options, soft_corners), OFF(iv_web_options, user_agent),
      OFF(iv_web_options, callbacks), OFF(iv_web_options, asks),
      OFF(iv_web_options, engine_ui),

      // 13. iv_web_popup_request
      SZ(iv_web_popup_request),
      OFF(iv_web_popup_request, struct_size),
      OFF(iv_web_popup_request, user_gesture),
      OFF(iv_web_popup_request, view), OFF(iv_web_popup_request, known),
      OFF(iv_web_popup_request, url), OFF(iv_web_popup_request, name),
      OFF(iv_web_popup_request, x), OFF(iv_web_popup_request, y),
      OFF(iv_web_popup_request, width), OFF(iv_web_popup_request, height),

      // 14. iv_web_popup
      SZ(iv_web_popup),
      OFF(iv_web_popup, struct_size), OFF(iv_web_popup, visible),
      OFF(iv_web_popup, parent), OFF(iv_web_popup, place),
      OFF(iv_web_popup, callbacks), OFF(iv_web_popup, asks),
      OFF(iv_web_popup, engine_ui), OFF(iv_web_popup, muted),
      OFF(iv_web_popup, background_playback), OFF(iv_web_popup, accept_drops),
      OFF(iv_web_popup, soft_corners), OFF(iv_web_popup, background_rgba),
  };
  *out_count = sizeof(metrics) / sizeof(metrics[0]);
  return metrics;
}

#elif defined(ABI_DRIVER)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const AbiMetric *upstream_abi_metrics(size_t *out_count);
extern const AbiMetric *mirror_abi_metrics(size_t *out_count);

int main(void) {
  size_t n_up = 0, n_mir = 0;
  const AbiMetric *up = upstream_abi_metrics(&n_up);
  const AbiMetric *mir = mirror_abi_metrics(&n_mir);
  if (n_up != n_mir || n_up == 0) {
    fprintf(stderr, "WEBVIEW_ABI_PARITY_FAIL: count mismatch up=%zu mir=%zu\n",
            n_up, n_mir);
    return 1;
  }
  for (size_t i = 0; i < n_up; ++i) {
    if (strcmp(up[i].name, mir[i].name) != 0 || up[i].value != mir[i].value) {
      fprintf(stderr,
              "WEBVIEW_ABI_PARITY_FAIL: [%zu] upstream(%s=%zu) != mirror(%s=%zu)\n",
              i, up[i].name, up[i].value, mir[i].name, mir[i].value);
      return 1;
    }
  }
  printf("WEBVIEW_ABI_PARITY_OK: %zu metrics (14 structs + all enums) match iv_webview.h\n",
         n_up);
  return 0;
}

#else
#error "Define ABI_UPSTREAM, ABI_MIRROR, or ABI_DRIVER"
#endif
