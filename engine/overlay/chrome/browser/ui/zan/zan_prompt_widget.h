#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "chrome/browser/picture_in_picture/picture_in_picture_occlusion_observer.h"
#include "chrome/browser/picture_in_picture/scoped_picture_in_picture_occlusion_observation.h"
#include "chrome/browser/ui/zan/zan_permission_prompt_policy.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
namespace content { class WebContents; }
namespace views { class NativeViewHost; class Widget; }

namespace zan {

class ZanInvarLoader;
class ZanPromptMedia;

struct ZanPromptAnchorSnapshot {
  bool valid = false;
  PermissionRect anchor_rect, viewport_bounds, page_bounds, back_button_rect;
  PermissionAnchorKind anchor_kind = PermissionAnchorKind::kTopToolbar;
  bool align_trailing = false;
  raw_ptr<views::Widget> parent_widget = nullptr;
};

ZanPromptAnchorSnapshot ResolveZanPromptAnchor(
    BrowserWindowInterface* browser,
    content::WebContents* web_contents);

struct ZanPromptPayload {
  ZanPromptPayload();
  ZanPromptPayload(ZanPromptPayload&&) noexcept;
  ZanPromptPayload& operator=(ZanPromptPayload&&) noexcept;
  ~ZanPromptPayload();

  std::string origin, kind_wire, title;
  std::vector<std::string> item_keys;
  PermissionButtonsSpec buttons;
  std::string allow_label_utf8, allow_once_label_utf8, block_label_utf8;
  bool has_camera = false;
  bool has_mic = false;
  bool has_note = false;
  std::unique_ptr<ZanPromptMedia> media;
};

class PromptOsInputObserver {
 public:
  virtual ~PromptOsInputObserver() = default;
};

#if BUILDFLAG(IS_MAC)
std::unique_ptr<PromptOsInputObserver> CreateMacPromptOsInputObserver(
    views::Widget* widget,
    base::RepeatingCallback<void(int64_t, bool, bool)> on_input);
#endif

// Native GPU popup hosting Pion + Invar `permission_prompt` with S1-S10 guards.
class ZanPromptWidget : public views::WidgetObserver,
                        public PictureInPictureOcclusionObserver {
 public:
  using DecisionCallback =
      base::OnceCallback<void(PermissionDelegateOutcome outcome)>;
  using FallbackCallback = base::OnceClosure;

  ZanPromptWidget();
  ZanPromptWidget(const ZanPromptWidget&) = delete;
  ZanPromptWidget& operator=(const ZanPromptWidget&) = delete;
  ~ZanPromptWidget() override;

  bool Show(const ZanPromptAnchorSnapshot& anchor,
            ZanPromptPayload payload,
            DecisionCallback on_decision,
            FallbackCallback on_fallback);
  bool UpdateAnchor(const ZanPromptAnchorSnapshot& anchor);
  void FocusPrompt();
  void Close();
  std::optional<gfx::Rect> GetBoundsInScreen() const;
  views::Widget* widget() const { return widget_.get(); }

  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnOcclusionStateChanged(bool occluded) override;

 private:
#if BUILDFLAG(IS_WIN)
  class WinInputPreTargetHandler;
#endif
  static void OnInvokeJsonThunk(void* host_ctx, uint64_t req_id,
                                const char* method, uint32_t method_len,
                                const char* params_json, uint32_t params_len);
  void HandleInvokeJson(std::string method, std::string params_json);
  void RecordOsInput(int64_t event_us, bool is_keyboard, bool is_repeat);
  void SettleFamilyDeactivation(uint64_t seq);
  void OnMediaStateChanged();
  int ComputeCurrentCardHeight(int card_width) const;
  bool Reposition(const ZanPromptAnchorSnapshot& anchor, bool reset_cooldown);
  bool SyncSurfaceBounds();
  bool PushSnapshot();
  void RecomputePipOcclusion();
#if BUILDFLAG(IS_MAC)
  void SyncMacPointerGate();
#endif
  void DetachSurfaceAndObservers();
  void TearDownSurfaceAndWidget();
  void TriggerFallbackToNative();

  ZanPromptPayload payload_;
  ZanPromptAnchorSnapshot last_anchor_;
  std::optional<PermissionRect> last_placed_card_rect_;
  std::optional<PermissionRect> last_widget_bounds_;
  std::optional<PermissionRect> last_settled_actual_bounds_;
  std::optional<PermissionRect> last_parent_bounds_;
  std::optional<PermissionRect> last_prompt_bounds_;
  PermissionPromptDecisionGate gate_;
  PromptFamilyActivationTracker activation_tracker_;
  PermissionDeviceListState device_list_state_;
  std::unique_ptr<ZanPromptMedia> media_;
  std::optional<ScopedPictureInPictureOcclusionObservation> pip_occlusion_;
  base::RepeatingTimer pip_occlusion_poll_timer_;
  bool outer_widget_pip_occluded_ = false;
  uint64_t prompt_id_ = 0u;
  uint64_t next_input_event_id_ = 0u;
  uint64_t deactivation_seq_ = 0u;
  int current_card_width_ = kPermissionCardDefaultWidthDip;
  int current_card_height_ = 160;
  bool flipped_above_ = false;
  bool shown_ = false;
  bool fallback_triggered_ = false;
  DecisionCallback on_decision_;
  FallbackCallback on_fallback_;
  raw_ptr<views::Widget> parent_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
#if BUILDFLAG(IS_MAC)
  std::unique_ptr<PromptOsInputObserver> mac_input_observer_;
  base::CallbackListSubscription remote_fallback_sub_;
#elif BUILDFLAG(IS_WIN)
  std::unique_ptr<WinInputPreTargetHandler> win_input_handler_;
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  base::WeakPtrFactory<ZanPromptWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_WIDGET_H_
