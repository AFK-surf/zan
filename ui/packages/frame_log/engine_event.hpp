#pragma once
#include "../../../engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h"
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string_view>

// JSONL positional records. Deserialize fields independently, then reconstruct
// diagnostics JSON. Never forward file content to an export.
namespace frame_log {
struct EngineEvent : ZanDiagEvent {
  int64_t previous_gap_us = -1;
  int64_t previous_ack_utc_ms = 0;

  bool valid() const {
    if (previous_gap_us < -1 || previous_ack_utc_ms < 0 ||
        ((previous_gap_us >= 0) != (previous_ack_utc_ms > 0)) ||
        (previous_gap_us >= 0 && duration_us > INT64_MAX - previous_gap_us))
      return false;
    if (!sequence || utc_ms <= 0 || duration_us < 0 || kind < 1 || kind > 3 ||
        (phase != 2 && !(kind != 1 && phase == 4 && duration_us == 0)) || action > 9 || frame_count > 32) return false;
    for (uint32_t i = 0; i < frame_count; ++i) {
      auto& id = frames[i].build_id;
      auto end = std::find(std::begin(id), std::end(id), '\0');
      std::string_view s(id, end - id);
      if (end == std::end(id) || s.size() < 32 || s.find_first_not_of("0123456789ABCDEFabcdef") != s.npos)
        return false;
    }
    return true;
  }
  std::string row() const {
    std::ostringstream s;
    s << '[' << utc_ms << ',' << sequence << ',' << duration_us << ',' << kind << ',' << phase
      << ',' << action << ',' << frame_count;
    for (uint32_t i = 0; i < frame_count; ++i)
      s << ",\"" << frames[i].build_id << "\"," << frames[i].rva;
    if (previous_gap_us >= 0) s << ',' << previous_gap_us << ',' << previous_ack_utc_ms;
    s << ']';
    return s.str();
  }
  static bool parse(const std::string& line, EngineEvent& e) {
    if (line.size() > 4096) return false;
    std::istringstream s(line);
    auto sep = [&](char c) { return s.get() == c; };
    if (!sep('[') || !(s >> e.utc_ms) || !sep(',') || !(s >> e.sequence) || !sep(',') ||
        !(s >> e.duration_us) || !sep(',') || !(s >> e.kind) || !sep(',') || !(s >> e.phase) ||
        !sep(',') || !(s >> e.action) || !sep(',') || !(s >> e.frame_count) || e.frame_count > 32)
      return false;
    for (uint32_t i = 0; i < e.frame_count; ++i) {
      if (!sep(',') || !sep('"') || !s.getline(e.frames[i].build_id, sizeof(e.frames[i].build_id), '"') ||
          !sep(',') || !(s >> e.frames[i].rva)) return false;
    }
    e.previous_gap_us = -1;
    e.previous_ack_utc_ms = 0;
    if (s.peek() == ',' && (!sep(',') || !(s >> e.previous_gap_us) || !sep(',') || !(s >> e.previous_ack_utc_ms))) return false;
    return sep(']') && s.peek() == EOF && e.valid();
  }
  std::string json(const char* action_name) const {
    if (phase == 4)
      return "{\"utc_ms\":" + std::to_string(utc_ms) + ",\"action\":\"" + action_name +
             "\",\"observation\":\"interrupted\"}";
    std::string out = "{\"utc_ms\":" + std::to_string(utc_ms) +
        (kind == 1 ? ",\"duration_lower_us\":" : ",\"duration_us\":") + std::to_string(duration_us) +
        ",\"action\":\"" + action_name + "\"";
    if (kind == 1) {
      out += ",\"previous_ack_utc_ms\":" + (previous_gap_us >= 0 ?
          std::to_string(previous_ack_utc_ms) : std::string("null"));
      out += ",\"duration_upper_us\":" + (previous_gap_us >= 0 ?
          std::to_string(duration_us + previous_gap_us) : std::string("null"));
      out += std::string(",\"stack_status\":\"") + (frame_count ? "sampled" : "unavailable") + "\",\"stack\":[";
      for (uint32_t i = 0; i < frame_count; ++i) {
        if (i) out += ',';
        out += std::string("{\"build_id\":\"") + frames[i].build_id + "\",\"rva\":" + std::to_string(frames[i].rva) + "}";
      }
      out += "],\"foreground\":true";
    } else {
      out += ",\"duration_basis\":\"browser_reply_receipt\",\"observation\":\"responded\",\"debugger\":\"not_detected_during_observation\"";
    }
    return out + "}";
  }
};
}  // namespace frame_log
