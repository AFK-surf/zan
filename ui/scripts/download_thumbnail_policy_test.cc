#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

#include "chrome/browser/ui/zan/zan_download_thumbnail_policy.h"
#include "chrome/browser/ui/zan/zan_favicon_policy.h"

namespace {

using namespace zan;

void TestKeyFormattingAndCollisionFreedom() {
  assert(MakeDownloadThumbRawKey("win-1", 0).empty());
  assert(MakeDownloadThumbRawKey("win-1", 1) == "zan-dl:win-1:1");
  assert(MakeDownloadThumbRawKey("win-2", 42) == "zan-dl:win-2:42");
  assert(MakeDownloadThumbRawKey("", 91) == "zan-dl:0:91");
  assert(MakeDownloadThumbRawKey("win:a\x1f" "b", 7) == "zan-dl:win_a_b:7");

  const std::string dl_key = MakeDownloadThumbRawKey("win-1", 91);
  assert(dl_key != NormalizeFaviconHostKey("http://dl:91/files"));
  assert(dl_key != NormalizeFaviconHostKey("http://zan-dl:91/files"));
  assert(dl_key != NormalizeFaviconHostKey("https://zan-dl.example/"));
}

void TestExtensionAndEligibility() {
  assert(ExtractDownloadThumbExtensionLower("demo.MP4") == "mp4");
  assert(ExtractDownloadThumbExtensionLower("/Users/lin/Downloads/hero.PNG") == "png");
  assert(ExtractDownloadThumbExtensionLower("C:\\Users\\lin\\Q4.Pdf") == "pdf");
  assert(ExtractDownloadThumbExtensionLower("archive.tar.gz") == "gz");
  assert(ExtractDownloadThumbExtensionLower("README").empty());
  assert(ExtractDownloadThumbExtensionLower(".hidden").empty());

  assert(ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                         "/tmp/demo.mp4", "demo.mp4"));
  assert(ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                         "/tmp/photo.HEIC", "photo.HEIC"));
  assert(ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                         "/tmp/spec.pdf", "spec.pdf"));
  assert(ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                         "/tmp/clip.mov", "clip"));

  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kInProgress, false,
                                          "/tmp/demo.mp4", "demo.mp4"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kCancelled, false,
                                          "/tmp/demo.mp4", "demo.mp4"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kInterrupted, false,
                                          "/tmp/demo.mp4", "demo.mp4"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, true,
                                          "/tmp/demo.mp4", "demo.mp4"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "", "demo.mp4"));

  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/object (1).zip", "object (1).zip"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/Zan.dmg", "Zan.dmg"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/setup.exe", "setup.exe"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/deck.pptx", "deck.pptx"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/notes.txt", "notes.txt"));
  assert(!ShouldGenerateDownloadThumbnail(ZanDownloadState::kComplete, false,
                                          "/tmp/data.json", "data.json"));
}

// Regression test for P1-A: wide (1600x900) and tall (300x1200) inputs must
// center-crop to a crisp 80x80 square (never downscaled to 80x45 / 20x80),
// square 800x800 scales cleanly to 80x80, and tiny 40x30 center-crops to 30x30
// without upscaling.
void TestPngValidationAndSquareCropPlan() {
  const std::vector<uint8_t> valid_png = {0x89u, 0x50u, 0x4Eu, 0x47u,
                                          0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u};
  assert(IsValidDownloadThumbPng(valid_png));
  assert(!IsValidDownloadThumbPng(std::vector<uint8_t>{}));
  const std::vector<uint8_t> jpeg_hdr = {0xFFu, 0xD8u, 0xFFu, 0xE0u,
                                         0x00u, 0x10u, 0x4Au, 0x46u};
  assert(!IsValidDownloadThumbPng(jpeg_hdr));
  std::vector<uint8_t> huge(kZanDownloadThumbMaxPngBytes + 1u, 0u);
  for (size_t i = 0; i < 8u; ++i) huge[i] = valid_png[i];
  assert(!IsValidDownloadThumbPng(huge));

  const auto wide = ComputeDownloadThumbSquareCrop(1600, 900, 80);
  assert(wide.valid && wide.needs_crop && wide.needs_resize);
  assert(wide.crop_x == 350 && wide.crop_y == 0 && wide.crop_side == 900);
  assert(wide.out_side == 80);

  const auto tall = ComputeDownloadThumbSquareCrop(300, 1200, 80);
  assert(tall.valid && tall.needs_crop && tall.needs_resize);
  assert(tall.crop_x == 0 && tall.crop_y == 450 && tall.crop_side == 300);
  assert(tall.out_side == 80);

  const auto sq = ComputeDownloadThumbSquareCrop(800, 800, 80);
  assert(sq.valid && !sq.needs_crop && sq.needs_resize);
  assert(sq.crop_x == 0 && sq.crop_y == 0 && sq.crop_side == 800);
  assert(sq.out_side == 80);

  const auto tiny = ComputeDownloadThumbSquareCrop(40, 30, 80);
  assert(tiny.valid && tiny.needs_crop && !tiny.needs_resize);
  assert(tiny.crop_x == 5 && tiny.crop_y == 0 && tiny.crop_side == 30);
  assert(tiny.out_side == 30);

  assert(!ComputeDownloadThumbSquareCrop(0, 80, 80).valid);
  assert(!ComputeDownloadThumbSquareCrop(5000, 80, 80).valid);
}

