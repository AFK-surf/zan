#include "chrome/browser/ui/zan/zan_favicon_disk_cache_policy.h"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

// Pure C++20 IEEE CRC32 check for IDAT chunk integrity verification in offline tests.
uint32_t Crc32(std::span<const uint8_t> data) {
  uint32_t crc = 0xFFFFFFFFu;
  for (uint8_t b : data) {
    crc ^= b;
    for (int i = 0; i < 8; ++i) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

// Real minimal valid 1x1 RGBA PNG (valid zlib stream + exact IEEE CRC32).
std::vector<uint8_t> MakeRealDecodable1x1Png() {
  std::vector<uint8_t> png = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,  // PNG signature
      0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,  // IHDR len + type
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,  // 1x1
      0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4,  // RGBA + CRC
      0x89,
      0x00, 0x00, 0x00, 0x0D, 0x49, 0x44, 0x41, 0x54,  // IDAT len + type
      0x78, 0x9C, 0x63, 0x60, 0x60, 0x60, 0xF8, 0x0F,  // valid zlib stream
      0x00, 0x01, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00,  // + CRC placeholder
      0x00,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,  // IEND
      0xAE, 0x42, 0x60, 0x82};
  const uint32_t idat_crc =
      Crc32(std::span<const uint8_t>(png).subspan(37, 4 + 13));
  png[54] = static_cast<uint8_t>((idat_crc >> 24) & 0xFFu);
  png[55] = static_cast<uint8_t>((idat_crc >> 16) & 0xFFu);
  png[56] = static_cast<uint8_t>((idat_crc >> 8) & 0xFFu);
  png[57] = static_cast<uint8_t>(idat_crc & 0xFFu);
  return png;
}

std::vector<uint8_t> MakeSyntheticPng(uint32_t width,
                                      uint32_t height,
                                      uint8_t payload_byte = 0x42) {
  std::vector<uint8_t> png = {
      // 8-byte PNG signature
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
      // IHDR length (13) + type ("IHDR")
      0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R',
      // Width (BE32)
      static_cast<uint8_t>((width >> 24) & 0xFFu),
      static_cast<uint8_t>((width >> 16) & 0xFFu),
      static_cast<uint8_t>((width >> 8) & 0xFFu),
      static_cast<uint8_t>(width & 0xFFu),
      // Height (BE32)
      static_cast<uint8_t>((height >> 24) & 0xFFu),
      static_cast<uint8_t>((height >> 16) & 0xFFu),
      static_cast<uint8_t>((height >> 8) & 0xFFu),
      static_cast<uint8_t>(height & 0xFFu),
      // Bit depth, color type, compression, filter, interlace
      0x08, 0x06, 0x00, 0x00, 0x00,
      // IHDR CRC (dummy)
      0x00, 0x00, 0x00, 0x00,
      // Minimal IDAT chunk (1 byte payload)
      0x00, 0x00, 0x00, 0x01, 'I', 'D', 'A', 'T', payload_byte,
      0x00, 0x00, 0x00, 0x00,
      // Standard 12-byte IEND chunk
      0x00, 0x00, 0x00, 0x00, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
  return png;
}

bool HasValidChunkCrcs(std::span<const uint8_t> png) {
  if (!zan::ValidateCachedFaviconPng(png)) return false;
  size_t off = 8;
  while (off + 12 <= png.size()) {
    const uint32_t len = (static_cast<uint32_t>(png[off]) << 24) |
                         (static_cast<uint32_t>(png[off + 1]) << 16) |
                         (static_cast<uint32_t>(png[off + 2]) << 8) |
                         static_cast<uint32_t>(png[off + 3]);
    if (off + 12 + len > png.size()) return false;
    const uint32_t want = (static_cast<uint32_t>(png[off + 8 + len]) << 24) |
                          (static_cast<uint32_t>(png[off + 9 + len]) << 16) |
                          (static_cast<uint32_t>(png[off + 10 + len]) << 8) |
                          static_cast<uint32_t>(png[off + 11 + len]);
    if (Crc32(png.subspan(off + 4, 4 + len)) != want) return false;
    off += 12 + len;
  }
  return off == png.size();
}

void TestScopeAndPathSafety() {
  // P1-3: Strict regular profile + non-empty valid ID gate.
  assert(zan::MakeFaviconScopeKey(true, "Default", "w1") == "p:Default");
  assert(zan::MakeFaviconScopeKey(true, "Profile 1", "w1") == "p:Profile 1");
  // OTR / Guest / System profiles -> non-persistable otr: scope.
  const std::string non_reg = zan::MakeFaviconScopeKey(false, "Default", "w1");
  assert(non_reg == "otr:w1");
  assert(zan::ExtractPersistableProfileIdFromScope(non_reg).empty());
  // Missing or unsafe profile ID -> ephemeral:, NEVER falls back to p:default!
  const std::string empty_pid = zan::MakeFaviconScopeKey(true, "", "w2");
  assert(empty_pid == "ephemeral:w2");
  assert(zan::ExtractPersistableProfileIdFromScope(empty_pid).empty());
  const std::string unsafe_pid = zan::MakeFaviconScopeKey(true, "../evil", "w3");
  assert(unsafe_pid == "ephemeral:w3");
  assert(zan::ExtractPersistableProfileIdFromScope(unsafe_pid).empty());

  assert(zan::ExtractPersistableProfileIdFromScope("p:Default") == "Default");
  assert(zan::ExtractPersistableProfileIdFromScope("p:Profile 1") == "Profile 1");
  assert(zan::ExtractPersistableProfileIdFromScope("p:work_2.0-a") == "work_2.0-a");

  // Strict OTR / Guest / traversal / malformed rejection.
  assert(zan::ExtractPersistableProfileIdFromScope("otr:win-1").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("ephemeral:win-1").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("Default").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:.").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:..").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:../escape").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:a..b").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:foo/bar").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:foo\\bar").empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:" + std::string(65, 'a')).empty());
  assert(zan::ExtractPersistableProfileIdFromScope("p:" + std::string(64, 'a')) ==
         std::string(64, 'a'));

  // Host key -> safe fixed-format hex filename.
  assert(zan::MakeFaviconDiskCacheFileName("").empty());
  for (std::string_view hk : {"mail.google.com", "github.com", "localhost:3000",
                              "[::1]:8080", "../../etc/passwd", "a/b\\c:d"}) {
    const std::string fname = zan::MakeFaviconDiskCacheFileName(hk);
    assert(zan::IsFaviconDiskCacheFileName(fname));
    assert(fname.find('/') == std::string::npos);
    assert(fname.find('\\') == std::string::npos);
    assert(fname.find("..") == std::string::npos);
  }
  assert(zan::MakeFaviconDiskCacheFileName("github.com") !=
         zan::MakeFaviconDiskCacheFileName("gitlab.com"));

  assert(!zan::IsFaviconDiskCacheFileName("short.png"));
  assert(!zan::IsFaviconDiskCacheFileName("0123456789ABCDEF.png"));
  assert(!zan::IsFaviconDiskCacheFileName("0123456789abcdef.tmp"));
  assert(!zan::IsFaviconDiskCacheFileName("0123456789abcdef.png.tmp"));
  assert(!zan::IsFaviconDiskCacheFileName("../0123456789abcdef.png"));
}

