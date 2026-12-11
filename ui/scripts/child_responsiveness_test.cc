#include "../packages/frame_log/frame_store.hpp"

#include <cassert>
#include <random>

int main() {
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
  assert(snapshot().find("\"duration_us\":5000000") != std::string::npos);
  assert(snapshot().find("\"duration_basis\":\"browser_reply_receipt\"") != std::string::npos);
  assert(snapshot().find("\"debugger\":\"not_detected_during_observation\"") != std::string::npos);
  event.kind = 3;
  event.sequence = 456;
  event.phase = 4;
  assert(!event.valid());
  event.duration_us = 0;
  store.append(event, utc);
  auto preview = store.snapshot(utc, "1", "macOS", 100, 60, 0, 7, {});
  assert(preview.body.find("\"renderer_hangs\":[{\"utc_ms\":2160000000000,\"action\":\"switch_tab\","
                           "\"observation\":\"interrupted\"}]") != std::string::npos);
  assert(preview.summary.find(" UTC, interrupted, switch_tab") != std::string::npos);
  event.phase = 5;
  assert(!event.valid());
  event.phase = 4;
  event.kind = 1;
  assert(!event.valid());
}
