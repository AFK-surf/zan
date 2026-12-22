// Pure C++20 executable unit tests for `ui/scripts/appkit_leak_judge.h`.
// Exercises the exact judgment, long-confirmation math, stderr formatting, and strict JSON output
// shared with `ui/scripts/appkit_leak_gate.m`.

#include "appkit_leak_judge.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace {

struct CallRecord {
  int stretch;
  int measurement;
  double quiesce_sec;
};

struct MockScript {
  std::vector<std::array<double, ZAN_LEAK_STRETCHES>> responses;
  size_t index = 0;
  std::vector<CallRecord> calls;
  bool emit_diag = false;
};

void MockMeasure(void *ctx, int stretch, int measurement, double quiesce_sec,
                 double slopes[ZAN_LEAK_STRETCHES], ZanLeakMemDiag *diag_out) {
  auto *mock = static_cast<MockScript *>(ctx);
  mock->calls.push_back({stretch, measurement, quiesce_sec});
  if (mock->index >= mock->responses.size()) {
    std::fprintf(stderr, "FAIL: unexpected measure call #%zu (stretch=%d measurement=%d)\n",
                 mock->index, stretch, measurement);
    std::exit(1);
  }
  const auto &resp = mock->responses[mock->index++];
  for (int i = 0; i < ZAN_LEAK_STRETCHES; ++i) {
    slopes[i] = resp[static_cast<size_t>(i)];
  }
  if (diag_out) {
    std::memset(diag_out, 0, sizeof(*diag_out));
    if (mock->emit_diag) {
      double net = zan_leak_net3(slopes);
      double delta = net * static_cast<double>(ZAN_LEAK_STRETCHES * stretch);
      diag_out->valid = true;
      diag_out->start = {40000.0, 35000.0, 0.0, 2000.0, 500.0, 128.0, 18000.0, 22000.0};
      diag_out->end = {40000.0 + delta, 35000.0 + delta, 0.0, 2000.0, 500.0, 128.0, 18000.0, 22000.0};
    }
  }
}

// Strict recursive-descent JSON validator that rejects duplicate object keys and trailing garbage.
class StrictJsonValidator {
 public:
  explicit StrictJsonValidator(std::string src) : s_(std::move(src)) {}

  bool ValidateObject() {
    SkipWs();
    if (!ParseObject()) return false;
    SkipWs();
    return pos_ == s_.size();
  }

 private:
  void SkipWs() {
    while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
  }

  bool ParseString(std::string *out) {
    if (pos_ >= s_.size() || s_[pos_] != '"') return false;
    ++pos_;
    std::string val;
    while (pos_ < s_.size()) {
      char c = s_[pos_++];
      if (c == '"') {
        if (out) *out = val;
        return true;
      }
      if (c == '\\') {
        if (pos_ >= s_.size()) return false;
        val.push_back(s_[pos_++]);
      } else {
        val.push_back(c);
      }
    }
    return false;
  }

  bool ParseNumber() {
    size_t start = pos_;
    if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
    size_t digits = 0;
    while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
      ++pos_;
      ++digits;
    }
    if (digits == 0) return false;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      size_t frac = 0;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
        ++pos_;
        ++frac;
      }
      if (frac == 0) return false;
    }
    return pos_ > start;
  }

  bool ParseValue() {
    SkipWs();
    if (pos_ >= s_.size()) return false;
    char c = s_[pos_];
    if (c == '{') return ParseObject();
    if (c == '[') return ParseArray();
    if (c == '"') return ParseString(nullptr);
    if (s_.compare(pos_, 4, "true") == 0) {
      pos_ += 4;
      return true;
    }
    if (s_.compare(pos_, 5, "false") == 0) {
      pos_ += 5;
      return true;
    }
    if (s_.compare(pos_, 4, "null") == 0) {
      pos_ += 4;
      return true;
    }
    return ParseNumber();
  }

  bool ParseArray() {
    if (pos_ >= s_.size() || s_[pos_] != '[') return false;
    ++pos_;
    SkipWs();
    if (pos_ < s_.size() && s_[pos_] == ']') {
      ++pos_;
      return true;
    }
    while (true) {
      if (!ParseValue()) return false;
      SkipWs();
      if (pos_ >= s_.size()) return false;
      if (s_[pos_] == ']') {
        ++pos_;
        return true;
      }
      if (s_[pos_] != ',') return false;
      ++pos_;
    }
  }

  bool ParseObject() {
    if (pos_ >= s_.size() || s_[pos_] != '{') return false;
    ++pos_;
    SkipWs();
    if (pos_ < s_.size() && s_[pos_] == '}') {
      ++pos_;
      return true;
    }
    std::set<std::string> keys;
    while (true) {
      SkipWs();
      std::string key;
      if (!ParseString(&key)) return false;
      if (!keys.insert(key).second) return false;  // Reject duplicate keys.
      SkipWs();
      if (pos_ >= s_.size() || s_[pos_] != ':') return false;
      ++pos_;
      if (!ParseValue()) return false;
      SkipWs();
      if (pos_ >= s_.size()) return false;
      if (s_[pos_] == '}') {
        ++pos_;
        return true;
      }
      if (s_[pos_] != ',') return false;
      ++pos_;
    }
  }

  std::string s_;
  size_t pos_ = 0;
};

