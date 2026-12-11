// Exercise the physical seven-slot disk store, including an older generation
// of the same slot. A successful append must survive the next cleanup/export.
#include "../packages/frame_log/frame_store.hpp"
#include <cassert>
#include <random>

namespace {
using namespace frame_log;
class DenyRead {
 public:
  explicit DenyRead(fs::path path) : path_(std::move(path)) {
#ifdef _WIN32
    hold_ = CreateFileW(path_.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    assert(hold_ != INVALID_HANDLE_VALUE);
#else
    assert(!chmod(path_.c_str(), 0000));
#endif
  }
  ~DenyRead() {
#ifdef _WIN32
    assert(CloseHandle(hold_));
#else
    assert(!chmod(path_.c_str(), 0600));
#endif
  }
 private:
  fs::path path_;
#ifdef _WIN32
  HANDLE hold_;
#endif
};

enum class Source { current, previous, last_week };
enum class Retry { append, preview, after_midnight };
size_t occurrences(const std::string& package, int frame) {
  const auto key = "\"frame\":" + std::to_string(frame) + ",";
  size_t count = 0, p = 0;
  while ((p = package.find(key, p)) != std::string::npos) { ++count; p += key.size(); }
  return count;
}
void test_slot(const fs::path& root, Source source, Retry retry) {
  constexpr int64_t today = 22445, ts = today * kDayMs + 100;
  assert(fs::create_directory(root));
  Store store(root);
  auto stamp = source == Source::last_week ? ts - 7 * kDayMs : ts;
  store.append(Frame{stamp, 70, 1, 0, 8989, 8333}, stamp);
  auto dir = root / "Diagnostics" / "v1";
  auto base = "frames-" + std::to_string(today % 7);
  auto active = dir / (base + ".jsonl");
  auto denied = active;
  if (source == Source::previous) {
    denied = dir / (base + "-previous.jsonl");
    fs::rename(active, denied);
    store.append(Frame{ts, 71, 1, 0, 9000, 8333}, ts);
    fs::resize_file(active, kSegmentBytes - 1);
  }
  auto snapshot = [&](int64_t now) { return store.snapshot(now, "1", "OS", 100, 120, 0).body; };
  int64_t now = ts;
  {
    DenyRead lock(denied);
    assert(snapshot(ts).find("\"unreadable_segments\":1") != std::string::npos);
    if (retry == Retry::after_midnight) {
      now += kDayMs;
      store.clean(now / kDayMs);
    }
    assert(fs::exists(denied));
  }
  if (retry == Retry::preview) {
    const auto first = snapshot(now);
    assert(occurrences(first, 70) == (source == Source::last_week ? 0u : 1u));
  }
  store.append(Frame{now, 72, 4, 6, 9001, 8333}, now);
  const auto body = snapshot(now);
  assert(occurrences(body, 72) == 1);
  assert(body.find("\"utc_ms\":" + std::to_string(now) + ",\"frame\":72") != std::string::npos);
  assert(body.find("\"unreadable_segments\":0") != std::string::npos);
  const bool retain_old = source == Source::current ||
                          (source == Source::previous && retry == Retry::after_midnight);
  assert(occurrences(body, 70) == (retain_old ? 1u : 0u));
  assert(occurrences(body, 71) == (source == Source::previous ? 1u : 0u));
  assert(Store(root).snapshot(now, "1", "OS", 100, 120, 0).body == body);
}
}  // namespace
int main() {
#ifndef _WIN32
  if (geteuid() == 0) return 0;  // root bypasses POSIX DAC.
#endif
  auto root = fs::temp_directory_path() / ("zan-recovery-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(root));
  struct Cleanup { fs::path path; ~Cleanup() { fs::remove_all(path); } } cleanup{root};
  int n = 0;
  for (auto source : {Source::current, Source::previous, Source::last_week})
    for (auto retry : {Retry::append, Retry::preview, Retry::after_midnight})
      test_slot(root / std::to_string(++n), source, retry);
}
