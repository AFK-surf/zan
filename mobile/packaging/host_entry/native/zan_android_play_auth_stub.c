#include <stdint.h>
#include <string.h>

int32_t zan_play_auth_start(
    int32_t request_id, const char *scopes_ptr, int64_t scopes_len, char *err_buf, int32_t err_cap) {
  (void)request_id; (void)scopes_ptr; (void)scopes_len;
  const char *msg = "android_play_auth_unsupported";
  size_t len = strlen(msg);
  if (!err_buf || err_cap <= 0) return (int32_t)len;
  size_t n = len < (size_t)(err_cap - 1) ? len : (size_t)(err_cap - 1);
  if (n > 0) memcpy(err_buf, msg, n);
  err_buf[n] = '\0';
  return (int32_t)n;
}

void zan_play_auth_cancel(void) {}
void zan_play_auth_shutdown(void) {}
void zan_play_auth_reset(void) {}
int32_t zan_play_auth_wait_next(int32_t *r, int32_t *k) { if (r) *r = 0; if (k) *k = 0; return 0; }
int32_t zan_play_auth_read_field(int32_t f, char *b, int32_t c) { (void)f; if (b && c > 0) b[0] = '\0'; return 0; }
void zan_play_auth_release_current(void) {}
