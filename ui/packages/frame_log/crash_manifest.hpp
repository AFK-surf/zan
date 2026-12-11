// Bounded random-access reads of the MDMP header and Crashpad annotation
// directories. Skip all memory, names, stacks and unrecognized annotation values.
#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

namespace frame_log {
class CrashHeader {
 public:
  explicit CrashHeader(const std::filesystem::path& path) : in_(path, std::ios::binary) {}
  uint32_t word(uint64_t offset) {
    uint32_t n = 0;
    if (!in_.is_open() || ++reads_ > 2048 || offset > UINT32_MAX) return 0;
    in_.clear();
    in_.seekg(static_cast<std::streamoff>(offset));
    return in_.read(reinterpret_cast<char*>(&n), sizeof(n)) ? n : 0;
  }
  std::string value(uint32_t rva, size_t limit) {
    auto n = word(rva);
    if (!rva || !n || n > limit) return {};
    std::string s(n, '\0');
    return in_.read(s.data(), n) ? s : std::string();
  }
  void field(const std::string& key, uint32_t value_rva) {
    if (key == "ver") {
      auto v = value(value_rva, 32);
      if (!v.empty() && v.find_first_not_of("0123456789.") == std::string::npos) version = v;
    } else if (key == "ptype") {
      auto p = value(value_rva, 24);
      for (const char* allowed : {"browser", "renderer", "gpu-process", "utility", "zygote", "relauncher"})
        if (p == allowed) type = p;
    }
  }
  void dictionary(uint32_t ptr, bool objects) {
    if (!ptr) return;
    const auto count = word(ptr);
    if (count > 512) return;
    for (uint32_t i = 0; i < count && reads_ < 2048; ++i) {
      const uint64_t row = uint64_t(ptr) + 4 + i * (objects ? 12u : 8u);
      if (objects && word(row + 4) != 1) continue;  // Annotation::Type::kString.
      const auto key = value(word(row), 5);
      if (key == "ver" || key == "ptype") field(key, word(row + (objects ? 8 : 4)));
    }
  }
  bool header() {
    if (word(0) != 0x504d444d || (word(4) & 0xffff) != 0xa793) return false;
    seconds = word(20);
    return seconds != 0;
  }
  void annotations() {
    const uint32_t streams = word(8), directory = word(12);
    for (uint32_t i = 0; i < streams && i < 128; ++i) {
      const uint64_t row = uint64_t(directory) + 12 * i;
      if (word(row) != 0x43500001 || word(row + 4) < 52) continue;
      const uint64_t info = word(row + 8);
      if (word(info) != 1) continue;
      dictionary(word(info + 40), false);
      const uint64_t modules = word(info + 48);
      const auto count = modules ? word(modules) : 0;
      for (uint32_t j = 0; j < count && j < 512 && reads_ < 2048; ++j) {
        const uint64_t link = modules + 4 + j * 12;
        if (word(link + 4) < 28) continue;
        const uint64_t module = word(link + 8);
        if (word(module) != 1) continue;
        dictionary(word(module + 16), false);
        dictionary(word(module + 24), true);
      }
    }
  }
  uint32_t seconds = 0;
  std::string version = "unknown", type = "unknown";
 private:
  std::ifstream in_;
  unsigned reads_ = 0;
};

struct CrashManifest {
  std::string rows;
  size_t count = 0, errors = 0;
  int64_t latest_ms = 0;
  std::string latest_detail;
  bool available = false, truncated = false;
  const char* status() const {
    if (!available) return "unavailable";
    if (errors) return "partial";
    return truncated ? "truncated" : "complete";
  }
};
inline CrashManifest crash_manifest(const std::filesystem::path& root, int64_t today) {
  namespace fs = std::filesystem;
  CrashManifest result;
  if (root.empty() || !fs::is_directory(fs::symlink_status(root))) return result;
  size_t visited = 0;
  bool opened_directory = false, read_header = false;
  for (const auto* area : {"completed", "pending", "reports"}) {
    std::error_code ec;
    auto dir = root / area;
    if (!fs::is_directory(fs::symlink_status(dir, ec))) {
      if (ec && ec != std::errc::no_such_file_or_directory) ++result.errors;
      continue;
    }
    fs::directory_iterator it(dir, ec), end;
    if (ec) { ++result.errors; continue; }
    opened_directory = true;
    for (; it != end; it.increment(ec)) {
      if (ec) break;
      if (++visited > 512 || result.count == 256) { result.truncated = true; break; }
      if (it->path().extension() != ".dmp") continue;
      std::error_code error;
      if (!fs::is_regular_file(it->symlink_status(error))) {
        if (error) ++result.errors;
        continue;
      }
      CrashHeader header(it->path());
      if (!header.header()) { ++result.errors; continue; }
      read_header = true;
      const int64_t day = header.seconds / 86400;
      if (day <= today - 7 || day > today) continue;
      const auto size = it->file_size(error);
      if (error) { ++result.errors; continue; }
      header.annotations();
      int64_t at = int64_t(header.seconds) * 1000;
      if (at >= result.latest_ms) {
        result.latest_ms = at;
        result.latest_detail = header.type + ", version " + header.version + ", " + std::to_string(size) + " bytes";
      }
      if (result.count++) result.rows += ',';
      result.rows += "{\"utc_ms\":" + std::to_string(int64_t(header.seconds) * 1000) +
        ",\"version\":\"" + header.version + "\",\"process_type\":\"" + header.type +
        "\",\"size_bytes\":" + std::to_string(size) + "}";
    }
    if (ec) ++result.errors;
    if (result.truncated) break;
  }
  result.available = opened_directory && (!result.errors || read_header);
  return result;
}
}  // namespace frame_log
