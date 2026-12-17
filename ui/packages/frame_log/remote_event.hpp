#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <sstream>
#include <string>

namespace frame_log {
// Numeric JSONL only. Kind 0 is a trace-build sidebar completion, with
// monotonic microseconds in place of elapsed time and a running sequence.
struct RemoteEvent {
  int64_t at;
  int sid, kind, detail;
  int64_t us;

  bool valid() const {
    if (at <= 0 || sid < 0 || sid >= 32 || us < 0) return false;
    switch (kind) {
      case 0: return sid && detail > 0 && us > 0;
      case 1: return sid && detail > 0;
      case 2:
      case 3:
      case 4: return sid && detail != 0 && !us;
      case 5: return !sid && detail != 0 && !us;
      default: return false;
    }
  }
  std::string row() const {
    return "[" + std::to_string(at) + "," + std::to_string(sid) + "," + std::to_string(kind) +
           "," + std::to_string(detail) + "," + std::to_string(us) + "]";
  }
  static bool parse(const std::string& line, RemoteEvent& e) {
    if (line.size() > 100) return false;
    std::istringstream s(line);
    return s.get() == '[' && (s >> e.at) && s.get() == ',' && (s >> e.sid) &&
           s.get() == ',' && (s >> e.kind) && s.get() == ',' && (s >> e.detail) &&
           s.get() == ',' && (s >> e.us) && s.get() == ']' && s.peek() == EOF && e.valid();
  }
  std::string json() const {
    static constexpr const char* names[] = {"", "slot_starvation", "encode_failed", "image_failed",
                                            "resize_failed", "restart_failed"};
    return "{\"utc_ms\":" + std::to_string(at) + ",\"surface_id\":" + std::to_string(sid) +
           ",\"kind\":\"" + names[kind] + "\",\"detail\":" + std::to_string(detail) +
           ",\"elapsed_us\":" + std::to_string(us) + "}";
  }
};

// Invar calls on the main thread only. The recorder thread alone consumes.
// Publish a slot after filling it and return it only after copying the row.
template<size_t Capacity>
class RemoteQueue {
 public:
  bool push(RemoteEvent event) {
    auto w = written_.load(std::memory_order_relaxed);
    if (w - read_.load(std::memory_order_acquire) == Capacity) {
      lost_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    rows_[w % Capacity] = event;
    written_.store(w + 1, std::memory_order_release);
    return true;
  }
  bool pop(RemoteEvent& event) {
    auto r = read_.load(std::memory_order_relaxed);
    if (r == written_.load(std::memory_order_acquire)) return false;
    event = rows_[r % Capacity];
    read_.store(r + 1, std::memory_order_release);
    return true;
  }
  size_t lost() const { return lost_.load(std::memory_order_relaxed); }
 private:
  static_assert(std::atomic<size_t>::is_always_lock_free);
  std::array<RemoteEvent, Capacity> rows_{};
  std::atomic<size_t> read_{0}, written_{0}, lost_{0};
};
}  // namespace frame_log
