// Exercise callbacks which require Invar to close a surface during its own frame.
#include "../native/zan_remote.m"
#include <assert.h>

static int calls;
static void host(void *ctx, uint64_t req, const char *method, uint32_t n, const char *params, uint32_t len) {
  assert(!in_tick);
  ++calls;
  if (calls == 1) {
    assert(ctx == (void *)11 && req == 90 && n == 3 && !memcmp(method, "one", n));
    assert(len == 3 && !memcmp(params, "abc", len));
    // Replace both the regular surface and the closed rail before their turn.
    for (int i = 1; i <= 2; ++i) {
      boxes[i] = [ZanRemoteBox new];
      g_hosts[i].active = 1;
      g_hosts[i].vtable.invoke_json = host;
      g_hosts[i].host_ctx = (void *)33;
    }
    zan_bridge_invoke_json(1, 92, "now", 3, NULL, 0);
    assert(calls == 2);
  } else if (calls == 2) {
    assert(ctx == (void *)33 && req == 92 && n == 3 && !memcmp(method, "now", n));
  } else {
    assert(calls == 3 && ctx == (void *)22 && req == 0);
    assert(n == 12 && !memcmp(method, "peekRailGone", n));
    assert(len == 12 && !memcmp(params, "{\"lease\":22}", len));
  }
}

void iv_remote_invalidate(int id) {}
iv_result iv_remote_tick(double ms) {
  char method[] = "one", params[] = "abc";
  zan_bridge_invoke_json(1, 90, method, 3, params, 3);
  memset(method, 0, sizeof(method));
  memset(params, 0, sizeof(params));
  zan_bridge_invoke_json(1, 91, "old", 3, NULL, 0);
  zan_bridge_surface_closed(2, "peekRailGone", 12, "{\"lease\":22}", 12);
  assert(!calls && !g_hosts[2].active);
  return IV_NO_SPACE;
}

int main(void) {
  @autoreleasepool {
    for (int i = 1; i <= 2; ++i) {
      boxes[i] = [ZanRemoteBox new];
      g_hosts[i].active = 1;
      g_hosts[i].vtable.invoke_json = host;
      g_hosts[i].host_ctx = i == 1 ? (void *)11 : (void *)22;
    }
    assert(!tick(0));
    assert(calls == 3 && g_hosts[2].host_ctx == (void *)33);
    puts("REMOTE_INVOKE_OK copied bytes, nested invoke, close lease, recycled ID and failed tick");
  }
}
