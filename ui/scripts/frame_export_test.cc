// Exercise the asynchronous ABI used by the About preview and save button.
#include "../packages/frame_log/desktop.hpp"
#include <cassert>
#include <random>

namespace frame_log {
fs::path test_root, selected;
std::mutex gate;
std::condition_variable cv;
bool block = false, entered = false;
fs::path user_data_dir() { return test_root; }
fs::path choose_destination(int) { return selected; }
std::string os_version() {
  std::unique_lock<std::mutex> guard(gate);
  entered = true;
  cv.notify_all();
  cv.wait(guard, [] { return !block; });
  return "Test OS";
}
bool save_atomically(const fs::path& path, const std::string& body) {
  std::ofstream out(path, std::ios::binary);
  out << body;
  return static_cast<bool>(out);
}
}

static void expect_state(int sid, int expected) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(6);
  while (zan_diag_state(sid) != expected && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  assert(zan_diag_state(sid) == expected);
}

int main() {
  using namespace frame_log;
  test_root = fs::temp_directory_path() / ("zan-export-" + std::to_string(std::random_device{}()) +
                                           "-" + std::to_string(std::random_device{}()));
  assert(fs::create_directory(test_root));
  struct Cleanup { ~Cleanup() { fs::remove_all(test_root); } } cleanup;
  zan_diag_start();
  zan_diag_frame(1, 1, 1, 10000, 16667);
  zan_diag_frame(2, 3, 2, 28000, 16667);
  zan_diag_prepare(1, "0.3.6", 5, 200, 60);
  expect_state(1, 1);
  const std::string preview = zan_diag_message(1);
  assert(preview.find("1 slow frame") == 0);
  zan_diag_frame(3, 4, 6, 30000, 8333);
  zan_diag_prepare(2, "0.3.6", 5, 150, 120);
  expect_state(2, 1);
  assert(std::string(zan_diag_message(2)).find("2 slow frames") == 0);
  zan_diag_save(1);  // cancel native picker
  expect_state(1, 1);
  selected = test_root / "bundle.json";
  zan_diag_save(1);
  expect_state(1, 3);
  std::ifstream in(selected, std::ios::binary);
  std::string content((std::istreambuf_iterator<char>(in)), {});
  assert(content.find("\"frame\":2,") != std::string::npos);
  assert(content.find("\"frame\":3,") == std::string::npos);
  assert(content.find("\"display_scale_percent\":200") != std::string::npos);
  assert(preview.find(std::to_string(content.size()) + " bytes") != std::string::npos);
  // A pending for each interval is already on disk before the writer blocks.
  ZanDiagEvent e{};
  e.utc_ms = now_ms(); e.sequence = 1; e.kind = 1; e.phase = 1; e.duration_us = 256000;
  zan_diag_event_v1(&e);
  e.sequence = 2; zan_diag_event_v1(&e);
  {
    std::lock_guard<std::mutex> guard(gate);
    block = true; entered = false;
  }
  zan_diag_prepare(3, "1", 1, 100, 60);
  {
    std::unique_lock<std::mutex> guard(gate);
    assert(cv.wait_for(guard, std::chrono::seconds(5), [] {return entered;}));
  }
  for (int i = 0; i < 257; ++i) zan_diag_frame(20 + i, 1, 1, 20000, 10000);
  e.sequence = 1; e.phase = 3; zan_diag_event_v1(&e);
  e.sequence = 2; e.phase = 2; e.duration_us = 1012000; zan_diag_event_v1(&e);
  { std::lock_guard<std::mutex> guard(gate); block = false; }
  cv.notify_all();
  zan_diag_prepare(4, "1", 1, 100, 60);
  expect_state(4, 1);
  std::string pages;
  assert(zan_diag_pages(4) > 1);
  for (int n = 0; n < zan_diag_pages(4); ++n) pages += zan_diag_page(4, n);
  assert(pages.find("\"duration_us\":256000") == std::string::npos);
  assert(pages.find("\"duration_us\":1012000,\"recovered\":true") != std::string::npos);
  assert(pages.find("\"dropped_since_start\":1") != std::string::npos);
  selected = test_root / "saturated.json";
  zan_diag_save(4); expect_state(4, 3);
  std::ifstream saved(selected, std::ios::binary);
  assert(std::string(std::istreambuf_iterator<char>(saved), {}) == pages);
  zan_diag_forget(2);
  expect_state(2, -1);
}