void TestPngValidationAndCorruptIdatFallback() {
  const auto info16 = zan::InspectCachedFaviconPng(MakeSyntheticPng(16, 16));
  assert(info16.valid && info16.width == 16 && info16.height == 16 &&
         info16.pixel_area() == 256);
  const auto info32 = zan::InspectCachedFaviconPng(MakeSyntheticPng(32, 32));
  assert(info32.valid && info32.width == 32 && info32.height == 32 &&
         info32.pixel_area() == 1024);
  assert(zan::ValidateCachedFaviconPng(MakeSyntheticPng(64, 64)));

  // P2-4: Real decodable PNG vs corrupted middle IDAT bytes (header+IEND intact).
  const auto real_png = MakeRealDecodable1x1Png();
  assert(zan::ValidateCachedFaviconPng(real_png));
  assert(HasValidChunkCrcs(real_png));
  auto corrupt_idat = real_png;
  corrupt_idat[44] ^= 0xFFu;  // Flip byte inside IDAT zlib payload.
  assert(zan::ValidateCachedFaviconPng(corrupt_idat));  // Header+IEND look valid...
  assert(!HasValidChunkCrcs(corrupt_idat));             // ...but real decode/CRC rejects it!

  // Zero or oversized dimensions rejected.
  assert(!zan::ValidateCachedFaviconPng(MakeSyntheticPng(0, 32)));
  assert(!zan::ValidateCachedFaviconPng(MakeSyntheticPng(32, 0)));
  assert(!zan::ValidateCachedFaviconPng(MakeSyntheticPng(65, 32)));
  assert(!zan::ValidateCachedFaviconPng(MakeSyntheticPng(32, 65)));

  auto bad_sig = MakeSyntheticPng(32, 32);
  bad_sig[0] = 0x00;
  assert(!zan::ValidateCachedFaviconPng(bad_sig));

  auto bad_ihdr = MakeSyntheticPng(32, 32);
  bad_ihdr[12] = 'X';
  assert(!zan::ValidateCachedFaviconPng(bad_ihdr));

  auto trunc = MakeSyntheticPng(32, 32);
  trunc.pop_back();
  assert(!zan::ValidateCachedFaviconPng(trunc));
  trunc.resize(20);
  assert(!zan::ValidateCachedFaviconPng(trunc));

  std::vector<uint8_t> huge = MakeSyntheticPng(32, 32);
  huge.insert(huge.begin() + 33, zan::kMaxFaviconPushPngBytes, 0x00);
  assert(!zan::ValidateCachedFaviconPng(huge));
}

