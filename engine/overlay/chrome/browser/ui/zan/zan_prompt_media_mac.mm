#include "chrome/browser/ui/zan/zan_prompt_media.h"

#import <AVFoundation/AVFoundation.h>

namespace zan {

bool IsMacMicrophoneCaptureAuthorized() {
  // Strictly read-only TCC status check: never triggers a system permission
  // prompt when the browser permission card opens.
  return [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio] ==
         AVAuthorizationStatusAuthorized;
}

}  // namespace zan
