#include "chrome/browser/ui/zan/zan_default_browser_platform.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "chrome/browser/shell_integration.h"

namespace zan {
namespace {

DefaultBrowserProbeResult ToProbeResult(
    shell_integration::DefaultWebClientState state) {
  switch (state) {
    case shell_integration::IS_DEFAULT:
      return DefaultBrowserProbeResult::kIsDefault;
    case shell_integration::NOT_DEFAULT:
      return DefaultBrowserProbeResult::kNotDefault;
    case shell_integration::OTHER_MODE_IS_DEFAULT:
      return DefaultBrowserProbeResult::kOtherModeIsDefault;
    case shell_integration::UNKNOWN_DEFAULT:
    case shell_integration::NUM_DEFAULT_STATES:
      return DefaultBrowserProbeResult::kUnknown;
  }
  return DefaultBrowserProbeResult::kUnknown;
}

}  // namespace

DefaultBrowserProbeResult ProbeDefaultBrowserBlocking() {
  return ToProbeResult(shell_integration::GetDefaultBrowser());
}

bool StartDefaultBrowserCheck(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback) {
  base::MakeRefCounted<shell_integration::DefaultBrowserWorker>()
      ->StartCheckIsDefault(base::BindOnce(
          [](base::OnceCallback<void(DefaultBrowserProbeResult)> cb,
             shell_integration::DefaultWebClientState state) {
            std::move(cb).Run(ToProbeResult(state));
          },
          std::move(callback)));
  return true;
}

bool StartDefaultBrowserSet(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback) {
  base::MakeRefCounted<shell_integration::DefaultBrowserWorker>()
      ->StartSetAsDefault(base::BindOnce(
          [](base::OnceCallback<void(DefaultBrowserProbeResult)> cb,
             shell_integration::DefaultWebClientState state) {
            std::move(cb).Run(ToProbeResult(state));
          },
          std::move(callback)));
  return true;
}

}  // namespace zan
