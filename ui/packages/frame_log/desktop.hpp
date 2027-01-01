#pragma once
#include "frame_store.hpp"
#include <functional>
#include <atomic>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif

namespace frame_log {
fs::path user_data_dir();
std::string os_version();
fs::path choose_destination(int sid);
bool save_atomically(const fs::path& path, const std::string& data);

// User actions and frame writes are sequenced here, so Preview includes all the writes
// queued before the click. No disk/JSON work is done while holding the UI-facing lock.
struct Preview {
  int state = 0;  // 0 preparing, 1 ready, 2 saving, 3 saved, -1 failed
  std::shared_ptr<const Snapshot> snapshot;
  std::string message;
  std::string summary_json;
};
class Recorder {
 public:
  Recorder() { std::thread([this] { run(); }).detach(); }

#ifdef __APPLE__
  void remote(RemoteEvent event) {
    if (remote_.push(event)) notify();
  }
#endif

  void frame(Frame frame) {
    std::lock_guard<std::mutex> guard(lock_);
    if (queue_.size() >= kQueueLimit) {
      ++lost_;
      return;
    }
    queue_.push_back([this, frame](Store& store) {
      try { store.append(frame, now_ms()); }
      catch (const std::exception&) {
        std::lock_guard<std::mutex> guard(lock_);
        ++lost_;
      }
    });
    notify();
  }

  void event(EngineEvent event) {
    std::lock_guard<std::mutex> guard(lock_);
    if (queued_events_ >= kQueueLimit) { ++lost_; return; }
    ++queued_events_;
    queue_.push_back([this, event](Store& store) {
      bool failed = false;
      try { store.append(event, now_ms()); }
      catch (const std::exception&) { failed = true; }
      std::lock_guard<std::mutex> guard(lock_);
      if (failed) ++lost_;
      --queued_events_;
    });
    notify();
  }

  void setup(const char* path, uint32_t capabilities) {
    std::lock_guard<std::mutex> guard(lock_);
#if defined(__cpp_char8_t)
    std::u8string utf8;
    if (path) for (const unsigned char c : std::string_view(path)) utf8.push_back(static_cast<char8_t>(c));
    crash_dir_ = fs::path(utf8);
#else
    crash_dir_ = path ? fs::u8path(path) : fs::path();
#endif
    capabilities_ = capabilities;
  }
  void prepare(int sid, std::string version, int scale, int hz) {
    std::lock_guard<std::mutex> guard(lock_);
    auto request = std::make_shared<Preview>();
    slots_.at(sid) = request;
    queue_.push_back([this, request, version, scale, hz, dir = crash_dir_, caps = capabilities_](Store& store) {
      std::shared_ptr<const Snapshot> snapshot;
      try {
        uint64_t lost;
        { std::lock_guard<std::mutex> guard(lock_); lost = lost_; }
#ifdef __APPLE__
        lost += remote_.lost();
#endif
        snapshot = std::make_shared<Snapshot>(store.snapshot(now_ms(), version, os_version(), scale, hz, lost, caps, dir));
      } catch (const std::exception&) {}
      std::lock_guard<std::mutex> guard(lock_);
      request->snapshot = snapshot;
      request->state = snapshot ? 1 : -1;
      request->message = snapshot ? snapshot->summary : "Local diagnostics could not be read.";
      request->summary_json = snapshot ? snapshot->summary_json : "{\"kind\":\"read_error\"}";
    });
    notify();
  }

  int status(int sid, std::string* message = nullptr, std::string* summary_json = nullptr) {
    std::lock_guard<std::mutex> guard(lock_);
    auto request = slots_.at(sid);
    if (!request) {
      if (summary_json) *summary_json = "{\"kind\":\"unavailable\"}";
      return -1;
    }
    if (message) *message = request->message;
    if (summary_json) *summary_json = request->summary_json;
    return request->state;
  }

