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
  explicit CrashHeader(const std::filesystem::path& path) : in_(path, std::ios::binary | std::ios::ate) {}

  bool header() {
    const std::streamoff end = in_.tellg();
    if (end < 32) return false;
    size = static_cast<uint64_t>(end);
    std::array<uint32_t, 8> words{};
    if (!read(0, words.data(), 32) || words[0] != 0x504d444d || (words[1] & 0xffff) != 0xa793) return false;
    streams_ = words[2];
    directory_ = words[3];
    seconds = words[5];
    return seconds && (!streams_ || directory_ >= 32) && bounds(directory_, uint64_t(streams_) * 12);
  }

  bool annotations() {
    for (uint32_t i = 0; i < streams_ && i < 128; ++i) {
      std::array<uint32_t, 3> entry{};
      if (!read(directory_ + 12ULL * i, entry.data(), 12)) return false;
      if (entry[0] != 0x43500001) continue;
      std::array<uint32_t, 13> info{};
      if (!entry[2] || entry[1] < 52 || !bounds(entry[2], entry[1]) ||
          !read(entry[2], info.data(), 52)) return false;
      if (info[0] != 1) continue;
      // Crashpad v1 stores (byte size, RVA) pairs for annotations and the module list.
      if (!dictionary(info[9], info[10], false)) return false;
      uint32_t count = 0;
      if (!table(info[11], info[12], 12, count)) return false;
      for (uint32_t j = 0; j < count && j < 512; ++j) {
        std::array<uint32_t, 3> link{};
        if (!read(info[12] + 4ULL + 12ULL * j, link.data(), 12)) return false;
        std::array<uint32_t, 7> module{};
        if (!link[2] || link[1] < 28 || !bounds(link[2], link[1]) ||
            !read(link[2], module.data(), 28)) return false;
        if (module[0] != 1) continue;
        if (!dictionary(module[3], module[4], false) || !dictionary(module[5], module[6], true)) return false;
      }
    }
    return true;
  }

  uint64_t size = 0;
  uint32_t seconds = 0;
  std::string version = "unknown", type = "unknown";

 private:
  bool bounds(uint64_t offset, uint64_t length) const {
    return offset <= size && length <= size - offset;
  }
  bool read(uint64_t offset, void* data, size_t length) {
    if (++reads_ > 2048 || !bounds(offset, length)) return false;
    in_.seekg(static_cast<std::streamoff>(offset));
    return static_cast<bool>(in_.read(static_cast<char*>(data), static_cast<std::streamsize>(length)));
  }
  bool table(uint32_t bytes, uint32_t ptr, uint32_t stride, uint32_t& count) {
    if (!ptr) return bytes == 0;
    if (!bounds(ptr, bytes) || !read(ptr, &count, sizeof(count))) return false;
    const uint64_t needed = 4 + uint64_t(count) * stride;
    // Check the count-derived extent even when only the RVA is populated.
    return (!bytes || needed <= bytes) && bounds(ptr, needed);
  }
  bool value(uint32_t rva, size_t limit, std::string& out) {
    uint32_t length = 0;
    if (!rva || !read(rva, &length, sizeof(length)) || !bounds(rva + 4ULL, length)) return false;
    if (!length || length > limit) return true;
    out.resize(length);
    return read(rva + 4ULL, out.data(), length);
  }
  bool dictionary(uint32_t bytes, uint32_t ptr, bool objects) {
    uint32_t count = 0;
    const uint32_t stride = objects ? 12 : 8;
    if (!table(bytes, ptr, stride, count)) return false;
    for (uint32_t i = 0; i < count && i < 512; ++i) {
      std::array<uint32_t, 3> entry{};
      if (!read(ptr + 4ULL + i * stride, entry.data(), stride)) return false;
      if (objects && entry[1] != 1) continue;  // Annotation::Type::kString.
      std::string key, text;
      if (!value(entry[0], 5, key)) return false;
      if (key != "ver" && key != "ptype") continue;
      if (!value(entry[objects ? 2 : 1], key == "ver" ? 32 : 24, text)) return false;
      if (key == "ver") {
        if (!text.empty() && text.find_first_not_of("0123456789.") == std::string::npos) version = text;
      } else {
        for (const char* allowed : {"browser", "renderer", "gpu-process", "utility", "zygote", "relauncher"})
          if (text == allowed) type = text;
      }
    }
    return true;
  }
  std::ifstream in_;
  uint32_t streams_ = 0, directory_ = 0;
  unsigned reads_ = 0;
};

struct CrashManifest {
  std::string rows;
  size_t count = 0, errors = 0;
  int64_t latest_ms = 0;
  std::string latest_detail;
  std::string latest_process_type;
  std::string latest_version;
  uint64_t latest_size_bytes = 0;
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
      const int64_t day = header.seconds / 86400;
      const bool recent = day > today - 7 && day <= today;
      if (recent && !header.annotations()) { ++result.errors; continue; }
      read_header = true;
      if (!recent) continue;
      const auto size = header.size;
      int64_t at = int64_t(header.seconds) * 1000;
      if (at >= result.latest_ms) {
        result.latest_ms = at;
        result.latest_process_type = header.type;
        result.latest_version = header.version;
        result.latest_size_bytes = size;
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