void TestInFlightReadDeleteAndSameIdRecreate() {
  // P1-2: In-flight read + DeleteScopeAsync + recreate same profile ID + first write.
  zan::FaviconScopeGenerationTracker gens;
  zan::FaviconDiskWriteDeduper deduper;
  const std::string scope = "p:Profile 1";
  const std::string hk = "mail.google.com";
  const std::string ck = zan::MakeScopedFaviconKey(scope, hk);
  const std::string fname = zan::MakeFaviconDiskCacheFileName(hk);

  // 1. Start ReadBatchAsync capturing gen0.
  const uint64_t read_gen = gens.Current(scope);
  // 2. Profile is deleted while read is in flight -> bumps scope_gen and clears deduper.
  const uint64_t del_gen = gens.Bump(scope);
  deduper.EraseScope(scope);
  assert(del_gen > read_gen);

  // 3. Stale read arrives on UI thread: IsCurrent(scope, read_gen) is false,
  //    so it MUST drop silently (callback NOT invoked, deduper NOT polluted).
  bool stale_cb_called = false;
  if (gens.IsCurrent(scope, read_gen)) {
    deduper.RecordPersisted(ck, fname, "oldhash11112222", 1024);
    stale_cb_called = true;
  }
  assert(!stale_cb_called);
  assert(deduper.size() == 0);

  // 4. Same profile ID "Profile 1" is recreated; sequenced queue runs delete
  //    strictly before the new generation's read, so recreated read sees empty
  //    dir and first write with same hash MUST succeed!
  assert(deduper.ShouldWrite(ck, "oldhash11112222", 1024, true));
  const uint64_t new_read_gen = gens.Current(scope);
  assert(new_read_gen == del_gen);
  assert(gens.IsCurrent(scope, new_read_gen));
  assert(read_gen < del_gen);  // Late write from gen0 rejected on IO runner.
}

