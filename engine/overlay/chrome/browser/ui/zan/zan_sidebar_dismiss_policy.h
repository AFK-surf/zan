#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_DISMISS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_DISMISS_POLICY_H_

namespace zan {

constexpr bool ShouldDismissSidebarTransientOnOutsidePointer(
    bool transient_open, int local_x, int local_y, int shell_w, int shell_h) {
  // A collapsed sidebar has no inside points.
  return transient_open && (local_x < 0 || local_y < 0 || local_x >= shell_w ||
                            local_y >= shell_h);
}

// Pointer down, focus loss and deactivation can all describe one gesture.
class SidebarTransientDismissState {
 public:
  void SetTransientOpen(bool open) { transient_open_ = open; }
  int dismiss_seq() const { return dismiss_seq_; }

  bool TriggerDismiss() {
    if (!transient_open_)
      return false;
    transient_open_ = false;
    ++dismiss_seq_;
    return true;
  }

 private:
  bool transient_open_ = false;
  int dismiss_seq_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_DISMISS_POLICY_H_
