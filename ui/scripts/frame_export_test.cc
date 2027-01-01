// Exercise the asynchronous ABI used by the About preview and save button.
#include "../packages/frame_log/desktop.hpp"
#include <cassert>
#include <iostream>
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

static std::string read_text(const frame_log::fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in.is_open());
  return std::string((std::istreambuf_iterator<char>(in)), {});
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
  const std::string preview_json = zan_diag_summary_json(1);
  assert(preview.find("1 slow frame") == 0);
  assert(preview_json.find("\"kind\":\"ready\"") != std::string::npos);
  assert(preview_json.find("\"slow_frames\":1") != std::string::npos);
  assert(preview_json.find("\"ver\":\"0.3.6\"") != std::string::npos);
  assert(preview_json.find("\"os\":\"Test OS\"") != std::string::npos);
  assert(preview_json.find("\"scale\":200,\"hz\":60") != std::string::npos);
  assert(std::string(zan_diag_summary_json(0)) == "{\"kind\":\"unavailable\"}");
  assert(std::string(zan_diag_summary_json(31)) == "{\"kind\":\"unavailable\"}");
  zan_diag_frame(3, 4, 6, 30000, 8333);
  zan_diag_prepare(2, "0.3.6", 5, 150, 120);
  expect_state(2, 1);
  assert(std::string(zan_diag_message(2)).find("2 slow frames") == 0);
  assert(std::string(zan_diag_summary_json(2)).find("\"slow_frames\":2") != std::string::npos);
  zan_diag_save(1);  // cancel native picker
  expect_state(1, 1);
  assert(std::string(zan_diag_summary_json(1)) == preview_json);
  selected = test_root / "bundle.json";
  zan_diag_save(1);
  expect_state(1, 3);
  assert(std::string(zan_diag_message(1)) == "Diagnostics saved.");
  assert(std::string(zan_diag_summary_json(1)) == "{\"kind\":\"saved\"}");
  const std::string content = read_text(selected);
  assert(content.find("\"frame\":2,") != std::string::npos);
  assert(content.find("\"frame\":3,") == std::string::npos);
  assert(content.find("\"display_scale_percent\":200") != std::string::npos);
  assert(preview.find(std::to_string(content.size()) + " bytes") != std::string::npos);
  // Unfinished probes are ignored even when a recovered event enters a busy queue.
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
  e.sequence = 2; e.phase = 2; e.duration_us = 1012000; zan_diag_event_v1(&e);
  { std::lock_guard<std::mutex> guard(gate); block = false; }
  cv.notify_all();
  zan_diag_prepare(4, "1", 1, 100, 60);
  expect_state(4, 1);
  std::string pages;
  assert(zan_diag_pages(4) > 1);
  for (int n = 0; n < zan_diag_pages(4); ++n) pages += zan_diag_page(4, n);
  assert(pages.find("\"duration_lower_us\":256000") == std::string::npos);
  assert(pages.find("\"duration_lower_us\":1012000,\"action\"") != std::string::npos);
  assert(pages.find("\"dropped_since_start\":1") != std::string::npos);
  selected = test_root / "saturated.json";
  zan_diag_save(4); expect_state(4, 3);
  assert(read_text(selected) == pages);
  zan_diag_forget(2);
  expect_state(2, -1);
  assert(std::string(zan_diag_summary_json(2)) == "{\"kind\":\"unavailable\"}");
  // Exercise save_error and read_error summary_json states.
  zan_diag_prepare(5, "1", 1, 100, 60);
  expect_state(5, 1);
  selected = test_root / "missing-dir" / "cannot-save.json";
  zan_diag_save(5);
  expect_state(5, -1);
  assert(std::string(zan_diag_message(5)) == "Could not save the diagnostics file.");
  assert(std::string(zan_diag_summary_json(5)) == "{\"kind\":\"save_error\"}");
  zan_diag_forget(5);
  const auto backup_root = fs::path(test_root.string() + "-away");
  std::error_code ec;
  fs::rename(test_root, backup_root, ec);
  if (ec) {
    std::cerr << "fs::rename(test_root -> backup_root) failed: " << ec.value()
              << " (" << ec.message() << ")\n";
  }
  assert(!ec);
  zan_diag_prepare(6, "1", 1, 100, 60);
  expect_state(6, -1);
  assert(std::string(zan_diag_message(6)) == "Local diagnostics could not be read.");
  assert(std::string(zan_diag_summary_json(6)) == "{\"kind\":\"read_error\"}");
  zan_diag_forget(6);
  ec.clear();
  fs::rename(backup_root, test_root, ec);
  if (ec) {
    std::cerr << "fs::rename(backup_root -> test_root) failed: " << ec.value()
              << " (" << ec.message() << ")\n";
  }
  assert(!ec);
}
