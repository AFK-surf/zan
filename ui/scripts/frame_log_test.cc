// Run against the disk path used by the shipping worker; all inputs are fictitious.
#include "../packages/frame_log/frame_store.hpp"
#include <cassert>
#include <random>

int main() {
  using namespace frame_log;
  std::random_device random;
  const auto root = fs::temp_directory_path() / ("zan-frame-test-" + std::to_string(random()) + "-" + std::to_string(random()));
  assert(fs::create_directory(root));
  struct Cleanup { fs::path p; ~Cleanup() { fs::remove_all(p); } } cleanup{root};
  Store store(root);
  constexpr int64_t today = 22445, ts = today * kDayMs + 1;
  Frame normal{ts, 1, 3, 2, 16667, 16667};
  store.append(normal, ts);
  auto snap = [&] { return store.snapshot(ts, "0.3.6", "Test OS", 200, 60, 0); };
  assert(snap().summary.find("0 slow frames") == 0);
  Frame slow{ts, 2, 4, 6, 60000, 16667};
  store.append(slow, ts);
  auto frozen = snap();
  assert(frozen.summary.find("1 slow frame") == 0);
  assert(frozen.summary_json.find("\"kind\":\"ready\",\"slow_frames\":1") != std::string::npos);
  assert(frozen.summary_json.find("\"bytes\":" + std::to_string(frozen.body.size())) != std::string::npos);
  auto escaped = store.snapshot(ts, "0.3.6", "OS \"quoted\" \\ \n\t", 200, 0, 2);
  assert(escaped.summary_json.find("\"os\":\"OS \\\"quoted\\\" \\\\ \\n\\t\"") != std::string::npos);
  assert(escaped.summary_json.find("\"hz\":0") != std::string::npos);
  assert(escaped.summary_json.find("\"dropped\":2") != std::string::npos);
  assert(frozen.body.find("\"surface\":\"settings\",\"action\":\"open_settings\"") != std::string::npos);
  assert(frozen.body.find("\"over_us\":43333") != std::string::npos);
  auto dir = root / "Diagnostics" / "v1";
  auto p = dir / ("frames-" + std::to_string(today % 7) + ".jsonl");
  std::ofstream(p, std::ios::app) << slow.row() << "https://private.example/secret\n"
                                  << "{\"profile\":\"Private Profile\"}\n";
  std::ofstream(root / "unrelated.dmp") << "Secret input";
  auto poisoned = store.snapshot(ts, "Private Profile", "Test OS", 200, 120, 0);
  assert(poisoned.body.find("private.example") == std::string::npos);
  assert(poisoned.body.find("Private Profile") == std::string::npos);
  assert(poisoned.body.find("Secret input") == std::string::npos);
  assert(poisoned.summary.find("1 slow frame") == 0);
  assert(frozen.body.find("\"utc_ms\":" + std::to_string(ts)) != std::string::npos);
  assert(frozen.body.find("\"display_hz\":60") != std::string::npos);
  assert(poisoned.body.find("\"display_hz\":120") != std::string::npos);
  assert(frozen.body.find("\"unavailable\":[\"browser_hangs\",\"gpu_hangs\",\"renderer_hangs\",\"crash_reports\"]") != std::string::npos);
  assert(frozen.summary.find("export is saved where you choose") != std::string::npos);
  std::ofstream(p, std::ios::app) << "[999,";
  Frame next = slow;
  next.seq = 33;
  store.append(next, ts);
  assert(snap().summary.find("2 slow frames") == 0);
#ifndef _WIN32
  auto mode = [](const fs::path& path) { struct stat st{}; assert(!stat(path.c_str(), &st)); return st.st_mode & 0777; };
  assert(mode(dir) == 0700 && mode(dir.parent_path()) == 0700 && mode(p) == 0600);
  assert(!chmod(dir.c_str(), 0755) && !chmod(p.c_str(), 0644));
  store.clean(today);
  assert(mode(dir) == 0700 && mode(p) == 0600);
  assert(!chmod(p.c_str(), 0000));
  if (geteuid() != 0) {
    assert(snap().body.find("\"unreadable_segments\":1") != std::string::npos);
    assert(fs::exists(p));
  }
  assert(!chmod(p.c_str(), 0600));
#else
  auto current_user_only = [](const fs::path& path) {
    HANDLE token;
    assert(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buf(size);
    assert(GetTokenInformation(token, TokenUser, buf.data(), size, &size));
    CloseHandle(token);
    PSECURITY_DESCRIPTOR sd = nullptr;
    PACL acl = nullptr;
    assert(GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                 nullptr, nullptr, &acl, nullptr, &sd) == ERROR_SUCCESS);
    SECURITY_DESCRIPTOR_CONTROL flags;
    DWORD revision;
    assert(GetSecurityDescriptorControl(sd, &flags, &revision) && (flags & SE_DACL_PROTECTED));
    assert(acl && acl->AceCount == 1);
    void* raw = nullptr;
    assert(GetAce(acl, 0, &raw));
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    assert(ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE);
    assert(EqualSid(&ace->SidStart, reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid));
    LocalFree(sd);
  };
  current_user_only(dir.parent_path());
  current_user_only(dir);
  current_user_only(p);
  PSECURITY_DESCRIPTOR broad = nullptr;
  assert(ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;WD)", SDDL_REVISION_1,
                                                              &broad, nullptr));
  PACL world = nullptr; BOOL present, defaulted;
  assert(GetSecurityDescriptorDacl(broad, &present, &world, &defaulted) && present);
  assert(SetNamedSecurityInfoW(const_cast<wchar_t*>(p.c_str()), SE_FILE_OBJECT,
                               DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                               nullptr, nullptr, world, nullptr) == ERROR_SUCCESS);
  LocalFree(broad);
  store.clean(today);
  current_user_only(p);
  HANDLE hold = CreateFileW(p.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  assert(hold != INVALID_HANDLE_VALUE);
  assert(snap().body.find("\"unreadable_segments\":1") != std::string::npos);
  assert(CloseHandle(hold) && fs::exists(p));
#endif
  next.seq = 34;
  store.append(next, ts);  // Direct retry after unlocking, before another preview.
  assert(snap().summary.find("3 slow frames") == 0);
  // Force two actual rollovers without writing thousands of separate events.
  for (int i = 0; i < 2; ++i) {
    fs::resize_file(p, kSegmentBytes - 1);
    ++slow.seq;
    store.append(slow, ts);
    size_t bytes = 0;
    for (auto& entry : fs::directory_iterator(dir)) bytes += entry.file_size();
    assert(fs::file_size(p) == slow.row().size() + 1);
    assert(bytes <= 2 * kSegmentBytes);
  }
  assert(frozen.body.find("\"frame\":4") == std::string::npos);
  assert(snap().body.find("\"frame\":4") != std::string::npos);
  store.clean(today + 7);
  assert(fs::is_empty(dir));
  assert(fs::exists(root / "unrelated.dmp"));

  RemoteQueue<2> queue;
  RemoteEvent starvation{ts, 2, 1, 3, 150000}, failure{ts, 3, 2, 4, 0}, e{};
  assert(queue.push(starvation) && queue.push(failure));
  assert(!queue.push(failure) && queue.lost() == 1);
  assert(queue.pop(e) && e.row() == starvation.row());
  store.append(e, ts);
  assert(queue.push({ts, 0, 5, 5, 0}));
  assert(queue.pop(e) && e.row() == failure.row());
  store.append(e, ts);
  assert(queue.pop(e) && e.kind == 5 && !queue.pop(e));
  store.append(e, ts);
  store.append(RemoteEvent{ts, 2, 0, 1, 100}, ts);
  for (int kind : {3, 4}) store.append(RemoteEvent{ts, 1, kind, 3, 0}, ts);
  assert(!RemoteEvent::parse(starvation.row() + "garbage", e));
  assert(!RemoteEvent::parse("[123,3,6,4,0]", e));
  assert(!RemoteEvent::parse("[123,0,1,3,-1]", e));
  auto saved = snap();
  for (auto name : {"slot_starvation", "encode_failed", "image_failed", "resize_failed", "restart_failed"})
    assert(saved.body.find(name) != std::string::npos);
  assert(saved.body.find("\"elapsed_us\":150000") != std::string::npos);
  assert(saved.body.find("\"kind\":\"\"") == std::string::npos);
  store.clean(today + 7);
  assert(fs::is_empty(dir));
}