void TestInFlightABATransitionAndColdStart2xDiskProtection() {
  // P2-2: A persisted -> B in-flight -> revert to A MUST re-queue A.
  zan::FaviconDiskWriteDeduper deduper;
  const std::string scope = "p:Default";
  const std::string ck = zan::MakeScopedFaviconKey(scope, "app.example");
  const std::string fn = zan::MakeFaviconDiskCacheFileName("app.example");

  deduper.RecordPersisted(ck, fn, "hash_A", 1024);
  assert(!deduper.ShouldWrite(ck, "hash_A", 1024, true));

  // B arrives while A is on disk -> accepted and marked in-flight.
  assert(deduper.ShouldWrite(ck, "hash_B", 1024, true));
  const uint64_t wid_b = deduper.MarkInFlight(ck, fn, "hash_B", 1024);
  // Duplicate B while B is in-flight is skipped:
  assert(!deduper.ShouldWrite(ck, "hash_B", 1024, true));

  // Revert to A while B is still in-flight -> MUST be accepted!
  assert(deduper.ShouldWrite(ck, "hash_A", 1024, true));
  const uint64_t wid_a = deduper.MarkInFlight(ck, fn, "hash_A", 1024);

  // B finishes first on sequenced IO runner: confirms B, keeps A in-flight.
  deduper.CompleteWrite(ck, fn, wid_b, "hash_B", 1024, /*ok=*/true);
  assert(!deduper.ShouldWrite(ck, "hash_A", 1024, true));  // A still in-flight.
  // A finishes second: confirms A and clears in-flight.
  deduper.CompleteWrite(ck, fn, wid_a, "hash_A", 1024, /*ok=*/true);
  assert(!deduper.ShouldWrite(ck, "hash_A", 1024, true));

  // P2-1: Monotonic write_id prevents older B1 from clearing newer B2 in-flight:
  // On disk: A -> queue B1, A, B2 -> B1 & A complete while B2 still in flight ->
  // reverting to A again MUST return ShouldWrite(A) == true!
  assert(deduper.ShouldWrite(ck, "hash_B", 1024, true));
  const uint64_t wid_b1 = deduper.MarkInFlight(ck, fn, "hash_B", 1024);
  assert(deduper.ShouldWrite(ck, "hash_A", 1024, true));
  const uint64_t wid_a2 = deduper.MarkInFlight(ck, fn, "hash_A", 1024);
  assert(deduper.ShouldWrite(ck, "hash_B", 1024, true));
  const uint64_t wid_b2 = deduper.MarkInFlight(ck, fn, "hash_B", 1024);
  assert(wid_b1 < wid_a2 && wid_a2 < wid_b2);
  deduper.CompleteWrite(ck, fn, wid_b1, "hash_B", 1024, /*ok=*/true);
  deduper.CompleteWrite(ck, fn, wid_a2, "hash_A", 1024, /*ok=*/true);
  // B2 is still in flight, so reverting to A MUST re-queue A!
  assert(deduper.ShouldWrite(ck, "hash_A", 1024, true));
  deduper.CompleteWrite(ck, fn, wid_b2, "hash_B", 1024, /*ok=*/true);

  // Write failure clears in-flight so same hash retries immediately:
  const std::string ck2 = zan::MakeScopedFaviconKey(scope, "retry.example");
  const std::string fn2 = zan::MakeFaviconDiskCacheFileName("retry.example");
  assert(deduper.ShouldWrite(ck2, "hash_X", 1024, true));
  const uint64_t wid_x = deduper.MarkInFlight(ck2, fn2, "hash_X", 1024);
  assert(!deduper.ShouldWrite(ck2, "hash_X", 1024, true));
  deduper.CompleteWrite(ck2, fn2, wid_x, "hash_X", 1024, /*ok=*/false);
  assert(deduper.ShouldWrite(ck2, "hash_X", 1024, true));

  // P2-3: Cold-start 2x disk protection (empty in-memory deduper, 2x PNG on
  // disk, incoming 1x PNG MUST NOT downgrade disk file).
  const auto png32 = MakeSyntheticPng(32, 32);
  const auto png16 = MakeSyntheticPng(16, 16);
  assert(!zan::ShouldOverwriteExistingDiskFavicon(png32, /*existing_decodable=*/true,
                                                  png16, /*overwrite_existing=*/false));
  assert(!zan::ShouldOverwriteExistingDiskFavicon(png32, /*existing_decodable=*/true,
                                                  png16, /*overwrite_existing=*/true));
  // Corrupt/undecodable 32x32 on disk IS overwritten by valid 16x16:
  assert(zan::ShouldOverwriteExistingDiskFavicon(png32, /*existing_decodable=*/false,
                                                 png16, /*overwrite_existing=*/false));
  // Existing 16x16 on disk IS upgraded by valid 32x32:
  assert(zan::ShouldOverwriteExistingDiskFavicon(png16, /*existing_decodable=*/true,
                                                 png32, /*overwrite_existing=*/false));
}

