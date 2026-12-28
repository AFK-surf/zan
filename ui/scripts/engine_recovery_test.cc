#include "../packages/frame_log/frame_store.hpp"
#include <cassert>
#include <random>

int main() {
  using namespace frame_log;
#ifndef _WIN32
  if (geteuid() == 0) return 0;
#endif
  const int64_t today = 101 * kDayMs, old = today - 7 * kDayMs;
  auto root = fs::temp_directory_path() / ("zan-recover-engine-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(root));
  struct Cleanup { fs::path path; ~Cleanup() { fs::remove_all(path); } } cleanup{root};
  Store store(root);
  EngineEvent e{};
  e.utc_ms = old; e.sequence = 1; e.kind = 1; e.phase = 2; e.duration_us = 500000;
  store.append(e, old);
  auto file = root / "Diagnostics" / "v1" / "engine-3.jsonl";
#ifdef _WIN32
  auto hold = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  assert(hold != INVALID_HANDLE_VALUE);
#else
  assert(!chmod(file.c_str(), 0000));
#endif
  auto snap = [&] { return store.snapshot(today, "1", "OS", 100, 60, 0, 1, {}).body; };
  assert(snap().find("\"unreadable_segments\":1") != std::string::npos);
#ifdef _WIN32
  assert(CloseHandle(hold));
#else
  assert(!chmod(file.c_str(), 0600));
#endif
  e.utc_ms = today; e.sequence = 2; e.duration_us = 900000;
  store.append(e, today);
  assert(snap().find("\"duration_lower_us\":900000") != std::string::npos);
  assert(snap().find("\"duration_lower_us\":500000") == std::string::npos);
  store.append(Frame{today, 45, 1, 2, 20000, 10000}, today);
  assert(fs::create_directory(file.parent_path() / "engine-4.jsonl"));
  auto partial = snap();
  assert(partial.find("\"frame\":45") != std::string::npos);
  assert(partial.find("\"unreadable_segments\":1") != std::string::npos);
}
