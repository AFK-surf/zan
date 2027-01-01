// Each day owns two bounded JSONL segments. Rows contain integers only, even on disk.
// The reader checks all fields and reconstructs JSON rather than copying log contents.
#pragma once
#include "frame_access.hpp"
#include <set>
#include "engine_event.hpp"
#include "remote_event.hpp"
#include "crash_manifest.hpp"
#include <map>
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
#include <string_view>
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

inline std::string json_string(std::string_view value) {
  auto hex_digit = [](unsigned v) -> char {
    return static_cast<char>(v < 10 ? ('0' + v) : ('a' + (v - 10)));
  };
  std::string out;
  out.reserve(value.size() + 2);
  out.push_back('"');
  for (const unsigned char c : value) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out.push_back(hex_digit((c >> 4) & 0x0f));
          out.push_back(hex_digit(c & 0x0f));
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out.push_back('"');
  return out;
}

struct Snapshot {
  std::string body, summary, summary_json;
  std::vector<size_t> starts;
  Snapshot(std::string json, std::string description, std::string summary_data = {})
      : body(std::move(json)),
        summary(std::move(description)),
        summary_json(std::move(summary_data)),
        starts{0} {
    // The encoder emits only numeric fields and bounded, allowlisted ASCII
    // strings. Page breaks are JSON separators, never inside strings or numbers.
    bool quoted = false;
    for (size_t i = 0; i + 1 < body.size(); ++i) {
      if (body[i] == '"') quoted = !quoted;
      if (!quoted && body[i] == ',' && i - starts.back() >= 512) starts.push_back(i + 1);
    }
  }
  std::string contents(size_t page) const {
    if (page >= starts.size()) return {};
    auto end = page + 1 < starts.size() ? starts[page + 1] : body.size();
    return body.substr(starts[page], end - starts[page]);
  }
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
    clean_set<Frame>("frames", today);
    clean_set<EngineEvent>("engine", today);
    clean_set<RemoteEvent>("remote", today);
    cleaned_day_ = today;
  }

  void append(const Frame& frame, int64_t now) { append_to("frames", frame, frame.at, now); }
  void append(const RemoteEvent& e, int64_t now) { append_to("remote", e, e.at, now); }
  void append(const EngineEvent& e, int64_t now) { append_to("engine", e, e.utc_ms, now); }

  Snapshot snapshot(int64_t now, const std::string& version, const std::string& os,
                    int scale, int hz, uint64_t dropped, uint32_t capabilities = 0,
                    const fs::path& crash_dir = {}) {
    const auto today = now / kDayMs;
    clean(today);
    std::string rows;
    size_t count = 0;
    int64_t first = 0, last = 0;
    for (auto day = today - 6; day <= today; ++day) {
      for (bool older : {true, false}) {
        auto p = path("frames", day % 7, older);
        if (unreadable_.count(p) || !regular(p)) continue;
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
    std::string remote;
    for (auto day = today - 6; day <= today; ++day) {
      for (bool older : {true, false}) {
        auto p = path("remote", day % 7, older);
        if (unreadable_.count(p) || !regular(p)) continue;
        std::ifstream in(p, std::ios::binary);
        if (!in) { unreadable_.insert(p); continue; }
        std::string line;
        while (std::getline(in, line)) {
          RemoteEvent e{};
          if (!RemoteEvent::parse(line, e) || e.at / kDayMs != day || !e.kind) continue;
          if (!remote.empty()) remote += ',';
          remote += e.json();
        }
        if (in.bad()) unreadable_.insert(p);
      }
    }
    struct Entry {
      uint32_t kind, action;
      int64_t duration, upper;
      std::string json;
    };
    std::map<std::pair<int64_t, uint64_t>, Entry> events;
    for (auto day = today - 6; day <= today; ++day) {
      for (bool older : {true, false}) {
        auto p = path("engine", day % 7, older);
        if (unreadable_.count(p) || !regular(p)) continue;
        std::ifstream input(p, std::ios::binary);
        if (!input) { unreadable_.insert(p); continue; }
        std::string line;
        while (std::getline(input, line)) {
          EngineEvent e{};
          if (!EngineEvent::parse(line, e) || e.utc_ms / kDayMs != day) continue;
          auto key = std::make_pair(e.utc_ms, e.sequence);
          events[key] = {e.kind - 1, e.action, e.phase == 4 ? -1 : e.duration_us,
              e.previous_gap_us >= 0 ? e.duration_us + e.previous_gap_us : -1,
              e.json(actions[e.action])};
        }
        if (input.bad()) unreadable_.insert(p);
      }
    }
    std::array<std::string, 3> hangs;
    std::array<size_t, 3> counts{};
    std::array<decltype(events)::const_iterator, 3> latest{events.end(), events.end(), events.end()};
    for (auto it = events.begin(); it != events.end(); ++it) {
      const auto& [i, action, duration, upper, json] = it->second;
      latest[i] = it;
      if (counts[i]++) hangs[i] += ',';
      hangs[i] += json;
    }
    CrashManifest crashes;
    try { crashes = crash_manifest(crash_dir, today); }
    catch (const fs::filesystem_error&) {}
    std::string missing, classes, details;
    auto category = [&](const char* key, const char* label, bool available, size_t n, const std::string& data) {
      if (available || n) classes += ",\"" + std::string(key) + "\":[" + data + "]";
      if (!available) {
        if (!missing.empty()) missing += ',';
        missing += "\"" + std::string(key) + "\"";
      }
      details += " " + std::string(label) + ": " + (available || n ? std::to_string(n) : "unavailable");
      if (n && !available) details += " (historical; currently unavailable)";
      details += ".";
    };
    category("browser_hangs", "Recovered browser UI hangs (queue delay bounds, action and stack; a hang that lasts until the browser exits is not recorded)", capabilities & 1, counts[0], hangs[0]);
    category("gpu_hangs", "GPU probes (late reply including IPC, or interrupted without duration)", capabilities & 2, counts[1], hangs[1]);
    category("renderer_hangs", "Renderer probes (late reply including IPC, or interrupted without duration)", capabilities & 4, counts[2], hangs[2]);
    if ((capabilities & 6) || counts[1] || counts[2]) details += " A timed child reply means no debugger was detected during observation.";
    category("crash_reports", "Crash reports (time, version, process type and bytes)", crashes.available,
             crashes.count, crashes.rows);
    if (crashes.errors) details += " Crash inventory read errors: " + std::to_string(crashes.errors) + ".";
    if (crashes.truncated) details += " Scan limit reached (512 entries or 256 recent reports).";
    if (!remote.empty()) classes += ",\"remote_diagnostics\":[" + remote + "]";
    const std::string ver = safe_version(version) ? version : "unknown";
    std::string body = "{\"schema\":1,\"captured_utc_ms\":" + std::to_string(now) +
        ",\"environment\":{\"zan_version\":\"" + ver + "\",\"os\":\"" + os +
        "\",\"display_scale_percent\":" + std::to_string(scale) + ",\"display_hz\":" + std::to_string(hz) +
        "},\"dropped_since_start\":" + std::to_string(dropped) +
        ",\"unreadable_segments\":" + std::to_string(unreadable_.size()) +
        ",\"unavailable\":[" + missing + "]" + classes +
        ",\"crash_manifest_status\":\"" + crashes.status() + "\",\"crash_read_errors\":" + std::to_string(crashes.errors) +
        ",\"crash_manifest_truncated\":" + (crashes.truncated ? "true" : "false") +
        ",\"slow_frames\":[" + rows + "]}\n";
    auto utc_date = [](int64_t at, bool with_time) {
      auto stamp = static_cast<time_t>(at / 1000);
      std::tm utc{};
#if defined(_WIN32)
      if (gmtime_s(&utc, &stamp) != 0) return std::string("unknown");
#else
      if (!gmtime_r(&stamp, &utc)) return std::string("unknown");
#endif
      char text[32]{};
      std::strftime(text, sizeof(text), with_time ? "%Y-%m-%d %H:%M:%S" : "%Y-%m-%d", &utc);
      return std::string(text);
    };
    const char* const labels[] = {"browser UI", "GPU", "renderer"};
    for (size_t i = 0; i < latest.size(); ++i) {
      if (latest[i] == events.end()) continue;
      const auto& [key, event] = *latest[i];
      details += " Latest " + std::string(labels[i]) + (i == 0 ? " hang: " : " probe: ") + utc_date(key.first, true) +
          " UTC, ";
      if (event.duration < 0) details += "interrupted";
      else details += (i == 0 ? std::string("at least ") : "") + std::to_string(event.duration / 1000) + " ms";
      if (i == 0) details += event.upper >= 0 ? " (up to " + std::to_string((event.upper / 1000) + (event.upper % 1000 != 0)) + " ms)" : " (upper bound unavailable)";
      details += ", " + std::string(actions[event.action]) + ".";
    }
    if (crashes.latest_ms) details += " Latest crash: " + utc_date(crashes.latest_ms, true) + " UTC, " + crashes.latest_detail + ".";
    std::string summary = std::to_string(count) + (count == 1 ? " slow frame" : " slow frames");
    if (count) summary += " (" + utc_date(first, false) + " to " + utc_date(last, false) + " UTC)";
    summary += ". Each entry includes time, surface, action, frame duration and budget. Zan " + ver + ", " + os + ", " + std::to_string(scale) + "%, " +
               (hz > 0 ? std::to_string(hz) + " Hz" : "refresh rate unavailable") + ". " + std::to_string(body.size()) + " bytes.";
    if (dropped) summary += " Dropped since launch: " + std::to_string(dropped) + ".";
    summary += details;
    if (!unreadable_.empty()) summary += " Unreadable segments: " + std::to_string(unreadable_.size()) + ".";
    summary += " Zan does not upload or send these records. Records stay in your Zan data directory. The export is saved where you choose.";

    auto cat_json = [](bool available, size_t n) {
      return std::string("{\"available\":") + (available ? "true" : "false") +
             ",\"count\":" + std::to_string(n) + "}";
    };
    auto latest_event_json = [&](size_t i, bool with_upper) -> std::string {
      if (latest.at(i) == events.end()) return "null";
      const auto& [key, event] = *latest.at(i);
      const bool interrupted = event.duration < 0;
      const int64_t duration_ms = interrupted ? -1 : (event.duration / 1000);
      std::string out = "{\"utc\":" + json_string(utc_date(key.first, true)) +
          ",\"interrupted\":" + (interrupted ? "true" : "false") +
          ",\"duration_ms\":" + std::to_string(duration_ms);
      if (with_upper) {
        const bool has_upper = event.upper >= 0;
        const int64_t upper_ms = has_upper ? ((event.upper / 1000) + (event.upper % 1000 != 0)) : -1;
        out += std::string(",\"has_upper\":") + (has_upper ? "true" : "false") +
               ",\"upper_ms\":" + std::to_string(upper_ms);
      }
      out += ",\"action\":" + json_string(actions[event.action]) + "}";
      return out;
    };
    const std::string latest_crash_json = crashes.latest_ms
        ? ("{\"utc\":" + json_string(utc_date(crashes.latest_ms, true)) +
           ",\"process_type\":" + json_string(crashes.latest_process_type) +
           ",\"version\":" + json_string(crashes.latest_version) +
           ",\"size_bytes\":" + std::to_string(crashes.latest_size_bytes) + "}")
        : "null";
    const bool timed_child_note = ((capabilities & 6) != 0) || counts.at(1) > 0 || counts.at(2) > 0;
    std::string summary_json = "{\"kind\":\"ready\",\"slow_frames\":" + std::to_string(count) +
        ",\"first_utc\":" + json_string(count ? utc_date(first, false) : std::string()) +
        ",\"last_utc\":" + json_string(count ? utc_date(last, false) : std::string()) +
        ",\"ver\":" + json_string(ver) +
        ",\"os\":" + json_string(os) +
        ",\"scale\":" + std::to_string(scale) +
        ",\"hz\":" + std::to_string(hz) +
        ",\"bytes\":" + std::to_string(body.size()) +
        ",\"dropped\":" + std::to_string(dropped) +
        ",\"unreadable\":" + std::to_string(unreadable_.size()) +
        ",\"browser_hangs\":" + cat_json((capabilities & 1) != 0, counts.at(0)) +
        ",\"gpu_hangs\":" + cat_json((capabilities & 2) != 0, counts.at(1)) +
        ",\"renderer_hangs\":" + cat_json((capabilities & 4) != 0, counts.at(2)) +
        ",\"timed_child_note\":" + (timed_child_note ? "true" : "false") +
        ",\"crash_reports\":{\"available\":" + (crashes.available ? "true" : "false") +
        ",\"count\":" + std::to_string(crashes.count) +
        ",\"status\":" + json_string(crashes.status()) +
        ",\"read_errors\":" + std::to_string(crashes.errors) +
        ",\"truncated\":" + (crashes.truncated ? "true" : "false") + "}" +
        ",\"latest_browser_hang\":" + latest_event_json(0, true) +
        ",\"latest_gpu_probe\":" + latest_event_json(1, false) +
        ",\"latest_renderer_probe\":" + latest_event_json(2, false) +
        ",\"latest_crash\":" + latest_crash_json + "}";
    return Snapshot(std::move(body), std::move(summary), std::move(summary_json));
  }

 private:
  static int64_t stamp(const RemoteEvent& e) { return e.at; }
  static int64_t stamp(const Frame& f) { return f.at; }
  static int64_t stamp(const EngineEvent& e) { return e.utc_ms; }
  template<class Row>
  void clean_set(const char* prefix, int64_t today) {
    for (int slot = 0; slot < 7; ++slot) {
      for (bool older : {false, true}) {
        auto p = path(prefix, slot, older);
        inspect<Row>(p, slot, today);
      }
    }
  }
  template<class Row>
  void append_to(const char* prefix, const Row& item, int64_t at, int64_t now) {
    const auto today = now / kDayMs;
    if (today != cleaned_day_) clean(today);
    const auto day = at / kDayMs;
    if (!item.valid() || day <= today - 7 || day > today) return;
    auto p = path(prefix, day % 7, false);
    auto row = item.row() + "\n";
    bool exists = false;
    if (unreadable_.count(p)) {
      const auto state = inspect<Row>(p, day % 7, today);
      if (state == Segment::unreadable) throw std::runtime_error("unreadable");
      exists = state == Segment::usable;
    } else {
      exists = regular(p);
    }
    bool repair = false;
    if (exists && fs::file_size(p) > 0) {
      std::ifstream tail(p, std::ios::binary);
      char last;
      if (!tail.seekg(-1, std::ios::end).get(last)) throw std::runtime_error("tail");
      repair = last != '\n';
    }
    if (exists && fs::file_size(p) + row.size() + repair > kSegmentBytes) {
      auto older = path(prefix, day % 7, true);
      const auto previous = inspect<Row>(older, day % 7, today);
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

  fs::path path(const char* prefix, int slot, bool older) const {
    return root_ / "Diagnostics" / "v1" /
        (std::string(prefix) + "-" + std::to_string(slot) + (older ? "-previous.jsonl" : ".jsonl"));
  }
  static bool regular(const fs::path& p) {
    auto type = fs::symlink_status(p).type();
    if (type == fs::file_type::not_found) return false;
    if (type != fs::file_type::regular) throw std::runtime_error("file");
    return true;
  }
  enum class Segment { absent, usable, unreadable };
  // Cleanup and recovery classify the same day slot before permitting a write.
  template<class Row>
  Segment inspect(const fs::path& p, int slot, int64_t today) {
    try {
      if (!regular(p)) { unreadable_.erase(p); return Segment::absent; }
      private_path(p, false, true);
      std::ifstream in(p, std::ios::binary);
      if (!in.is_open()) throw std::runtime_error("read");
      Row first{};
      std::string line;
      bool valid = false;
      if (fs::file_size(p) <= kSegmentBytes) {
        while (std::getline(in, line)) {
          if (Row::parse(line, first)) { valid = true; break; }
        }
      }
      if (in.bad() || (in.fail() && !in.eof())) throw std::runtime_error("read");
      in.close();
      const auto day = stamp(first) / kDayMs;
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