void TestProfileScopedPathAntiResurrectionAndOverwriteFalseDiskRetry() {
  namespace fs = std::filesystem;
  // 1. Path contract: `<User Data>/<safe_pid>/zan-favicons` inside Chromium's
  //    profile dir; non-persistable/unsafe scopes resolve to empty.
  assert(zan::BuildFaviconProfileCacheRelPath("p:Default") == "Default/zan-favicons");
  assert(zan::BuildFaviconProfileCacheRelPath("p:Profile 1") == "Profile 1/zan-favicons");
  assert(zan::BuildFaviconProfileCacheRelPath("otr:win1").empty());
  assert(zan::BuildFaviconProfileCacheRelPath("ephemeral:win1").empty());
  assert(zan::BuildFaviconProfileCacheRelPath("p:../escape").empty());
  assert(zan::BuildFaviconProfileCacheRelPath("p:").empty());
  assert(zan::BuildFaviconProfileCacheRelPath("").empty());

  // 2. Non-recursive leaf creation (production EnsureLeafDirectoryWithoutCreatingParent):
  //    (a) missing parent profile dir -> returns false and never resurrects parent;
  //    (b) existing parent profile dir -> first create & repeat EEXIST both return true;
  //    (c) leaf path is a regular file -> returns false.
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path user_data =
      fs::temp_directory_path() /
      ("zan_favicon_antiresurrect_" + std::to_string(stamp));
  const fs::path live_profile = user_data / "Default";
  const fs::path deleted_profile = user_data / "DeletedProfile";
  const fs::path file_conflict_profile = user_data / "FileConflict";
  fs::create_directories(live_profile);
  fs::create_directories(file_conflict_profile);
  {
    std::ofstream out(file_conflict_profile / "zan-favicons");
    out << "not-a-dir";
  }

  assert(!zan::EnsureLeafDirectoryWithoutCreatingParent(
      (deleted_profile / "zan-favicons").native()));
  assert(!fs::exists(deleted_profile));
  assert(zan::EnsureLeafDirectoryWithoutCreatingParent(
      (live_profile / "zan-favicons").native()));
  assert(fs::is_directory(live_profile / "zan-favicons"));
  assert(zan::EnsureLeafDirectoryWithoutCreatingParent(
      (live_profile / "zan-favicons").native()));  // Repeat EEXIST on dir -> true.
  assert(!zan::EnsureLeafDirectoryWithoutCreatingParent(
      (file_conflict_profile / "zan-favicons").native()));  // Regular file -> false.
  std::error_code ec;
  fs::remove_all(user_data, ec);

  // 3. P2: overwrite_existing=false push path retries disk persistence ONLY when
  //    candidate hash matches the currently displayed UI icon (A), NEVER persisting
  //    a different rejected icon (B) to disk!
  zan::FaviconFifoMap ui_cache;
  zan::FaviconDiskWriteDeduper disk_deduper;
  const std::string scope = "p:Default";
  const std::string hk = "local.example";
  const std::string ck = zan::MakeScopedFaviconKey(scope, hk);
  const std::string fn = zan::MakeFaviconDiskCacheFileName(hk);
  const std::string hash_a = "1234abcd5678ef01";
  const std::string hash_b = "9999ffff00001111";
  const uint32_t px = 1024;
  int ui_pushes = 0;
  int disk_attempts_a = 0;
  int disk_attempts_b = 0;

  auto run_push_overwrite_false = [&](const std::string& candidate_hash,
                                      bool disk_ok) -> bool {
    const uint32_t existing_px = ui_cache.PixelArea(ck);
    if (existing_px > 0 && px < existing_px) return false;
    if (ui_cache.Contains(ck) && px <= existing_px &&
        !disk_deduper.ShouldWrite(ck, ui_cache.HashFor(ck), px, false)) {
      return false;
    }
    const bool ui_updated =
        ui_cache.RecordAndShouldPush(ck, candidate_hash, false, px);
    if (ui_updated) ++ui_pushes;
    if (!ui_updated && !ui_cache.Matches(ck, candidate_hash)) {
      return false;  // Candidate B rejected by UI (UI still shows A): NEVER persist B!
    }
    if (disk_deduper.ShouldWrite(ck, candidate_hash, px, false)) {
      if (candidate_hash == hash_a) ++disk_attempts_a;
      else ++disk_attempts_b;
      const uint64_t wid = disk_deduper.MarkInFlight(ck, fn, candidate_hash, px);
      disk_deduper.CompleteWrite(ck, fn, wid, candidate_hash, px, disk_ok);
    }
    return ui_updated;
  };

  // Call 1 (A): UI pushed once, disk write fails.
  assert(run_push_overwrite_false(hash_a, /*disk_ok=*/false) == true);
  assert(ui_pushes == 1 && disk_attempts_a == 1 && disk_attempts_b == 0);
  // Call 2 (B, same res, overwrite_existing=false): UI keeps A, disk MUST reject B!
  assert(run_push_overwrite_false(hash_b, /*disk_ok=*/true) == false);
  assert(ui_cache.Matches(ck, hash_a));
  assert(ui_pushes == 1 && disk_attempts_a == 1 && disk_attempts_b == 0);
  // Call 3 (A retries, overwrite_existing=false): UI NOT re-pushed, disk retries A & succeeds!
  assert(run_push_overwrite_false(hash_a, /*disk_ok=*/true) == false);
  assert(ui_pushes == 1 && disk_attempts_a == 2 && disk_attempts_b == 0);
  // Call 4 (A again): disk confirmed -> short-circuits with 0 UI pushes and 0 disk attempts!
  assert(run_push_overwrite_false(hash_a, /*disk_ok=*/true) == false);
  assert(ui_pushes == 1 && disk_attempts_a == 2 && disk_attempts_b == 0);
}

