#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_NTP_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_NTP_CONTROLLER_H_

#include <cstdint>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "build/build_config.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"

namespace views {
class NativeViewHost;
}  // namespace views

namespace zan {

class ZanInvarLoader;

#if BUILDFLAG(IS_WIN)
class ZanInvarTextureViewWin;
#endif

// Host controller for the persistent right-view centered `kind == "ntp"` Invar
// empty-state search surface. Lazy-mounts into MultiContentsView's
// `kZanEmptyNtpHostViewId` NativeViewHost ONLY while empty state is visible,
// clears its GPU visual and detaches immediately when leaving empty state (0Hz
// background cost), and falls back to the empty backdrop when an older
// Invar library lacks `ZAN_INVAR_CAP_EMPTY_NTP`.
class ZanEmptyNtpController : public views::ViewObserver {
 public:
  using NtpInvoke = base::RepeatingCallback<void(uint64_t req_id,
                                                 int32_t surface_id,
                                                 const std::string& method,
                                                 const std::string& params_json)>;
  using MountChanged = base::RepeatingCallback<void(bool mounted)>;

  ZanEmptyNtpController(NtpInvoke on_invoke, MountChanged mount_changed);
  ZanEmptyNtpController(const ZanEmptyNtpController&) = delete;
  ZanEmptyNtpController& operator=(const ZanEmptyNtpController&) = delete;
  ~ZanEmptyNtpController() override;

  // Binds the MultiContentsView that owns `kZanEmptyNtpHostViewId`.
  void BindMultiContentsView(views::View* multi_contents_view);
  void Reset();

#if BUILDFLAG(IS_MAC)
  static constexpr int32_t kFirstReplyId = 1 << 29;
  static constexpr int32_t kReplyLimit = 1 << 30;
  void Reply(int32_t target, uint64_t request, bool ok,
             const std::string& payload);
#endif
  bool IsShowing() const;
#if BUILDFLAG(IS_WIN)
  bool IsShowingLegacyHwnd() const;
#endif
  bool FocusFromShortcut();
  void PushSnapshot(const base::DictValue& base_snapshot);

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* starting_view,
                               bool visible) override;
  void OnViewAddedToWidget(views::View* observed_view) override;
  void OnViewRemovedFromWidget(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

 private:
  // False if notifying the shell destroyed or rebound this controller.
  bool UnbindHost(bool host_is_deleting);
  void SyncMount();
  bool Unmount(bool host_is_deleting = false);
  bool OwnsView() const;
  bool CanPushSnapshot() const;
  void SyncBounds();
  void PushCachedSnapshotLocked(bool force_push);
  static void OnInvokeThunk(void* host_ctx,
                            uint64_t req_id,
                            const char* method,
                            uint32_t method_len,
                            const char* params_json,
                            uint32_t params_len);

  NtpInvoke on_invoke_;
  MountChanged mount_changed_;
  raw_ptr<views::View> multi_contents_view_ = nullptr;
  raw_ptr<views::NativeViewHost> host_ = nullptr;
  base::ScopedObservation<views::View, views::ViewObserver> host_observation_{this};
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_MAC)
  int32_t reply_id_ = -1;
#endif
  int32_t surface_id_ = -1;
  uintptr_t native_view_ = 0;
  int focus_seq_ = 0;
  std::optional<base::DictValue> cached_snapshot_;
  std::string last_pushed_;
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
  void SyncLegacyHwndObstruction(bool active);
  bool AttachTexture();
  void RemoveTexture(bool host_is_deleting);
  void OnTextureHalted();
  void OnTextureFrameChanged();
  raw_ptr<ZanInvarTextureViewWin> texture_view_ = nullptr;
  base::CallbackListSubscription remote_fallback_sub_;
  bool texture_fallback_ = false;
  uintptr_t legacy_obstruction_browser_key_ = 0;
  bool pending_initial_focus_ = false;
  bool remounting_after_fallback_ = false;
  bool fallback_had_focus_ = false;
  bool preparing_reveal_ = false;
#endif
  base::WeakPtrFactory<ZanEmptyNtpController> weak_factory_{this};
  base::WeakPtrFactory<ZanEmptyNtpController> alive_weak_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EMPTY_NTP_CONTROLLER_H_