#define CHECK(cond)                                                                         \
  do {                                                                                      \
    if (!(cond)) {                                                                          \
      std::fprintf(stderr, "FAIL: %s:%d: assertion failed: %s\n", __FILE__, __LINE__, #cond); \
      std::exit(1);                                                                         \
    }                                                                                       \
  } while (0)

struct RunOutput {
  bool over;
  bool ran_confirm_pass;
  std::string full_json;
  std::string long_json;
  std::string msg;
  std::vector<CallRecord> calls;
};

RunOutput RunCase(const char *surface, int stretch, double limit, bool confirm_long,
                  std::vector<std::array<double, ZAN_LEAK_STRETCHES>> responses,
                  bool emit_long_out = false, bool emit_diag = false) {
  MockScript mock;
  mock.responses = std::move(responses);
  mock.emit_diag = emit_diag;
  char json_storage[4096];
  char long_storage[4096];
  char msg_storage[4096];
  ZanLeakStrBuf json_buf;
  ZanLeakStrBuf long_buf;
  ZanLeakStrBuf msg_buf;
  zan_leak_buf_init(&json_buf, json_storage, sizeof(json_storage));
  zan_leak_buf_init(&long_buf, long_storage, sizeof(long_storage));
  zan_leak_buf_init(&msg_buf, msg_storage, sizeof(msg_storage));

  bool ran_confirm_pass = false;
  bool over = zan_leak_judge_surface(MockMeasure, &mock, surface, stretch, limit, 1, confirm_long, false,
                                     &json_buf, &msg_buf, false, emit_long_out ? &long_buf : nullptr,
                                     &ran_confirm_pass);
  CHECK(!json_buf.truncated);
  CHECK(!long_buf.truncated);
  CHECK(!msg_buf.truncated);
  CHECK(mock.index == mock.responses.size());

  char line[8192];
  int n = std::snprintf(line, sizeof(line),
                        "{\"ok\":%s,\"limit_kb_per_round\":%.0f,\"warm\":100,\"stretch\":%d,%s}",
                        over ? "false" : "true", limit, stretch, json_buf.data);
  CHECK(n > 0 && static_cast<size_t>(n) < sizeof(line));
  std::string full_json(line);
  StrictJsonValidator validator(full_json);
  CHECK(validator.ValidateObject());

  std::string long_json;
  if (long_buf.len > 0) {
    char long_line[8192];
    int ln = std::snprintf(long_line, sizeof(long_line),
                           "{\"ok\":true,\"limit_kb_per_round\":%d,\"warm\":100,\"stretch\":%d,%s}",
                           ZAN_LEAK_LONG_LIMIT_KB, ZAN_LEAK_LONG_STRETCH, long_buf.data);
    CHECK(ln > 0 && static_cast<size_t>(ln) < sizeof(long_line));
    long_json = long_line;
    StrictJsonValidator long_validator(long_json);
    CHECK(long_validator.ValidateObject());
  }

  return {over, ran_confirm_pass, full_json, long_json, std::string(msg_buf.data), mock.calls};
}

void TestConfirmPolicyGate() {
  // Default short mode enables long confirmation in both `mode 0` and `ZAN_LEAK_BOTH=1`.
  CHECK(zan_leak_should_confirm_long(false, false, false, false));
  CHECK(zan_leak_should_confirm_long(false, true, false, false));
  // Explicit long/stretch/limit overrides still disable long confirmation.
  CHECK(!zan_leak_should_confirm_long(true, false, false, false));
  CHECK(!zan_leak_should_confirm_long(false, false, true, false));
  CHECK(!zan_leak_should_confirm_long(false, false, false, true));
  CHECK(!zan_leak_should_confirm_long(false, true, true, false));
  CHECK(!zan_leak_should_confirm_long(false, true, false, true));
}

void TestShortPassZeroExtraCost() {
  RunOutput r = RunCase("sidebar", 60, 10.0, true, {{12.0, 1.5, 11.0}});
  CHECK(!r.over);
  CHECK(!r.ran_confirm_pass);
  CHECK(r.calls.size() == 1);
  CHECK(r.calls[0].stretch == 60 && r.calls[0].measurement == 1 && r.calls[0].quiesce_sec == 0.05);
  CHECK(r.msg.empty());
  CHECK(r.full_json.find("\"quiesce_sec\":0.05") != std::string::npos);
  CHECK(r.full_json.find("\"long_confirm\"") == std::string::npos);
  CHECK(r.full_json.find("\"over\":false") != std::string::npos);
}

void TestAstraCounterexampleCaught() {
  // Steady 12 KB/round leak across 6 short stretches, then a single 4096 KB reclamation dip in
  // stretch 1 of the first 3x400 long confirmation round ([1.76, 12.0, 12.0], min=1.76 <= 3,
  // median=12.0 > 3, net=8.59 > 3) followed by [12.0, 12.0, 12.0] in round 2.
  RunOutput r = RunCase("overlay", 60, 10.0, true, {
      {12.0, 12.0, 12.0},
      {12.0, 12.0, 12.0},
      {1.76, 12.0, 12.0},
      {12.0, 12.0, 12.0},
  });
  CHECK(r.over);
  CHECK(r.calls.size() == 4);
  CHECK(r.calls[0].stretch == 60 && r.calls[0].measurement == 1 && r.calls[0].quiesce_sec == 0.05);
  CHECK(r.calls[1].stretch == 60 && r.calls[1].measurement == 2 && r.calls[1].quiesce_sec == 0.05);
  CHECK(r.calls[2].stretch == 400 && r.calls[2].measurement == 3 && r.calls[2].quiesce_sec == 2.0);
  CHECK(r.calls[3].stretch == 400 && r.calls[3].measurement == 4 && r.calls[3].quiesce_sec == 2.0);
  CHECK(r.msg.find("FAIL: Leak gate: overlay keeps at least ") == 0);
  CHECK(r.full_json.find("\"ok\":false") != std::string::npos);
  CHECK(r.full_json.find("\"long_confirm\":{") != std::string::npos);
  CHECK(r.full_json.find("\"median_kb_per_round\":12.0") != std::string::npos);
  CHECK(r.full_json.find("\"net_kb_per_round\":12.0") != std::string::npos);
  CHECK(r.full_json.find("\"over\":true},\"over\":true") != std::string::npos);
}

void TestNetSlopeAloneBlocksFalseClear() {
  // median = 2.0 <= 3, but net = (2.0 + 2.0 + 11.0)/3 = 5.0 > 3 -> must not clear on round 1.
  RunOutput r = RunCase("toast", 60, 10.0, true, {
      {15.0, 15.0, 15.0},
      {15.0, 15.0, 15.0},
      {2.0, 2.0, 11.0},
      {2.0, 2.0, 11.0},
  });
  CHECK(r.over);
  CHECK(r.calls.size() == 4);
  CHECK(r.msg.find("FAIL: Leak gate: toast keeps at least ") == 0);
  CHECK(r.full_json.find("\"median_kb_per_round\":2.0,\"net_kb_per_round\":5.0") != std::string::npos);
}

void TestBoundedSawtoothCleared() {
  // 6 short stretches at 25 KB/round during a periodic ~9 MB sawtooth rise, then cleared by
  // authoritative 3x400 long confirmation ([1.2, 0.0, 0.0], median=0.0 <= 3, net=0.4 <= 3).
  RunOutput r = RunCase("overlay", 60, 10.0, true, {
      {25.0, 25.0, 25.0},
      {25.0, 25.0, 25.0},
      {1.2, 0.0, 0.0},
  });
  CHECK(!r.over);
  CHECK(r.calls.size() == 3);
  CHECK(r.calls[2].stretch == 400 && r.calls[2].measurement == 3);
  CHECK(r.msg.find("FAIL:") == std::string::npos);
  CHECK(r.msg.find("NOTE: Leak gate: overlay short stretches exceeded 10 KB/round") == 0);
  CHECK(r.full_json.find("\"ok\":true") != std::string::npos);
  CHECK(r.full_json.find("\"long_confirm\":{\"stretch\":400,\"limit_kb_per_round\":3,") != std::string::npos);
  CHECK(r.full_json.find("\"median_kb_per_round\":0.0,\"net_kb_per_round\":0.4") != std::string::npos);
  CHECK(r.full_json.find("\"over\":false},\"over\":false") != std::string::npos);
}

void TestSawtoothClearedOnSecondLongRound() {
  // First 3x400 round still sits on the rise (median=4.0 > 3), second 3x400 round reclaims
  // (median=0.5 <= 3, net=-1.5 <= 3) -> clears without FAIL.
  RunOutput r = RunCase("sidebar", 60, 10.0, true, {
      {18.0, 19.0, 20.0},
      {18.0, 19.0, 20.0},
      {8.0, 4.0, -2.0},
      {-6.0, 1.0, 0.5},
  });
  CHECK(!r.over);
  CHECK(r.calls.size() == 4);
  CHECK(r.msg.find("FAIL:") == std::string::npos);
  CHECK(r.msg.find("NOTE: Leak gate: sidebar") == 0);
  CHECK(r.full_json.find("\"median_kb_per_round\":0.5,\"net_kb_per_round\":-1.5") != std::string::npos);
  CHECK(r.full_json.find("\"over\":false},\"over\":false") != std::string::npos);
}

void TestExplicitOverridesSkipLongConfirm() {
  // Explicit ZAN_LEAK_STRETCH / ZAN_LEAK_LIMIT_KB / ZAN_LEAK_BOTH=1 pass confirm_long=false.
  RunOutput r = RunCase("sidebar", 4, 1000.0, false, {
      {4096.0, 4096.0, 4096.0},
      {4096.0, 4096.0, 4096.0},
  });
  CHECK(r.over);
  CHECK(r.calls.size() == 2);
  CHECK(r.calls[0].stretch == 4 && r.calls[1].stretch == 4);
  CHECK(r.msg.find("FAIL: Leak gate: sidebar keeps at least 4096.0 KB a round once attached and detached") == 0);
  CHECK(r.full_json.find("\"long_confirm\"") == std::string::npos);
  CHECK(r.full_json.find("\"over\":true") != std::string::npos);
}

void TestBothModeEmitsLongLineOnClearedConfirmAndDiag() {
  RunOutput r = RunCase("sidebar", 60, 10.0, true, {
      {158.1, 18.1, 11.0},
      {146.7, 15.7, 10.4},
      {1.2, 0.0, 0.0},
  }, true, true);
  CHECK(!r.over);
  CHECK(r.ran_confirm_pass);
  CHECK(r.calls.size() == 3);
  CHECK(r.calls[0].quiesce_sec == 0.05 && r.calls[1].quiesce_sec == 0.05);
  CHECK(r.calls[2].stretch == 400 && r.calls[2].measurement == 3 && r.calls[2].quiesce_sec == 2.0);
  CHECK(r.full_json.find("\"quiesce_sec\":2.00") != std::string::npos);
  CHECK(r.full_json.find("\"vm_kb_per_round\":{\"phys\":") != std::string::npos);
  CHECK(r.full_json.find("\"vm_end_kb\":{\"phys\":") != std::string::npos);
  CHECK(r.full_json.find("\"purgeable_pmap\":") != std::string::npos);
  CHECK(r.full_json.find("\"malloc_in_use\":") != std::string::npos);
  CHECK(r.full_json.find("\"malloc_alloc\":") != std::string::npos);
  CHECK(r.long_json.find("{\"ok\":true,\"limit_kb_per_round\":3,\"warm\":100,\"stretch\":400,\"sidebar\":") == 0);
  CHECK(r.long_json.find("\"quiesce_sec\":2.00") != std::string::npos);
  CHECK(r.long_json.find("\"median_kb_per_round\":0.0,\"net_kb_per_round\":0.4") != std::string::npos);
  CHECK(r.long_json.find("\"over\":false") != std::string::npos);
}

void TestBothModeFailLeavesLongOutEmpty() {
  RunOutput r = RunCase("sidebar", 60, 10.0, true, {
      {12.0, 12.0, 12.0},
      {12.0, 12.0, 12.0},
      {7.3, 7.1, 7.4},
      {7.2, 7.0, 7.3},
  }, true, true);
  CHECK(r.over);
  CHECK(!r.ran_confirm_pass);
  CHECK(r.long_json.empty());
  CHECK(r.full_json.find("\"long_confirm\":{\"stretch\":400,\"limit_kb_per_round\":3,") != std::string::npos);
  CHECK(r.full_json.find("\"over\":true},\"over\":true") != std::string::npos);
}

void TestStrictJsonRejectsDuplicateKeys() {
  StrictJsonValidator bad("{\"ok\":true,\"ok\":false}");
  CHECK(!bad.ValidateObject());
}

}  // namespace

int main() {
  TestConfirmPolicyGate();
  TestShortPassZeroExtraCost();
  TestAstraCounterexampleCaught();
  TestNetSlopeAloneBlocksFalseClear();
  TestBoundedSawtoothCleared();
  TestSawtoothClearedOnSecondLongRound();
  TestExplicitOverridesSkipLongConfirm();
  TestBothModeEmitsLongLineOnClearedConfirmAndDiag();
  TestBothModeFailLeavesLongOutEmpty();
  TestStrictJsonRejectsDuplicateKeys();
  std::printf("APPKIT_LEAK_JUDGE_TEST_OK\n");
  return 0;
}