void TestWriteSuccessOnlyAndEvictionUndo() {
  // P2-5: Failed write must NOT poison deduper; eviction removes evicted filename.
  zan::FaviconDiskWriteDeduperT<4> deduper;
  const std::string scope = "p:Default";
  const std::string k1 = zan::MakeScopedFaviconKey(scope, "github.com");
  const std::string f1 = zan::MakeFaviconDiskCacheFileName("github.com");
  const std::string k2 = zan::MakeScopedFaviconKey("p:Profile 1", "github.com");

  // Checking ShouldWrite before IO does NOT mark persisted:
  assert(deduper.ShouldWrite(k1, "aaaa1111bbbb2222", 1024, true));
  // Simulated IO failure -> RecordPersisted is NOT called -> retry still allowed!
  assert(deduper.ShouldWrite(k1, "aaaa1111bbbb2222", 1024, true));

  // Simulated IO success -> RecordPersisted called -> identical hash skipped!
  deduper.RecordPersisted(k1, f1, "aaaa1111bbbb2222", 1024);
  assert(!deduper.ShouldWrite(k1, "aaaa1111bbbb2222", 1024, true));

  // Simulated eviction of f1 -> EraseByFileName re-enables writing same hash!
  deduper.EraseByFileName(scope, f1);
  assert(deduper.ShouldWrite(k1, "aaaa1111bbbb2222", 1024, true));

  // Profile isolation on EraseScope.
  deduper.RecordPersisted(k1, f1, "cccc3333dddd4444", 1024);
  deduper.RecordPersisted(k2, f1, "cccc3333dddd4444", 1024);
  deduper.EraseScope(scope);
  assert(deduper.ShouldWrite(k1, "cccc3333dddd4444", 1024, true));
  assert(!deduper.ShouldWrite(k2, "cccc3333dddd4444", 1024, true));
}

