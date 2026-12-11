#include "../packages/frame_log/frame_store.hpp"
#include "chrome/browser/ui/zan/zan_child_interval.h"

#include <cassert>
#include <random>

int main() {
  using zan::ChildInterval;
  using Change = ChildInterval::Change;
  constexpr int64_t start = 1000000;
  ChildInterval short_request;
  short_request.Sent(start, 1234);
  short_request.Received(start + 2200000);
  assert(short_request.Observe(start + 3400000) == Change::kNone);
  assert(short_request.duration_us() == 2200000);
  ChildInterval hidden;
  hidden.Sent(start, 1234);
  assert(hidden.Observe(start + 1000000) == Change::kNone);
  assert(hidden.EndObservation(start + 1100000) == Change::kNone);  // hidden
  // Shown again 850 ms later. The old request can never be rearmed.
  hidden.Received(start + 3010000);
  assert(hidden.Observe(start + 3010000) == Change::kNone);
  ChildInterval late;
  late.Sent(start, 5678);
  assert(late.Observe(start + 2999999) == Change::kNone);
  assert(late.Observe(start + 3000000) == Change::kNone);
  assert(late.Observe(start + 4000000) == Change::kNone);
  late.Received(start + 4150000);
  assert(late.Observe(start + 5100000) == Change::kResponded);
  assert(late.duration_us() == 4150000 && late.utc_ms() == 5678);
  assert(late.Interrupt() == Change::kNone);
  ChildInterval removed;
  removed.Sent(start, 5678);
  assert(removed.Observe(start + 3300000) == Change::kNone);
  assert(removed.EndObservation(start + 3410000) == Change::kInterrupted);
  assert(removed.duration_us() == 3300000);
  assert(removed.EndObservation(start + 3410000) == Change::kNone);
  ChildInterval confirmed_exit;
  confirmed_exit.Sent(start, 5678);
  assert(confirmed_exit.Observe(start + 3300000) == Change::kNone);
  assert(confirmed_exit.EndObservation(start + 3400000, true) == Change::kExited);
  ChildInterval replied_before_hide;
  replied_before_hide.Sent(start, 5678);
  replied_before_hide.Received(start + 3100000);
  assert(replied_before_hide.EndObservation(start + 3300000) == Change::kResponded);
  assert(replied_before_hide.duration_us() == 3100000);
  ChildInterval dropped;
  dropped.Sent(start, 1234);
  dropped.Disconnected();
  assert(dropped.Observe(start + 3500000) == Change::kNone);

  using namespace frame_log;
  const auto root = fs::temp_directory_path() /
                    ("zan-child-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(root));
  struct Cleanup {
    fs::path dir;
    ~Cleanup() { fs::remove_all(dir); }
  } cleanup{root};
  Store store(root);
  constexpr int64_t utc = kDayMs * 25000;
  auto snapshot = [&] {
    return store.snapshot(utc, "1", "macOS", 100, 60, 0, 7, {}).body;
  };
  EngineEvent event{};
  event.sequence = 123;
  event.utc_ms = utc;
  event.duration_us = 3100000;
  event.kind = 2;
  event.action = 1;
  event.phase = 1;
  store.append(event, utc);
  assert(!event.valid());
  assert(snapshot().find("\"gpu_hangs\":[]") != std::string::npos);
  event.phase = 2;
  event.duration_us = 5000000;
  store.append(event, utc);
  assert(snapshot().find("\"gpu_hangs\":[{\"utc_ms\":2160000000000,\"duration_"
                         "us\":5000000,\"action\":\"switch_"
                         "tab\",\"duration_basis\":\"browser_reply_receipt\",\"observation\":\"responded\"}]") !=
         std::string::npos);
  event.kind = 3;
  event.sequence = 456;
  event.phase = 4;
  store.append(event, utc);
  assert(snapshot().find(
             "\"renderer_hangs\":[{\"utc_ms\":2160000000000,\"duration_us\":"
             "5000000,\"action\":\"switch_tab\","
             "\"duration_basis\":\"last_browser_observation\",\"observation\":\"interrupted\"}]") != std::string::npos);
  event.phase = 5;
  store.append(event, utc);
  assert(snapshot().find("\"observation\":\"exited\"") != std::string::npos);
  event.kind = 1;
  assert(!event.valid());
}
