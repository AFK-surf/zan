"""Mock host: exercise the Mac controller with colliding loader slots and late replies."""
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice

source = (ZAN_DIR / "zan_empty_ntp_controller.cc").read_text(encoding="utf-8")
header = (ZAN_DIR / "zan_empty_ntp_controller.h").read_text(encoding="utf-8")
sidebar = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")

probe = r'''
#include <cassert>
#include <memory>
#include <optional>
#include <string>
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#define BUILDFLAG(x) x
#define IS_MAC 1
#define IS_WIN 0
#include "chrome/browser/ui/zan/zan_popup.h"
using zan::OverlayAddress;
namespace base {
using Value = std::string;
std::optional<Value> WriteJson(const Value& v) { return v; }
}
struct Host {
  bool visible = true, drawn = true, has_layer = false, opaque = true;
  bool GetVisible() { return visible; }
  bool IsDrawn() { return drawn; }
  Host* GetWidget() { return this; }
  bool IsActive() { return false; }
  Host* layer() { return has_layer ? this : nullptr; }
  void SetPaintToLayer() { has_layer = true; }
  void SetFillsBoundsOpaquely(bool v) { opaque = v; }
};
struct ZanInvarLoader {
  int replies = 0, layers = 0, detaches = 0;
  bool supports = false;
  void* view = nullptr;
  static ZanInvarLoader* ForSidebar();
  static ZanInvarLoader* ForSurface(std::string_view);
  static ZanInvarLoader* RemoteIfLoaded() { return ForSidebar(); }
  bool EnsureLoaded() const { return true; }
  bool is_loaded() const { return true; }
  bool HasCapability(int cap) { return supports && cap == ZAN_INVAR_CAP_EMPTY_NTP; }
  auto attach() {
    return [this](auto...) { view = this; return 1; };
  }
  auto native_view() {
    return [this](int id) { assert(id == 1); return view; };
  }
  auto detach() {
    return [this](int id) { assert(id == 1 && view); ++detaches; view = nullptr; };
  }
  auto invoke_reply() {
    return [this](int id, auto...) { assert(id == 1 && view); ++replies; };
  }
} remote, legacy;
bool all = false;
ZanInvarLoader* ZanInvarLoader::ForSidebar() { return &remote; }
ZanInvarLoader* ZanInvarLoader::ForSurface(std::string_view kind) {
  assert(kind == "ntp");
  return all ? &remote : &legacy;
}
bool IsInvarUiEnabled() { return true; }
bool AttachInvarNativeViewPlatform(Host*, void*, bool) { return true; }
void DetachInvarNativeViewPlatform(Host*, void*) {}
void SetEmptyNtpMountedForView(void*, bool) {}
void FocusInvarNativeViewPlatform(Host*, void*) {}
// The empty page card's corners reach both the native view's clip and the remote layer.
int EmptyPageCardRadiusDip(Host*) { return 12; }
void SyncInvarNativeViewBoundsPlatform(Host*, void*, int top, int bottom, bool flyout) {
  assert(top == 12 && bottom == 12 && flyout);
}
void SyncRemoteLayer(ZanInvarLoader* owner, int id, Host* host, int r) {
  assert(owner->view && id == 1 && r == (host ? 12 : 0));
  if (owner == &remote) remote.layers += host ? 1 : -1;
}
struct ZanEmptyNtpController {
  ZanInvarLoader* owner_ = nullptr;
  std::unique_ptr<Host> host_ = std::make_unique<Host>();
  int32_t surface_id_ = -1, reply_id_ = -1;
  uintptr_t native_view_ = 0;
  std::string last_pushed_;
  std::optional<int> cached_snapshot_;
  void* multi_contents_view_ = nullptr;
  struct Weak {
    void InvalidateWeakPtrs() {}
    bool GetWeakPtr() { return true; }
  } weak_factory_;
  struct Callback {
    operator bool() const { return false; }
    bool Run(bool = false) { return false; }
  } mount_changed_;
  void SyncMount();
  void SyncBounds();
  bool Unmount(bool = false);
  bool OwnsView() const;
  void PushCachedSnapshotLocked(bool) {}
  static void OnInvokeThunk(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
''' + extract_slice(header, "static constexpr int32_t kFirstReplyId", "#endif") + r'''
};
struct ZanInvarSidebar {
  struct Shell {
    void ReplyToOverlay(int, uint64_t, bool, const std::string&) { ++overlay_replies; }
    int overlay_replies = 0;
    Shell* overlay() { return this; }
    ZanEmptyNtpController page;
    auto* empty_ntp() { return &page; }
  } shell, *shell_view_ = &shell;
  int32_t surface_id_ = 1;
  ZanInvarLoader* owner_ = &remote;
  void Reply(int32_t, uint64_t, bool, const base::Value&);
};
''' + extract_slice(source, "void ZanEmptyNtpController::SyncMount(", "bool ZanEmptyNtpController::Unmount(") + "\n".join(extract_braced(source, name) for name in [
    "bool ZanEmptyNtpController::Unmount(",
    "bool ZanEmptyNtpController::OwnsView(", "void ZanEmptyNtpController::SyncBounds(",
    "void ZanEmptyNtpController::Reply(",
]) + extract_braced(sidebar, "void ZanInvarSidebar::Reply(") + r'''
int main() {
  ZanInvarSidebar sidebar;
  auto& page = sidebar.shell.page;
  remote.view = &remote;
  page.SyncMount();
  assert(!page.OwnsView());
  legacy.supports = true;
  page.SyncMount();
  int old = page.reply_id_;
  assert(old >= (1 << 29) && old < (1 << 30) && !remote.layers);
  sidebar.Reply(old, 1, true, "a");
  assert(legacy.replies == 1 && !remote.replies);
  sidebar.Reply(OverlayAddress::ForInstance(1), 1, true, "overlay");
  assert(sidebar.shell.overlay_replies == 1 && !remote.replies && legacy.replies == 1);
  sidebar.Reply(1, 1, true, "b");
  assert(remote.replies == 1);
  page.host_->drawn = false;
  page.SyncMount();
  assert(!page.OwnsView() && legacy.detaches == 1 && !remote.detaches && !remote.layers);
  page.host_->drawn = true;
  page.SyncMount();
  sidebar.Reply(old, 2, true, "late");
  assert(page.reply_id_ != old && legacy.replies == 1 && remote.replies == 1);
  page.Unmount();
  all = true;
  page.SyncMount();
  assert(page.OwnsView() && remote.layers == 1);
  sidebar.Reply(page.reply_id_, 3, true, "c");
  assert(remote.replies == 2);
  page.host_->visible = false;
  page.SyncMount();
  assert(!remote.layers && remote.detaches == 1);
}
'''
compile_and_run(probe, "remote_ntp", unsafe_buffer_usage=True)
print("REMOTE_NTP_ROUTING_OK")