  int pages(int sid, int page = -1, std::string* text = nullptr) {
    std::shared_ptr<const Snapshot> snapshot;
    { std::lock_guard<std::mutex> guard(lock_);
      if (slots_.at(sid)) snapshot = slots_.at(sid)->snapshot; }
    if (!snapshot) return 0;
    if (text && page >= 0) *text = snapshot->contents(page);
    return static_cast<int>(snapshot->starts.size());
  }

  void save(int sid) {
    std::shared_ptr<Preview> request;
    {
      std::lock_guard<std::mutex> guard(lock_);
      request = slots_.at(sid);
      if (!request || request->state != 1) return;
      request->state = 2;
    }
    // Native chooser belongs to the current UI/window. Its nested loop may close the surface.
    auto path = choose_destination(sid);
    std::lock_guard<std::mutex> guard(lock_);
    if (slots_.at(sid) != request) return;
    if (path.empty()) {
      request->state = 1;
      return;
    }
    queue_.push_back([this, request, path](Store&) {
      bool ok = false;
      try { ok = save_atomically(path, request->snapshot->body); } catch (const std::exception&) {}
      std::lock_guard<std::mutex> guard(lock_);
      request->message = ok ? "Diagnostics saved." : "Could not save the diagnostics file.";
      request->summary_json = ok ? "{\"kind\":\"saved\"}" : "{\"kind\":\"save_error\"}";
      request->state = ok ? 3 : -1;
      request->snapshot.reset();
    });
    notify();
  }

  void forget(int sid) {
    std::lock_guard<std::mutex> guard(lock_);
    slots_.at(sid).reset();
  }
 private:
#ifdef __APPLE__
  // A counted wake cannot be lost between testing the ring and sleeping.
  // The callback never needs the UI queue mutex or an allocated closure.
  RemoteQueue<kQueueLimit> remote_;
  dispatch_semaphore_t ready_ = dispatch_semaphore_create(0);
  void notify() { dispatch_semaphore_signal(ready_); }
#else
  std::condition_variable wake_;
  void notify() { wake_.notify_one(); }
#endif
  void run() {
    Store store(user_data_dir());
    for (;;) {
      try { store.clean(now_ms() / kDayMs); } catch (const std::exception&) {}
      auto midnight = Clock::time_point(std::chrono::milliseconds((now_ms() / kDayMs + 1) * kDayMs));
      std::unique_lock<std::mutex> guard(lock_);
      while (Clock::now() < midnight) {
#ifdef __APPLE__
        guard.unlock();
        auto delay = std::chrono::duration_cast<std::chrono::nanoseconds>(midnight - Clock::now());
        if (dispatch_semaphore_wait(ready_, dispatch_time(DISPATCH_TIME_NOW, delay.count()))) break;
        RemoteEvent event{};
        if (remote_.pop(event)) {
          bool failed = false;
          try { store.append(event, now_ms()); }
          catch (const std::exception&) { failed = true; }
          guard.lock();
          if (failed) ++lost_;
          continue;
        }
        guard.lock();
        if (queue_.empty()) continue;
#else
        if (!wake_.wait_until(guard, midnight, [this] { return !queue_.empty(); })) break;
#endif
        auto work = std::move(queue_.front());
        queue_.pop_front();
        guard.unlock();
        work(store);
        guard.lock();
      }
    }
  }
  std::mutex lock_;
  std::deque<std::function<void(Store&)>> queue_;
  std::array<std::shared_ptr<Preview>, 32> slots_;
  size_t queued_events_ = 0;
  uint64_t lost_ = 0;
  uint32_t capabilities_ = 0;
  fs::path crash_dir_;
};

inline Recorder& recorder() {
  // The embed ABI keeps this library loaded until the browser process exits.
  static auto* recorder = new Recorder();
  return *recorder;
}
inline bool slot(int sid) { return sid > 0 && sid < 32; }
}  // namespace frame_log

