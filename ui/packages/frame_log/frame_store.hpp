// Each day owns two bounded JSONL segments. Rows contain integers only, even on disk.
// The reader checks all fields and reconstructs JSON rather than copying log contents.
#pragma once
#include "frame_access.hpp"
#include <set>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <stdexcept>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace frame_log {
namespace fs = std::filesystem;
using Clock = std::chrono::system_clock;
constexpr int64_t kDayMs = 86400000;
constexpr size_t kSegmentBytes = (4 * 1024 * 1024) / 14;
constexpr size_t kQueueLimit = 256;

inline int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      Clock::now().time_since_epoch()).count();
}

constexpr const char* surfaces[] = {"unknown", "sidebar", "command_panel", "menu", "settings", "new_tab", "toast", "address_bar", "tab_search"};
constexpr const char* actions[] = {"unknown", "switch_tab", "open_menu", "close_menu", "resize_sidebar",
                                  "external_link", "open_settings", "command_panel", "resize_window", "startup"};

// [epoch ms, frame ordinal, surface, action, work us, budget us]; schema v1.
struct Frame {
  int64_t at, seq;
  int surface, action, work, budget;

  bool valid() const {
    return at > 0 && seq > 0 && surface >= 0 && surface < static_cast<int>(std::size(surfaces)) && action >= 0 && action < static_cast<int>(std::size(actions)) &&
           budget > 0 && work > budget;
  }
  std::string row() const {
    return "[" + std::to_string(at) + "," + std::to_string(seq) + "," + std::to_string(surface) +
           "," + std::to_string(action) + "," + std::to_string(work) + "," + std::to_string(budget) + "]";
  }
  static bool parse(const std::string& line, Frame& frame) {
    if (line.empty() || line.size() > 120) return false;
    std::istringstream in(line);
    char a, b, c, d, e, f, g;
    if (!(in >> a >> frame.at >> b >> frame.seq >> c >> frame.surface >> d >> frame.action
             >> e >> frame.work >> f >> frame.budget >> g)) return false;
    return in.peek() == EOF && a == '[' && b == ',' && c == ',' && d == ',' && e == ',' &&
           f == ',' && g == ']' && frame.valid();
  }
  std::string json() const {
    return "{\"utc_ms\":" + std::to_string(at) + ",\"frame\":" + std::to_string(seq) +
           ",\"surface\":\"" + surfaces[surface] + "\",\"action\":\"" + actions[action] +
           "\",\"duration_us\":" + std::to_string(work) + ",\"budget_us\":" + std::to_string(budget) +
           ",\"over_us\":" + std::to_string(work - budget) + "}";
  }
};

inline bool safe_version(const std::string& value) {
  return !value.empty() && value.size() <= 32 &&
         value.find_first_not_of("0123456789.") == std::string::npos;
}

struct Snapshot {
  std::string body, summary;
};

class Store {
 public:
  explicit Store(fs::path data) : root_(std::move(data)) {}

  void clean(int64_t today) {
    if (root_.empty() || !fs::is_directory(root_)) throw std::runtime_error("root");
    unreadable_.clear();
    auto dir = root_;
    for (const auto* component : {"Diagnostics", "v1"}) {
      dir /= component;
      private_path(dir, true, fs::exists(fs::symlink_status(dir)));
    }
    for (int slot = 0; slot < 7; ++slot) {
      for (bool older : {false, true}) {
        auto p = path(slot, older);
        inspect(p, slot, today);
      }
    }
    cleaned_day_ = today;
  }

  void append(const Frame& frame, int64_t now) {
    const auto today = now / kDayMs;
    if (today != cleaned_day_) clean(today);
    const auto day = frame.at / kDayMs;
    if (!frame.valid() || day <= today - 7 || day > today) return;
    auto p = path(day % 7, false);
    auto row = frame.row() + "\n";
    bool exists = regular(p);
    if (unreadable_.count(p)) {
      const auto state = inspect(p, day % 7, today);
      if (state == Segment::unreadable) throw std::runtime_error("unreadable");
      exists = state == Segment::usable;
    }
    bool repair = false;
    if (exists && fs::file_size(p) > 0) {
      std::ifstream tail(p, std::ios::binary);
      char last;
      if (!tail.seekg(-1, std::ios::end).get(last)) throw std::runtime_error("tail");
      repair = last != '\n';
    }
    if (exists && fs::file_size(p) + row.size() + repair > kSegmentBytes) {
      auto older = path(day % 7, true);
      const auto previous = inspect(older, day % 7, today);
      if (previous == Segment::unreadable) throw std::runtime_error("unreadable");
      if (previous == Segment::usable) fs::remove(older);
      fs::rename(p, older);
      exists = repair = false;
    }
    if (!exists) private_path(p, false, false);
    std::ofstream out(p, std::ios::binary | std::ios::app);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    if (repair) out.put('\n');
    out << row;
    out.close();
  }

