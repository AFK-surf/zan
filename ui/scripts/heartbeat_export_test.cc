#include "../packages/frame_log/frame_store.hpp"
#include <cassert>
#include <cstring>
#include <random>

int main() {
  using namespace frame_log;
  auto root = fs::temp_directory_path() / ("zan-heartbeat-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(root));
  struct Cleanup { fs::path path; ~Cleanup() { fs::remove_all(path); } } cleanup{root};
  Store store(root);
  constexpr int64_t ts = 8640000000;
  EngineEvent event{};
  event.utc_ms = ts;
  event.sequence = 11;
  event.duration_us = 250000;
  event.kind = 1;
  event.phase = 1;
  event.action = 6;
  auto snapshot = [&] { return Store(root).snapshot(ts, "1.2.3", "OS", 200, 60, 0, 1, root); };
  store.append(event, ts);

  assert(snapshot().body.find("\"browser_hangs\":[]") != std::string::npos);
  assert(!event.valid());
  assert(fs::is_empty(root / "Diagnostics" / "v1"));
  event.phase = 2;
  store.append(event, ts);
  assert(snapshot().body.find("\"duration_upper_us\":null") != std::string::npos);
  assert(snapshot().body.find("\"previous_ack_utc_ms\":null") != std::string::npos);
  event.previous_gap_us = 71099;
  event.previous_ack_utc_ms = ts - 73;
  event.frame_count = 1;
  constexpr char id[] = "0123456789ABCDEF0123456789ABCDEF0";
  std::copy(std::begin(id), std::end(id), event.frames[0].build_id);
  event.frames[0].rva = 123;
  store.append(event, ts);
  event.duration_us = 5000123;
  event.phase = 2;
  store.append(event, ts);
  auto frozen = snapshot();
  assert(frozen.summary.find("Latest browser UI hang: 1970-04-11 00:00:00 UTC, at least 5000 ms (up to 5072 ms), open_settings") != std::string::npos);
  assert(frozen.body.find("\"duration_lower_us\":5000123") != std::string::npos);
  assert(frozen.body.find("\"previous_ack_utc_ms\":" + std::to_string(ts - 73)) != std::string::npos);
  assert(frozen.body.find("\"duration_upper_us\":5071222") != std::string::npos);
  assert(frozen.body.find("\"rva\":123") != std::string::npos);
  assert(frozen.body.find("open_settings") != std::string::npos);
  assert(frozen.summary.find("a hang that lasts until the browser exits is not recorded") != std::string::npos);
  assert(frozen.body.find("\"foreground\":true") != std::string::npos);
  assert(frozen.body.find("\"stack_status\":\"sampled\"") != std::string::npos);
  event.sequence = 12;
  event.duration_us = 440000;
  store.append(event, ts);
  auto same_time = snapshot().body;
  assert(same_time.find("\"duration_lower_us\":5000123") != std::string::npos);
  assert(same_time.find("\"duration_lower_us\":440000") != std::string::npos);
  auto disabled = store.snapshot(ts, "1", "OS", 100, 60, 0, 0, root);
  assert(disabled.body.find("\"unavailable\":[\"browser_hangs\",") != std::string::npos);
  assert(disabled.summary.find("historical; currently unavailable") != std::string::npos);
  constexpr char invalid[] = "/Users/Secret/Profile A/Private.dylib";
  std::copy(std::begin(invalid), std::end(invalid), event.frames[0].build_id);
  assert(!event.valid());
  EngineEvent parsed{};
  assert(!EngineEvent::parse(event.row(), parsed));
  assert(!EngineEvent::parse("[1,1,100,1,1,1,9999999999]", parsed));
  // Header, directory, one process and one typed module annotation. Add
  // private strings elsewhere in the dump to catch copying arbitrary bytes.
  fs::create_directory(root / "completed");
  std::array<char, 640> dump{};
  auto word = [&](size_t at, uint32_t v) { std::memcpy(dump.data() + at, &v, sizeof(v)); };
  auto str = [&](size_t at, std::string s) {
    word(at, s.size()); std::memcpy(dump.data() + at + 4, s.data(), s.size());
  };
  word(0, 0x504d444d); word(4, 0xa793); word(8, 1); word(12, 32); word(20, ts / 1000);
  word(32, 0x43500001); word(36, 52); word(40, 64); word(64, 1);
  word(104, 128); word(112, 160);
  word(128, 1); word(132, 320); word(136, 340);
  word(160, 1); word(168, 28); word(172, 192); word(192, 1); word(216, 256);
  word(256, 1); word(260, 380); word(264, 1); word(268, 400);
  str(320, "ver"); str(340, "160.0.8195.19"); str(380, "ptype"); str(400, "renderer");
  str(440, "https://secret.example/private-profile");
  auto path = root / "completed" / "Sensitive Filename.dmp";
  auto write = [&] { std::ofstream(path, std::ios::binary).write(dump.data(), dump.size()); };
  write();
  auto exported = snapshot();
  assert(exported.body.find("\"crash_reports\":[{\"utc_ms\":8640000000,\"version\":\"160.0.8195.19\",\"process_type\":\"renderer\",\"size_bytes\":640}]") != std::string::npos);
  assert(exported.summary.find("Latest crash: 1970-04-11 00:00:00 UTC, renderer, version 160.0.8195.19, 640 bytes") != std::string::npos);
  assert(exported.body.find("secret.example") == std::string::npos);
  assert(exported.body.find("Sensitive Filename") == std::string::npos);
  str(340, "Private profile"); str(400, "secret input"); write();
  assert(snapshot().body.find("\"version\":\"unknown\",\"process_type\":\"unknown\"") != std::string::npos);
  word(20, ts / 1000 - 7 * 86400); write();
  assert(snapshot().body.find("\"crash_reports\":[]") != std::string::npos);
  word(20, ts / 1000 - 6 * 86400); write();
  assert(snapshot().body.find("\"utc_ms\":8121600000") != std::string::npos);
  auto inaccessible = root / "completed" / "other.dmp";
  std::ofstream(inaccessible).put('x');
  assert(snapshot().body.find("\"crash_manifest_status\":\"partial\"") != std::string::npos);
  fs::remove(path);
  assert(snapshot().body.find("\"crash_manifest_status\":\"unavailable\"") != std::string::npos);
  fs::remove(inaccessible);
  assert(snapshot().body.find("\"crash_manifest_status\":\"complete\"") != std::string::npos);
  store.clean(ts / kDayMs + 7);
  assert(fs::is_empty(root / "Diagnostics" / "v1"));
}
