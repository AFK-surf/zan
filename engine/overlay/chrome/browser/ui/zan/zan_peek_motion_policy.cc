#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

namespace zan::peek_motion {

Motion::Motion(double panel_w,
               double panel_h,
               double viewport_h,
               double right_room)
    : w_(panel_w), h_(panel_h), viewport_h_(viewport_h), room_(right_room) {}

Motion::Motion(const Motion&) = default;

Motion& Motion::operator=(const Motion&) = default;

Motion::~Motion() = default;

}  // namespace zan::peek_motion
