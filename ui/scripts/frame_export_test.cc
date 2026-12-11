// Exercise the asynchronous ABI used by the About preview and save button.
#include "../packages/frame_log/desktop.hpp"
#include <cassert>
#include <random>

namespace frame_log {
fs::path test_root, selected;
fs::path user_data_dir() { return test_root; }
fs::path choose_destination(int) { return selected; }
std::string os_version() { return "Test OS"; }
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
  zan_diag_forget(2);
  expect_state(2, -1);
}