// Regression test for P1-3: stale in-flight crash marker promotes the offending
// file token into the persistent blocklist so restarts never crash-loop.
void TestWindowsShellCrashLoopGuard() {
  const std::string bad_tok =
      MakeDownloadThumbCrashToken("C:\\Users\\lin\\Downloads\\corrupt.mp4", 4096, 123456);
  const std::string ok_tok =
      MakeDownloadThumbCrashToken("C:\\Users\\lin\\Downloads\\good.mp4", 4096, 123456);
  assert(bad_tok.size() == 16 && bad_tok != ok_tok);

  ZanDownloadThumbCrashGuard guard;
  assert(!guard.IsBlocked(bad_tok));
  assert(guard.PromoteStaleInflight(bad_tok + "\r\n"));
  assert(guard.IsBlocked(bad_tok));
  assert(!guard.IsBlocked(ok_tok));
  // Duplicate promotion is idempotent.
  assert(!guard.PromoteStaleInflight(bad_tok));

  // Round-trip through serialized blocklist text (simulating next launch).
  const std::string saved = guard.SerializeBlocklist();
  ZanDownloadThumbCrashGuard next_launch;
  next_launch.LoadBlocklistText(saved);
  assert(next_launch.IsBlocked(bad_tok));
  assert(!next_launch.IsBlocked(ok_tok));
}

void TestCacheDedupEvictionAndStaleGuard() {
  ZanDownloadThumbCache cache(/*max_entries=*/3);
  std::vector<uint32_t> evicted;
  const std::vector<uint8_t> png_a = {0x89u, 0x50u, 0x4Eu, 0x47u,
                                      0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x01u};

  const ZanDownloadThumbSignature sig1{"/dl/a.png", 1024, 100};
  const uint64_t g1 = cache.BeginRequest(1, sig1, &evicted);
  assert(g1 > 0 && evicted.empty() && cache.IsPending(1) && !cache.HasThumb(1));
  assert(cache.BeginRequest(1, sig1, &evicted) == 0);

  bool evict_prev = false;
  assert(cache.Complete(1, g1, "hash-a1", &evict_prev, png_a));
  assert(!evict_prev && !cache.IsPending(1) && cache.HasThumb(1) &&
         cache.HashFor(1) == "hash-a1");
  assert(cache.CachedPng(1, sig1) != nullptr &&
         *cache.CachedPng(1, sig1) == png_a);
  assert(cache.BeginRequest(1, sig1, &evicted) == 0);

  const ZanDownloadThumbSignature sig1b{"/dl/a.png", 2048, 200};
  const uint64_t g1b = cache.BeginRequest(1, sig1b, &evicted);
  assert(g1b > g1);
  assert(cache.CachedPng(1, sig1) == nullptr);
  assert(!cache.Complete(1, g1, "stale-hash", &evict_prev));
  assert(cache.IsPending(1));
  assert(cache.Complete(1, g1b, "", &evict_prev));
  assert(evict_prev && !cache.HasThumb(1));

  const uint64_t g1c = cache.BeginRequest(1, {"/dl/a.png", 3000, 300}, &evicted);
  assert(cache.Complete(1, g1c, "h1", nullptr, png_a));
  const uint64_t g2 = cache.BeginRequest(2, {"/dl/b.mp4", 4000, 301}, &evicted);
  assert(cache.Complete(2, g2, "h2", nullptr, png_a));
  const uint64_t g3 = cache.BeginRequest(3, {"/dl/c.pdf", 5000, 302}, &evicted);
  assert(cache.Complete(3, g3, "h3", nullptr, png_a));
  assert(cache.BeginRequest(1, {"/dl/a.png", 3000, 300}, &evicted) == 0);

  evicted.clear();
  const uint64_t g4 = cache.BeginRequest(4, {"/dl/d.jpg", 6000, 303}, &evicted);
  assert(g4 > 0 && evicted.size() == 1 && evicted[0] == 2);
  assert(cache.size() == 3 && !cache.HasThumb(2));
  assert(cache.Complete(4, g4, "h4", nullptr, png_a));

  const auto pruned = cache.PruneExcept(std::unordered_set<uint32_t>{1, 4});
  assert(pruned.size() == 1 && pruned[0] == 3);
  assert(cache.size() == 2 && !cache.HasThumb(3));

  const auto cleared = cache.Clear();
  assert(cleared.size() == 2 && cache.size() == 0);
}

