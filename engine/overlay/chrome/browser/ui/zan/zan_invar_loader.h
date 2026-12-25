#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_LOADER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_LOADER_H_

#include <atomic>
#include <memory>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/no_destructor.h"
#include "base/synchronization/lock.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_WIN)
#include "base/files/file_path.h"
#include "base/threading/platform_thread.h"
#endif
#include "chrome/browser/ui/zan/zan_diag_abi.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

namespace zan {

// Process-wide loader for the native GPU Pion + Invar shell cdylib.
// Lazily loaded on the first surface and never unloaded
// (ObjC classes / Windows FLS slots registered by the cdylib must stay mapped).
class ZanInvarLoader {
 public:
  static ZanInvarLoader* Get();
#if BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)
  static ZanInvarLoader* ForSurface(std::string_view kind);
  static ZanInvarLoader* ForSidebar() { return ForSurface("sidebar"); }
  static ZanInvarLoader* RemoteIfLoaded();
#else
  static ZanInvarLoader* ForSidebar() { return Get(); }
#endif

  ZanInvarLoader(const ZanInvarLoader&) = delete;
  ZanInvarLoader& operator=(const ZanInvarLoader&) = delete;

  bool EnsureLoaded();
#if BUILDFLAG(IS_WIN)
  void StartWinPrewarmIfEligible();
  void ShutdownWinPrewarm();
  bool ShouldDeferStartupInit() const;
  void WaitForPrewarmThenRun(base::OnceClosure callback);
#endif
  void BindDiagnostics(const ZanDiagApi& api);
  bool is_loaded() const { return loaded_; }
  bool load_attempted() const { return attempted_; }

  zan_invar_attach_fn attach() const { return attach_; }
  zan_invar_attach_ex_fn attach_ex() const { return attach_ex_; }
  zan_invar_attach_texture_fn attach_texture() const { return attach_texture_; }
  zan_invar_resize_texture_fn resize_texture() const { return resize_texture_; }
  zan_invar_set_texture_visible_fn set_texture_visible() const {
    return set_texture_visible_;
  }
  zan_invar_release_texture_slot_fn release_texture_slot() const {
    return release_texture_slot_;
  }
  zan_invar_inject_key_fn inject_key() const { return inject_key_; }
  zan_invar_inject_vk_fn inject_vk() const { return inject_vk_; }
  zan_invar_inject_text_fn inject_text() const { return inject_text_; }
  zan_invar_inject_focus_fn inject_focus() const { return inject_focus_; }
  zan_invar_get_ime_state_fn get_ime_state() const { return get_ime_state_; }
  zan_invar_get_ime_action_fn get_ime_action() const { return get_ime_action_; }
  zan_invar_inject_pointer_fn inject_pointer() const { return inject_pointer_; }
  zan_invar_inject_wheel_fn inject_wheel() const { return inject_wheel_; }
  zan_invar_get_cursor_fn get_cursor() const { return get_cursor_; }
  zan_invar_native_view_fn native_view() const { return native_view_; }
  zan_invar_push_snapshot_fn push_snapshot() const { return push_snapshot_; }
  zan_invar_invoke_reply_fn invoke_reply() const { return invoke_reply_; }
  zan_invar_set_insets_fn set_insets() const { return set_insets_; }
  zan_invar_attach_composited_fn attach_composited() const {
    return attach_composited_;
  }
  zan_invar_set_sidebar_corners_fn set_sidebar_corners() const {
    return set_sidebar_corners_;
  }
  bool HasCompositedSidebarSupport() const {
    return attach_composited_ && set_sidebar_corners_;
  }
  zan_invar_detach_fn detach() const { return detach_; }
  zan_invar_tick_fn tick() const { return tick_; }
  zan_invar_present_now_fn present_now() const { return present_now_; }
  zan_invar_present_now_ex_fn present_now_ex() const { return present_now_ex_; }
  zan_invar_clear_visual_fn clear_visual() const { return clear_visual_; }
  zan_invar_set_root_cloaked_fn set_root_cloaked() const {
    return set_root_cloaked_;
  }
  zan_invar_set_bounds_fn set_bounds() const { return set_bounds_; }
  zan_invar_set_host_pump_fn set_host_pump() const { return set_host_pump_; }
  zan_invar_needs_frame_fn needs_frame() const { return needs_frame_; }
  zan_invar_put_site_icon_fn put_site_icon() const { return put_site_icon_; }
  zan_invar_set_presented_callback_fn set_presented_callback() const {
    return set_presented_callback_;
  }
  zan_invar_request_presented_fn request_presented() const {
    return request_presented_;
  }
  zan_invar_cancel_presented_fn cancel_presented() const {
    return cancel_presented_;
  }
  zan_invar_set_prepared_callback_fn set_prepared_callback() const {
    return set_prepared_callback_;
  }
  zan_invar_prepare_show_fn prepare_show() const { return prepare_show_; }
  zan_invar_cancel_prepare_fn cancel_prepare() const { return cancel_prepare_; }
  zan_diag_event_fn diagnostic_event() const { return diagnostic_event_; }
  zan_diag_heartbeat_fn heartbeat() const { return heartbeat_; }
  zan_diag_event_fn child_event() const { return child_event_; }
  zan_diag_action_fn diagnostic_action() const { return diagnostic_action_; }
  // The foreground monitor installs and clears this callback on UI.
  base::RepeatingClosure& heartbeat_wake() { return heartbeat_wake_; }
  void MarkAction(uint32_t action) const {
    if (mark_) {
      mark_(action);
      if (heartbeat_wake_)
        heartbeat_wake_.Run();
    }
  }
  uint32_t capabilities() const { return capabilities_; }
  bool HasCapability(uint32_t cap) const { return (capabilities_ & cap) != 0; }
  bool HasPresentedReceipts() const {
    return HasCapability(ZAN_INVAR_CAP_PRESENTED) && set_presented_callback_ &&
           request_presented_ && cancel_presented_;
  }
  bool HasPrepareShowSupport() const {
    return HasCapability(ZAN_INVAR_CAP_PREPARE_SHOW) &&
           set_prepared_callback_ && prepare_show_ && cancel_prepare_;
  }
  bool HasTextureSurfaceSupport() const {
    return HasCapability(ZAN_INVAR_CAP_TEXTURE_SURFACE) && attach_texture_ &&
           resize_texture_ && set_texture_visible_ && release_texture_slot_;
  }
  bool HasTexturePointerInputSupport() const {
    return HasTextureSurfaceSupport() && inject_pointer_ && inject_wheel_ &&
           get_cursor_;
  }

