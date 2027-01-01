#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_H_

#include <memory>
#include <optional>

#include "base/functional/callback_helpers.h"
#include "base/memory/weak_ptr.h"
#include "chrome/browser/ui/views/permissions/permission_prompt_desktop.h"
#include "chrome/browser/ui/zan/zan_permission_prompt_policy.h"
#include "ui/gfx/geometry/rect.h"

namespace content { class WebContents; }
namespace views { class Widget; }

namespace zan {

class ZanPromptWidget;
struct ZanPromptAnchorSnapshot;
struct ZanPromptPayload;

bool CanShowPermissionPrompt(content::WebContents* web_contents,
                             permissions::PermissionPrompt::Delegate* delegate);
std::unique_ptr<permissions::PermissionPrompt> CreateZanPermissionPrompt(
    content::WebContents* web_contents,
    permissions::PermissionPrompt::Delegate* delegate);

class ZanPermissionPrompt final : public PermissionPromptDesktop {
 public:
  ZanPermissionPrompt(content::WebContents* web_contents,
                      Delegate* delegate,
                      std::unique_ptr<ZanPromptWidget> widget);
  ZanPermissionPrompt(const ZanPermissionPrompt&) = delete;
  ZanPermissionPrompt& operator=(const ZanPermissionPrompt&) = delete;
  ~ZanPermissionPrompt() override;

  bool Show(const ZanPromptAnchorSnapshot& anchor, ZanPromptPayload payload);
  bool UpdateAnchor() override;
  permissions::PermissionPromptDisposition GetPromptDisposition() const override;
  std::optional<gfx::Rect> GetViewBoundsInScreen() const override;
  views::Widget* GetPromptBubbleWidgetForTesting() override;

 private:
  void HandleDecision(PermissionDelegateOutcome outcome);
  void HandleFallbackToNative();

  base::WeakPtr<Delegate> delegate_weak_;
  std::unique_ptr<ZanPromptWidget> widget_;
  base::ScopedClosureRunner disallowed_custom_cursors_scope_;
  base::WeakPtrFactory<ZanPermissionPrompt> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PERMISSION_PROMPT_H_
