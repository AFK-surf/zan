#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/views/view.h"

namespace views { class Widget; }

namespace zan {

class ZanInvarTextureViewWin : public views::View,
                               public viz::ContextLostObserver {
  METADATA_HEADER(ZanInvarTextureViewWin, views::View)

 public:
  explicit ZanInvarTextureViewWin(std::string surface_kind);
  ZanInvarTextureViewWin(const ZanInvarTextureViewWin&) = delete;
  ZanInvarTextureViewWin& operator=(const ZanInvarTextureViewWin&) = delete;
  ~ZanInvarTextureViewWin() override;

  bool AttachIfSupported();
  void PushSnapshot(const std::string& payload);
  void SetInsets(int top_inset, int leading_inset);
  void SetCornerRadii(int top_radius_dip, int bottom_radius_dip);
  void SetHaltedCallback(base::RepeatingClosure callback);
  void SetFrameStateCallback(base::RepeatingClosure callback);
  void Detach();
  bool is_attached() const { return surface_id_ > 0; }
  bool is_recovering() const { return recovery_.needs_rebind && !recovery_.halted; }
  bool has_committed_frame() const { return recovery_.has_active_layer_resource; }
  bool is_halted() const { return recovery_.halted; }

  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void OnDeviceScaleFactorChanged(float old_scale, float new_scale) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void RemovedFromWidget() override;

  // viz::ContextLostObserver:
  void OnContextLost() override;

 private:
  static void OnInvarTextureReadyThunk(void* host_ctx, int32_t sid,
                                       int32_t slot, void* nt_handle,
                                       uint64_t gen, int32_t pw, int32_t ph,
                                       uint64_t serial);
  bool IsContextReady() const;
  void BindContextProvider();
  void UnbindContextProvider();
  void SyncTextureSize();
  void ClearLayerTexture();
  void DetachInvarSurfaceOnly();
  bool AttachInvarSurfaceWithLuid(uint32_t low, int32_t high);
  void UnbindLostProvider();
  void StartRecoveryTimer(int delay_ms);
  void StopRecoveryTimer();
  void StartFirstFrameTimerIfNeeded();
  void StopFirstFrameTimer();
  void OnFirstFrameTimeout();
  void AttemptRecovery();
  void NotifyHaltedIfNeeded();
  void NotifyFrameStateChanged();
  double CurrentScaleFactor() const;

  std::string surface_kind_;
  std::string last_snapshot_;
  TextureVisibilityGate visibility_gate_;
  int top_inset_ = 0;
  int leading_inset_ = 0;
  int top_corner_radius_dip_ = 0;
  int bottom_corner_radius_dip_ = 0;
  float device_scale_factor_ = 0.0f;
  TexturePixelSize last_backing_px_{0, 0};
  double last_backing_scale_ = 0.0;
  int32_t surface_id_ = 0;
  bool observing_context_ = false;
  bool halted_notified_ = false;
  base::RepeatingClosure on_halted_;
  base::RepeatingClosure on_frame_state_changed_;
  scoped_refptr<viz::RasterContextProvider> context_provider_;
  TextureSlotCache<scoped_refptr<gpu::ClientSharedImage>> slots_;
  TextureRecoveryState recovery_;
  base::OneShotTimer recovery_timer_;
  base::OneShotTimer first_frame_timer_;
  base::WeakPtrFactory<ZanInvarTextureViewWin> weak_factory_{this};
};

class ZanWinTextureProbeHost {
 public:
  explicit ZanWinTextureProbeHost(views::Widget* parent_widget);
  ZanWinTextureProbeHost(const ZanWinTextureProbeHost&) = delete;
  ZanWinTextureProbeHost& operator=(const ZanWinTextureProbeHost&) = delete;
  ~ZanWinTextureProbeHost();

 private:
  void AdvanceCyclePattern();
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanInvarTextureViewWin> view_ = nullptr;
  base::RepeatingTimer cycle_timer_;
  size_t cycle_index_ = 0;
};

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_
