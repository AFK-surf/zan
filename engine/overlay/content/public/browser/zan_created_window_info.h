#ifndef CONTENT_PUBLIC_BROWSER_ZAN_CREATED_WINDOW_INFO_H_
#define CONTENT_PUBLIC_BROWSER_ZAN_CREATED_WINDOW_INFO_H_

#include <memory>
#include <optional>
#include <utility>

#include "base/supports_user_data.h"
#include "content/public/common/referrer.h"
#include "url/origin.h"

namespace zan {

// Transient metadata attached by WebContentsImpl::CreateNewWindow during the
// synchronous delegate_->AddNewContents() call for opener-suppressed new tabs
// (e.g. default `<a target="_blank">` / `rel="noopener"`), and removed right
// after AddNewContents() returns if the WebContents survives.
struct CreatedWindowInfo : public base::SupportsUserData::Data {
  static constexpr char kUserDataKey[] = "zan.created_window_info";

  bool opener_suppressed = false;
  bool is_form_submission = false;
  bool has_post_data = false;
  bool has_popup_features = false;
  bool from_primary_main_frame = false;
  content::Referrer referrer;
  std::optional<url::Origin> initiator_origin;
};

inline void SetCreatedWindowInfo(base::SupportsUserData* contents,
                                 CreatedWindowInfo info) {
  if (contents) {
    contents->SetUserData(CreatedWindowInfo::kUserDataKey,
                          std::make_unique<CreatedWindowInfo>(std::move(info)));
  }
}

inline const CreatedWindowInfo* GetCreatedWindowInfo(
    const base::SupportsUserData* contents) {
  return contents
             ? static_cast<const CreatedWindowInfo*>(
                   contents->GetUserData(CreatedWindowInfo::kUserDataKey))
             : nullptr;
}

}  // namespace zan

#endif  // CONTENT_PUBLIC_BROWSER_ZAN_CREATED_WINDOW_INFO_H_
