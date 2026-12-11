#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_TEXTURE_VIEW_WIN_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/containers/flat_map.h"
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

namespace views {
class Widget;
}

namespace zan {

class ZanInvarTextureViewWin : public views::View,
                               public TextureEmbedBackend,
                               public viz::ContextLostObserver {
  METADATA_HEADER(ZanInvarTextureViewWin, views::View)

 public:
  explicit ZanInvarTextureViewWin(std::string surface_kind);
  ZanInvarTextureViewWin(const ZanInvarTextureViewWin&) = delete;
  ZanInvarTextureViewWin& operator=(const ZanInvarTextureViewWin&) = delete;
  ~ZanInvarTextureViewWin() override;

  bool AttachIfSupported();
  void PushSnapshot(const std::string& payload);
  void Detach();
  bool is_attached() const { return controller_ != nullptr; }

  // views::View:
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void OnDeviceScaleFactorChanged(float old_device_scale_factor,
                                  float new_device_scale_factor) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void RemovedFromWidget() override;

  // viz::ContextLostObserver:
  void OnContextLost() override;

  // TextureEmbedBackend:
  bool IsContextReady() override;
  bool TryReacquireContext() override;
  SharedImageId ImportSharedTexture(uintptr_t nt_handle,
                                    int32_t pw,
                                    int32_t ph) override;
  void SubmitSharedImageFrame(SharedImageId si,
                              const TextureFrameQuad& quad,
                              int32_t dip_w,
                              int32_t dip_h,
                              FrameReleaseDoneCallback on_done) override;
  void SchedulePaintFullCard(int32_t dip_w, int32_t dip_h) override;
  void ClearLayerTexture() override;
  void FlushDeadContextFences() override;
  void DestroySharedImage(SharedImageId si) override;
  bool ReleaseInvarSlot(const TextureFrameQuad& quad) override;
  void RequestInvarRedraw() override;
  void ScheduleContextRecovery() override;

 private:
  static void OnInvarTextureReadyThunk(void* host_ctx, int32_t surface_id,
                                       int32_t slot_idx, void* nt_handle,
                                       uint64_t gen, int32_t pw, int32_t ph,
                                       uint64_t frame_serial);
  void SyncTextureSize();
  void BindContextProvider();
  void UnbindContextProvider();
  double CurrentScaleFactor() const;

  std::string surface_kind_;
  scoped_refptr<viz::RasterContextProvider> context_provider_;
  bool observing_context_ = false;
  std::unique_ptr<TextureSurfaceController> controller_;
  uint64_t next_si_id_ = 0;
  uint64_t next_fence_id_ = 0;
  base::flat_map<SharedImageId, scoped_refptr<gpu::ClientSharedImage>>
      shared_images_;
  // Dead-context flush callbacks for active `SignalSyncToken` waits (bounded <= 3).
  std::shared_ptr<base::flat_map<uint64_t, base::OnceClosure>>
      dead_fence_flushers_;
  base::WeakPtrFactory<ZanInvarTextureViewWin> weak_factory_{this};
};

// Stage 0 non-interactive probe popup, gated behind BOTH
// `--zan-win-texture-embed` AND `--zan-win-texture-probe`.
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