extern "C" void zan_diag_start() { (void)frame_log::recorder(); }
extern "C" void zan_diag_frame(int64_t seq, int surface, int action, int work, int budget) {
  frame_log::Frame f{frame_log::now_ms(), seq, surface, action, work, budget};
  if (f.valid()) frame_log::recorder().frame(f);
}
extern "C" void zan_diag_prepare(int sid, const char* ver, int len, int scale, int hz) {
  if (frame_log::slot(sid)) frame_log::recorder().prepare(sid,
      ver && len > 0 && len <= 32 ? std::string(ver, len) : "", scale, hz);
}
extern "C" int zan_diag_state(int sid) {
  return frame_log::slot(sid) ? frame_log::recorder().status(sid) : -1;
}
extern "C" const char* zan_diag_message(int sid) {
  static thread_local std::string message;
  message = "Diagnostics unavailable.";
  if (frame_log::slot(sid)) frame_log::recorder().status(sid, &message);
  return message.c_str();
}
extern "C" const char* zan_diag_summary_json(int sid) {
  static thread_local std::string summary_json;
  summary_json = "{\"kind\":\"unavailable\"}";
  if (frame_log::slot(sid)) frame_log::recorder().status(sid, nullptr, &summary_json);
  return summary_json.c_str();
}
extern "C" int zan_diag_pages(int sid) {
  return frame_log::slot(sid) ? frame_log::recorder().pages(sid) : 0;
}
extern "C" const char* zan_diag_page(int sid, int page) {
  static thread_local std::string text;
  text.clear();
  if (frame_log::slot(sid)) frame_log::recorder().pages(sid, page, &text);
  return text.c_str();
}
extern "C" void zan_diag_save(int sid) {
  if (frame_log::slot(sid)) frame_log::recorder().save(sid);
}
extern "C" void zan_diag_forget(int sid) {
  if (frame_log::slot(sid)) frame_log::recorder().forget(sid);
}


#if defined(_WIN32)
// Kept unexported on Windows so `zan_remote.dll` preserves a strict
// single-symbol (`zan_remote_v1`) export table.
#define ZAN_DIAG_EXPORT
#else
#define ZAN_DIAG_EXPORT __attribute__((visibility("default")))
#endif
extern "C" ZAN_DIAG_EXPORT void zan_diag_setup_v1(const char* path, uint32_t capabilities) {
  frame_log::recorder().setup(path, capabilities);
}
extern "C" ZAN_DIAG_EXPORT void zan_diag_event_v1(const ZanDiagEvent* input) {
  if (!input) return;
  frame_log::EngineEvent event{};
  static_cast<ZanDiagEvent&>(event) = *input;
  if (event.valid()) frame_log::recorder().event(event);
}

extern "C" ZAN_DIAG_EXPORT void zan_diag_child_v1(const ZanDiagEvent* event) {
  if (event && (event->kind == 2 || event->kind == 3)) zan_diag_event_v1(event);
}
extern "C" ZAN_DIAG_EXPORT void zan_diag_heartbeat_v2(const ZanDiagEvent* input, int64_t previous_gap_us, int64_t previous_ack_utc_ms) {
  if (!input || input->kind != 1) return;
  frame_log::EngineEvent event{};
  static_cast<ZanDiagEvent&>(event) = *input;
  event.previous_gap_us = previous_gap_us;
  event.previous_ack_utc_ms = previous_ack_utc_ms;
  if (event.valid()) frame_log::recorder().event(event);
}

namespace frame_log {
inline std::atomic<uint64_t> scene{0};
inline uint64_t steady_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
}
extern "C" ZAN_DIAG_EXPORT void zan_diag_mark_v1(uint32_t action) {
  if (action && action < std::size(frame_log::actions))
    frame_log::scene.store((frame_log::steady_ms() << 8) | action, std::memory_order_relaxed);
}
extern "C" ZAN_DIAG_EXPORT uint32_t zan_diag_action_v1() {
  const auto packed = frame_log::scene.load(std::memory_order_relaxed);
  return frame_log::steady_ms() - (packed >> 8) <= 2000 ? packed & 255 : 0;
}