  Snapshot snapshot(int64_t now, const std::string& version, const std::string& os,
                    int scale, int hz, uint64_t dropped) {
    const auto today = now / kDayMs;
    clean(today);
    std::string rows;
    size_t count = 0;
    int64_t first = 0, last = 0;
    for (auto day = today - 6; day <= today; ++day) {
      for (bool older : {true, false}) {
        auto p = path(day % 7, older);
        if (!regular(p) || unreadable_.count(p)) continue;
        std::ifstream in(p, std::ios::binary);
        if (!in) { unreadable_.insert(p); continue; }
        std::string line;
        while (std::getline(in, line)) {
          Frame frame{};
          if (!Frame::parse(line, frame) || frame.at / kDayMs != day) continue;
          if (count++) rows += ',';
          rows += frame.json();
          if (!first || first > frame.at) first = frame.at;
          last = std::max(last, frame.at);
        }
        if (in.bad()) unreadable_.insert(p);
      }
    }
    const std::string ver = safe_version(version) ? version : "unknown";
    std::string body = "{\"schema\":1,\"captured_utc_ms\":" + std::to_string(now) +
        ",\"environment\":{\"zan_version\":\"" + ver + "\",\"os\":\"" + os +
        "\",\"display_scale_percent\":" + std::to_string(scale) + ",\"display_hz\":" + std::to_string(hz) +
        "},\"dropped_since_start\":" + std::to_string(dropped) +
        ",\"unreadable_segments\":" + std::to_string(unreadable_.size()) +
        ",\"unavailable\":[\"browser_hangs\",\"gpu_hangs\",\"renderer_hangs\",\"crash_reports\"],\"slow_frames\":[" +
        rows + "]}\n";
    auto utc_day = [](int64_t at) {
      auto stamp = static_cast<time_t>(at / 1000);
      std::tm utc{};
#if defined(_WIN32)
      if (gmtime_s(&utc, &stamp) != 0) return std::string("unknown");
#else
      if (!gmtime_r(&stamp, &utc)) return std::string("unknown");
#endif
      char text[16]{};
      std::strftime(text, sizeof(text), "%Y-%m-%d", &utc);
      return std::string(text);
    };
    std::string summary = std::to_string(count) + (count == 1 ? " slow frame" : " slow frames");
    if (count) summary += " (" + utc_day(first) + " to " + utc_day(last) + " UTC)";
    summary += ". Each entry includes time, surface, action, frame duration and budget. Zan " + ver + ", " + os + ", " + std::to_string(scale) + "%, " +
               (hz > 0 ? std::to_string(hz) + " Hz" : "refresh rate unavailable") + ". " + std::to_string(body.size()) + " bytes.";
    if (dropped) summary += " Dropped since launch: " + std::to_string(dropped) + ".";
    summary += " Browser, GPU, renderer hangs and crash reports are unavailable on this engine.";
    if (!unreadable_.empty()) summary += " Unreadable segments: " + std::to_string(unreadable_.size()) + ".";
    summary += " Zan does not upload or send these records. Records stay in your Zan data directory. The export is saved where you choose.";
    return {std::move(body), std::move(summary)};
  }

 private:
  fs::path path(int slot, bool older) const {
    return root_ / "Diagnostics" / "v1" /
        ("frames-" + std::to_string(slot) + (older ? "-previous.jsonl" : ".jsonl"));
  }
  static bool regular(const fs::path& p) {
    auto type = fs::symlink_status(p).type();
    if (type == fs::file_type::not_found) return false;
    if (type != fs::file_type::regular) throw std::runtime_error("file");
    return true;
  }
  enum class Segment { absent, usable, unreadable };
  // Cleanup and recovery classify the same day slot before permitting a write.
  Segment inspect(const fs::path& p, int slot, int64_t today) {
    try {
      if (!regular(p)) {
        unreadable_.erase(p);
        return Segment::absent;
      }
      private_path(p, false, true);
      std::ifstream in(p, std::ios::binary);
      if (!in.is_open()) throw std::runtime_error("read");
      Frame first{};
      std::string line;
      bool valid = false;
      if (fs::file_size(p) <= kSegmentBytes) {
        while (std::getline(in, line)) {
          if (Frame::parse(line, first)) { valid = true; break; }
        }
      }
      if (in.bad() || (in.fail() && !in.eof())) throw std::runtime_error("read");
      in.close();
      const auto day = first.at / kDayMs;
      if (!valid || day > today || day <= today - 7 || day % 7 != slot) {
        fs::remove(p);
        unreadable_.erase(p);
        return Segment::absent;
      }
      unreadable_.erase(p);
      return Segment::usable;
    } catch (const std::exception&) {
      unreadable_.insert(p);
      return Segment::unreadable;
    }
  }
  fs::path root_;
  std::set<fs::path> unreadable_;
  int64_t cleaned_day_ = -1;
};
}  // namespace frame_log