  bool HasTextureTextInputSupport() const {
    return TextureTextInputSupported(
        HasTexturePointerInputSupport(),
        HasCapability(ZAN_INVAR_CAP_TEXTURE_TEXT_INPUT),
        inject_vk_ != nullptr || inject_key_ != nullptr, inject_text_,
        inject_focus_, get_ime_state_);
  }

 private:
  friend class base::NoDestructor<ZanInvarLoader>;
  ZanInvarLoader();
  ~ZanInvarLoader();

  static ZanInvarLoader* Remote();
  bool attempted_ = false;
  bool loaded_ = false;
#if BUILDFLAG(IS_WIN)
  class WinPrewarmThreadDelegate;
  void RunWinPrewarmWorker(const base::FilePath& lib_path);
  void OnPrewarmWaitComplete();
  mutable base::Lock prewarm_lock_;
  std::atomic<bool> prewarm_started_{false};
  std::atomic<bool> prewarm_finished_{false};
  bool prewarm_cancel_requested_ = false;
  base::PlatformThreadHandle prewarm_thread_handle_;
  std::unique_ptr<WinPrewarmThreadDelegate> prewarm_thread_delegate_;
  RAW_PTR_EXCLUSION void* prewarm_done_event_ = nullptr;
  RAW_PTR_EXCLUSION void* prewarm_module_ = nullptr;
  zan_invar_warm_embed_status_fn prewarm_status_fn_ = nullptr;
  zan_invar_warm_embed_discard_fn prewarm_discard_fn_ = nullptr;
  bool prewarm_wait_posted_ = false;
  std::vector<base::OnceClosure> prewarm_callbacks_;
#endif
#if !BUILDFLAG(IS_MAC)
  RAW_PTR_EXCLUSION void* lib_handle_ = nullptr;

