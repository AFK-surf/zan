#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_VSYNC_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_VSYNC_POLICY_H_

#include <cstdint>

namespace zan {

// Guards ui::CompositorAnimationObserver lifecycle across OnAnimationStep().
//
// Chromium's ui::Compositor::animation_observer_list_ uses the default
// base::ObserverListPolicy::ALL (max_index_ = SIZE_MAX): removing and
// re-adding an observer on the stepping compositor inside OnAnimationStep()
// appends a new entry that the same BeginMainFrame() loop immediately invokes
// again, wedging the UI thread in an O(N^2) loop. Keeping the observer attached
// in place during the step and deferring detach until EndStep() (while blocking
// synchronous re-add back onto stepping_id_ after a mid-step detach) prevents
// same-frame re-entrancy on both Windows and macOS.
class RemoteVsyncStepPolicy {
 public:
  struct Transition {
    bool detach_current = false;
    bool attach_target = false;
  };

  bool BeginStep(const void* current_compositor) {
    const uintptr_t cur = ToId(current_compositor);
    if (stepping_id_ != 0 || cur == 0)
      return false;
    stepping_id_ = cur;
    armed_ = false;
    return true;
  }

  bool EndStep(const void* current_compositor) {
    const uintptr_t stepped = stepping_id_;
    stepping_id_ = 0;
    return stepped != 0 && ToId(current_compositor) == stepped && !armed_;
  }

  bool OnDetach(const void* current_compositor, bool force = false) {
    armed_ = false;
    const uintptr_t cur = ToId(current_compositor);
    if (cur == 0)
      return false;
    if (!force && cur == stepping_id_)
      return false;
    return true;
  }

  Transition OnSchedule(const void* current_compositor,
                        const void* target_compositor,
                        bool target_visible) {
    const uintptr_t cur = ToId(current_compositor);
    const uintptr_t target = target_visible ? ToId(target_compositor) : 0;
    if (target == 0) {
      return {.detach_current = OnDetach(current_compositor, /*force=*/true),
              .attach_target = false};
    }
    if (cur == target) {
      armed_ = true;
      return {.detach_current = false, .attach_target = false};
    }
    if (target == stepping_id_) {
      return {.detach_current = OnDetach(current_compositor, /*force=*/true),
              .attach_target = false};
    }
    armed_ = true;
    return {.detach_current = cur != 0, .attach_target = true};
  }

  bool is_stepping() const { return stepping_id_ != 0; }
  bool armed() const { return armed_; }

 private:
  static uintptr_t ToId(const void* ptr) {
    return reinterpret_cast<uintptr_t>(ptr);
  }

  uintptr_t stepping_id_ = 0;
  bool armed_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_VSYNC_POLICY_H_
