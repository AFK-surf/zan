#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CHILD_INTERVAL_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CHILD_INTERVAL_H_
#include <atomic>
#include <cstdint>

namespace zan {
// One request on one pipe in one visibility epoch. The Mojo sequence is the
// sole writer of send/receive timestamps. The UI owns publication and cancel.
class ChildInterval {
 public:
  enum class Change { kNone, kResponded, kInterrupted, kExited };
  static constexpr int64_t kTimeoutUs = 3000000;
  void Sent(int64_t ticks, int64_t utc_ms) {
    utc_ms_ = utc_ms;
    sent_.store(ticks);
  }
  void Received(int64_t ticks) { end_.store(ticks); }
  void Disconnected() { end_.store(kDisconnected); }

  Change Observe(int64_t now) {
    if (finished_) return Change::kNone;
    const auto start = sent_.load();
    if (!start) return Change::kNone;
    const auto end = end_.load();
    if (end == kDisconnected) return Interrupt();
    if (end) {
      finished_ = true;
      last_us_ = end - start;
      if (last_us_ >= kTimeoutUs) return Change::kResponded;
      return Change::kNone;
    }
    if (now - start < kTimeoutUs) return Change::kNone;
    last_us_ = now - start;
    return Change::kNone;
  }
  Change EndObservation(int64_t now, bool confirmed_exit = false) {
    const auto end = end_.load();
    if (end > 0 && end <= now) return Observe(now);
    return Interrupt(confirmed_exit);
  }
  Change Interrupt(bool confirmed_exit = false) {
    if (finished_) return Change::kNone;
    finished_ = true;
    if (last_us_ < kTimeoutUs) return Change::kNone;
    return confirmed_exit ? Change::kExited : Change::kInterrupted;
  }
  bool disconnected() const { return end_.load() == kDisconnected; }
  bool finished() const { return finished_; }
  int64_t duration_us() const { return last_us_; }
  int64_t utc_ms() const { return utc_ms_; }

 private:
  static constexpr int64_t kDisconnected = -1;
  std::atomic<int64_t> sent_{0}, end_{0};
  int64_t utc_ms_ = 0;
  int64_t last_us_ = 0;
  bool finished_ = false;
};
}  // namespace zan
#endif