void TestMultiWindowIndependentLifecycle() {
  FaviconFifoMap shared_fifo;
  ZanDownloadThumbCache win_a;
  ZanDownloadThumbCache win_b;
  const std::string scope = "p:Default";
  const ZanDownloadThumbSignature sig{"/dl/clip.mp4", 42000, 500};

  const uint64_t ga = win_a.BeginRequest(91, sig);
  const uint64_t gb = win_b.BeginRequest(91, sig);
  assert(ga > 0 && gb > 0);
  assert(win_a.Complete(91, ga, "hash-91"));
  assert(win_b.Complete(91, gb, "hash-91"));

  const std::string key_a =
      MakeScopedFaviconKey(scope, MakeDownloadThumbRawKey("win-1", 91));
  const std::string key_b =
      MakeScopedFaviconKey(scope, MakeDownloadThumbRawKey("win-2", 91));
  assert(key_a != key_b);
  assert(shared_fifo.RecordAndShouldPush(key_a, "hash-91", true, 0u));
  assert(shared_fifo.RecordAndShouldPush(key_b, "hash-91", true, 0u));
  assert(shared_fifo.Contains(key_a) && shared_fifo.Contains(key_b));

  for (uint32_t id : win_a.Clear()) {
    const std::string k =
        MakeScopedFaviconKey(scope, MakeDownloadThumbRawKey("win-1", id));
    assert(shared_fifo.Erase(k));
  }
  assert(!shared_fifo.Contains(key_a));
  assert(shared_fifo.Contains(key_b));
  assert(shared_fifo.size() == 1u);
  assert(win_b.BeginRequest(91, sig) == 0);
}

void TestFifo512EvictionAndCachedPngRepush() {
  FaviconFifoMap fifo;
  ZanDownloadThumbCache cache;
  const std::string scope = "p:Default";
  const std::string raw_key = MakeDownloadThumbRawKey("win-1", 91);
  const std::string scoped_key = MakeScopedFaviconKey(scope, raw_key);
  const ZanDownloadThumbSignature sig{"/dl/clip.mp4", 42000, 500};
  const std::vector<uint8_t> png_91 = {0x89u, 0x50u, 0x4Eu, 0x47u,
                                       0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x91u};

  const uint64_t g1 = cache.BeginRequest(91, sig);
  assert(g1 > 0);
  assert(cache.Complete(91, g1, "hash-91", nullptr, png_91));
  assert(fifo.RecordAndShouldPush(scoped_key, "hash-91", true, 0u));
  assert(fifo.Contains(scoped_key));

  for (size_t i = 0; i < kMaxFaviconCacheEntries; ++i) {
    const std::string site_key = MakeScopedFaviconKey(
        scope, "site-" + std::to_string(i) + ".example");
    assert(fifo.RecordAndShouldPush(site_key, "h" + std::to_string(i), true,
                                    1024u));
  }
  assert(!fifo.Contains(scoped_key));

  // Evicted from 512-slot FIFO: cached PNG bytes allow instant re-push without
  // firing a new OS thumbnail request.
  const auto* cached = cache.CachedPng(91, sig);
  assert(cached != nullptr && *cached == png_91);
  assert(fifo.RecordAndShouldPush(scoped_key, "hash-91", true, 0u));
  assert(fifo.Contains(scoped_key));
  assert(cache.BeginRequest(91, sig) == 0);
}

}  // namespace

int main() {
  TestKeyFormattingAndCollisionFreedom();
  TestExtensionAndEligibility();
  TestPngValidationAndSquareCropPlan();
  TestWindowsShellCrashLoopGuard();
  TestCacheDedupEvictionAndStaleGuard();
  TestMultiWindowIndependentLifecycle();
  TestFifo512EvictionAndCachedPngRepush();
  std::cout << "download_thumbnail_policy_test: ok\n";
  return 0;
}