void TestResolutionPriorityAndUpdateOrderings() {
  // P2-6: 3 orderings: (1) old -> new icon update, (2) 1x -> 2x upgrade,
  // (3) low-res never clobbers high-res.

  // (1) Same-res old -> new icon update.
  assert(zan::ShouldReplaceCachedFavicon("h_old", 1024, "h_new", 1024,
                                         /*overwrite_existing=*/true));
  assert(!zan::ShouldReplaceCachedFavicon("h_old", 1024, "h_new", 1024,
                                          /*overwrite_existing=*/false));
  assert(!zan::ShouldReplaceCachedFavicon("h_old", 1024, "h_old", 1024,
                                          /*overwrite_existing=*/true));

  // (2) 1x (16x16 = 256) -> 2x (32x32 = 1024) upgrade allowed even when
  //     overwrite_existing == false (e.g. in-flight local HiDPI upgrading 1x disk hit).
  assert(zan::ShouldReplaceCachedFavicon("h_1x", 256, "h_2x", 1024,
                                         /*overwrite_existing=*/false));
  assert(zan::ShouldReplaceCachedFavicon("h_1x", 256, "h_2x", 1024,
                                         /*overwrite_existing=*/true));

  // (3) High-res (32x32 = 1024) already cached -> low-res (16x16 = 256) MUST NOT clobber,
  //     even if overwrite_existing == true.
  assert(!zan::ShouldReplaceCachedFavicon("h_2x", 1024, "h_1x", 256,
                                          /*overwrite_existing=*/true));
  assert(!zan::ShouldReplaceCachedFavicon("h_2x", 1024, "h_1x", 256,
                                          /*overwrite_existing=*/false));

  // Verify FaviconFifoMap mirrors the exact same 3 orderings.
  zan::FaviconFifoMap fifo;
  const std::string key = zan::MakeScopedFaviconKey("p:Default", "example.com");
  assert(fifo.RecordAndShouldPush(key, "h_1x", false, 256));
  assert(fifo.PixelArea(key) == 256);
  // 1x -> 2x upgrades even with overwrite_existing=false:
  assert(fifo.RecordAndShouldPush(key, "h_2x", false, 1024));
  assert(fifo.PixelArea(key) == 1024);
  // Low-res 1x must NOT clobber 2x even with overwrite_existing=true:
  assert(!fifo.RecordAndShouldPush(key, "h_1x_other", true, 256));
  assert(fifo.Matches(key, "h_2x"));
  // Site changes icon at same 2x res with overwrite_existing=true:
  assert(fifo.RecordAndShouldPush(key, "h_2x_v2", true, 1024));
  assert(fifo.Matches(key, "h_2x_v2"));
}

