// The two shipping desktop hosts are macOS and Windows. Keep headless UI tests linkable.
#include "desktop.hpp"
namespace frame_log {
fs::path user_data_dir() { return {}; }
fs::path choose_destination(int) { return {}; }
std::string os_version() { return "Linux"; }
bool save_atomically(const fs::path&, const std::string&) { return false; }
}

extern "C" double zan_diag_display_hz(int) { return 0; }