  zan_invar_init_fn init_ = nullptr;
  zan_invar_capabilities_fn capabilities_fn_ = nullptr;
#endif
  zan_invar_attach_fn attach_ = nullptr;
  zan_invar_attach_ex_fn attach_ex_ = nullptr;
  zan_invar_attach_texture_fn attach_texture_ = nullptr;
  zan_invar_resize_texture_fn resize_texture_ = nullptr;
  zan_invar_set_texture_visible_fn set_texture_visible_ = nullptr;
  zan_invar_release_texture_slot_fn release_texture_slot_ = nullptr;
  zan_invar_inject_key_fn inject_key_ = nullptr;
  zan_invar_inject_vk_fn inject_vk_ = nullptr;
  zan_invar_inject_text_fn inject_text_ = nullptr;
  zan_invar_inject_focus_fn inject_focus_ = nullptr;
  zan_invar_get_ime_state_fn get_ime_state_ = nullptr;
  zan_invar_get_ime_action_fn get_ime_action_ = nullptr;
  zan_invar_inject_pointer_fn inject_pointer_ = nullptr;
  zan_invar_inject_wheel_fn inject_wheel_ = nullptr;
  zan_invar_get_cursor_fn get_cursor_ = nullptr;
  zan_invar_set_preferred_adapter_luid_fn set_preferred_adapter_luid_ = nullptr;
  PreferredAdapterLuidGate preferred_luid_gate_;
  zan_invar_native_view_fn native_view_ = nullptr;
  zan_invar_push_snapshot_fn push_snapshot_ = nullptr;
  zan_invar_invoke_reply_fn invoke_reply_ = nullptr;
  zan_invar_set_insets_fn set_insets_ = nullptr;
  zan_invar_attach_composited_fn attach_composited_ = nullptr;
  zan_invar_set_sidebar_corners_fn set_sidebar_corners_ = nullptr;
  zan_invar_detach_fn detach_ = nullptr;
  zan_invar_tick_fn tick_ = nullptr;
  zan_invar_present_now_fn present_now_ = nullptr;
  zan_invar_present_now_ex_fn present_now_ex_ = nullptr;
  zan_invar_clear_visual_fn clear_visual_ = nullptr;
  zan_invar_set_root_cloaked_fn set_root_cloaked_ = nullptr;
  zan_invar_set_bounds_fn set_bounds_ = nullptr;
  zan_invar_set_host_pump_fn set_host_pump_ = nullptr;
  zan_invar_needs_frame_fn needs_frame_ = nullptr;
  zan_invar_set_presented_callback_fn set_presented_callback_ = nullptr;
  zan_invar_request_presented_fn request_presented_ = nullptr;
  zan_invar_cancel_presented_fn cancel_presented_ = nullptr;
  zan_invar_set_prepared_callback_fn set_prepared_callback_ = nullptr;
  zan_invar_prepare_show_fn prepare_show_ = nullptr;
  zan_invar_cancel_prepare_fn cancel_prepare_ = nullptr;
  zan_invar_put_site_icon_fn put_site_icon_ = nullptr;
  uint32_t capabilities_ = 0;
  base::RepeatingClosure heartbeat_wake_;
  zan_diag_heartbeat_fn heartbeat_ = nullptr;
  zan_diag_event_fn child_event_ = nullptr;
  zan_diag_event_fn diagnostic_event_ = nullptr;
  zan_diag_action_fn diagnostic_action_ = nullptr;
  void (*mark_)(uint32_t) = nullptr;
};

// RAII wrapper around Invar's `mb_embed_set_root_cloaked` (`zan_invar_set_root_cloaked`).
// Keeps an embedded popup's root window cloaked during fallback warm-reopen
// presents without raw Win32 DWM calls; safe no-op on macOS and on older DLLs
// that do not export `zan_invar_set_root_cloaked`.
class ScopedInvarRootCloak {
 public:
  ScopedInvarRootCloak(zan_invar_set_root_cloaked_fn fn, int32_t surface_id)
      : fn_(fn), surface_id_(surface_id) {
    if (fn_ && surface_id_ > 0 && fn_(surface_id_, 1) != 0) {
      cloaked_ = true;
    }
  }
  ScopedInvarRootCloak(const ScopedInvarRootCloak&) = delete;
  ScopedInvarRootCloak& operator=(const ScopedInvarRootCloak&) = delete;
  ~ScopedInvarRootCloak() { Release(); }

  bool is_cloaked() const { return cloaked_; }

  void Release() {
    if (cloaked_) {
      cloaked_ = false;
      fn_(surface_id_, 0);
    }
  }

 private:
  zan_invar_set_root_cloaked_fn fn_ = nullptr;
  int32_t surface_id_ = -1;
  bool cloaked_ = false;
};

#if BUILDFLAG(IS_WIN)
bool IsWinGpuCompositingDisabled();
void MaybeStartWinInvarPrewarm();
void ShutdownWinInvarPrewarm();
#endif

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_LOADER_H_