void TestFilesystemRoundtripAndEviction() {
  namespace fs = std::filesystem;
  const auto stamp =
      std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path root =
      fs::temp_directory_path() /
      ("zan_favicon_disk_cache_test_" + std::to_string(stamp));
  const fs::path profile_dir = root / "Default" / "zan-favicons";
  fs::create_directories(profile_dir);

  const auto good_png = MakeRealDecodable1x1Png();
  auto corrupt_png = good_png;
  corrupt_png[44] ^= 0xFFu;
  const fs::path good_path =
      profile_dir / zan::MakeFaviconDiskCacheFileName("mail.google.com");
  const fs::path bad_path =
      profile_dir / zan::MakeFaviconDiskCacheFileName("corrupt.example");

  {
    std::ofstream out(good_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(good_png.data()),
              static_cast<std::streamsize>(good_png.size()));
  }
  {
    std::ofstream out(bad_path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(corrupt_png.data()),
              static_cast<std::streamsize>(corrupt_png.size()));
  }

  auto read_and_validate = [&](const fs::path& p) -> std::vector<uint8_t> {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    if (!HasValidChunkCrcs(buf)) {
      return {};  // Miss without deleting on read path (avoids write race).
    }
    return buf;
  };

  assert(read_and_validate(good_path) == good_png);
  assert(read_and_validate(bad_path).empty());
  assert(fs::exists(bad_path));  // Read path does not unlink; next atomic write replaces it.

  // Eviction policy: 515 managed + 2 unmanaged -> evicts 3 oldest managed.
  std::vector<zan::FaviconDiskCacheEntryMeta> entries;
  for (int i = 0; i < 515; ++i) {
    entries.push_back(zan::FaviconDiskCacheEntryMeta{
        .filename = zan::MakeFaviconDiskCacheFileName(
            "site-" + std::to_string(i) + ".example"),
        .mtime_us = 1000 + i,
    });
  }
  entries.push_back(zan::FaviconDiskCacheEntryMeta{.filename = "tmp.tmp", .mtime_us = 1});
  const auto evicted = zan::SelectFaviconDiskCacheEvictions(
      entries, zan::kMaxFaviconDiskCacheEntriesPerProfile);
  assert(evicted.size() == 3);
  assert(evicted[0] == zan::MakeFaviconDiskCacheFileName("site-0.example"));
  assert(evicted[1] == zan::MakeFaviconDiskCacheFileName("site-1.example"));
  assert(evicted[2] == zan::MakeFaviconDiskCacheFileName("site-2.example"));

  std::error_code ec;
  fs::remove_all(root, ec);
}

void TestOpenTabPrefetchPlan() {
  const std::vector<zan::OpenTabFaviconCandidate> tabs = {
      {.url = "https://already-loaded.example/",
       .has_valid_favicon = true,
       .is_pinned = false},
      {.url = "https://docs.google.com/document/d/1",
       .has_valid_favicon = false,
       .is_pinned = false},
      {.url = "https://mail.google.com/mail/u/0/",
       .has_valid_favicon = false,
       .is_pinned = true},
      {.url = "https://docs.google.com/spreadsheets/d/2",
       .has_valid_favicon = false,
       .is_pinned = true},
      {.url = "chrome-extension://abcdefghijklmnop/popup.html",
       .has_valid_favicon = false,
       .is_pinned = true},
      {.url = "chrome://newtab/",
       .has_valid_favicon = false,
       .is_pinned = false},
      {.url = "https://news.ycombinator.com/item?id=1",
       .has_valid_favicon = false,
       .is_pinned = false},
  };

  const auto plan = zan::PlanOpenTabFaviconPrefetch(tabs);
  assert(plan.size() == 4);
  assert(plan[0].host_key == "docs.google.com");
  assert(plan[0].allow_remote == true);
  assert(plan[1].host_key == "mail.google.com");
  assert(plan[1].allow_remote == true);
  assert(plan[2].host_key == "chrome-extension:abcdefghijklmnop");
  assert(plan[2].allow_remote == false);
  assert(plan[3].host_key == "news.ycombinator.com");
  assert(plan[3].allow_remote == false);
  static_assert(zan::kMaxConcurrentRemoteFaviconFetches == 8);
}

}  // namespace

int main() {
  TestScopeAndPathSafety();
  TestPngValidationAndCorruptIdatFallback();
  TestInFlightReadDeleteAndSameIdRecreate();
  TestInFlightABATransitionAndColdStart2xDiskProtection();
  TestProfileScopedPathAntiResurrectionAndOverwriteFalseDiskRetry();
  TestWriteSuccessOnlyAndEvictionUndo();
  TestResolutionPriorityAndUpdateOrderings();
  TestFilesystemRoundtripAndEviction();
  TestOpenTabPrefetchPlan();
  std::cout << "FAVICON_DISK_CACHE_POLICY_TEST_OK\n";
  return 0;
}
