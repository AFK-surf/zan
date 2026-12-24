import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
GPU = ROOT / "engine/overlay/gpu"
PATCH = (ROOT / "engine/patches/0012-mac-gpu.patch").read_text(encoding="utf-8")
SERVICE = (GPU / "ipc/service/zan/zan_gpu_service.mm").read_text(encoding="utf-8")
WRITE = (GPU / "command_buffer/service/shared_image/zan/zan_metal.mm").read_text(encoding="utf-8")
SLOTS = (GPU / "ipc/service/zan/zan_submissions.h").read_text(encoding="utf-8")


class MacGpuContract(unittest.TestCase):
    def test_remote_health(self):
        host = ROOT / "engine/overlay/chrome/browser/ui/zan"
        src = (host / "zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
        start = src.split("ZanInvarLoader::ForSurface(", 1)[1]
        self.assertLess(start.index("EvaluateMacRemoteStart("), start.index("RemoteHost::Get().Start()"))
        self.assertIn("MacRemoteGpuHealthPolicy health_", src)
        for event in ("CreateBufferFailed", "DrawRejected", "ChannelConnectFailed", "ChannelLost"):
            self.assertIn(f"health_.On{event}(", src)
        self.assertIn("TripCircuitBreaker(decision.reason)", src)
        resolve = src.split("void Resolve(", 1)[1]
        self.assertLess(resolve.index("SetTransferableResource("), resolve.index("health_.OnFramePresented()"))

    def test_browser_only(self):
        host = ROOT / "engine/overlay/chrome/browser/ui/zan"
        browser = (host / "zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
        self.assertEqual(PATCH.count("ZanAllowed(channel_->client_type())"), 2)
        self.assertNotIn("FeatureList", browser)
        self.assertIn("Contents/Frameworks/libzan_remote.dylib", browser)
        self.assertNotIn("libzan_invar_shell.dylib", (host / "zan_switches.cc").read_text())
        mask = browser.split("constexpr uint32_t kRemoteSurfaces =")[1].split(";")[0]
        self.assertEqual({bit.strip() for bit in mask.split("|")},
                         {"ZAN_REMOTE_" + name for name in
                          "SIDEBAR OVERLAY LITTLE_ZAN NTP PEEK_RAIL TOAST DRAG_CARD TOP_TOOLBAR SPLIT_HEADER SPACE_TIP DOWNLOAD_FLIGHT".split()})
        self.assertIn("debug_label == kZanUISharedImage", PATCH)
        branch = PATCH.split("Tag::kZanFrame:")[1].split("break;")[0]
        self.assertLess(branch.index("!ZanAllowed(channel_->client_type()"), branch.index("OnError();"))
        self.assertLess(branch.index("return;"), branch.index("zan_->Submit"))
        self.assertLess(branch.index("return;"), branch.index("if (!zan_)"))
        self.assertNotIn("OnError()", branch.split("if (!zan_)")[1])
        self.assertNotIn("|| !zan_", branch)
        self.assertLess(SERVICE.index("GetSize() > ZAN_MAX_FRAME"), SERVICE.index("packet.Map()"))
        self.assertNotIn("GetIOSurface(", WRITE)

    def test_scanout_usage_matches_producer_and_consumer(self):
        browser = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
        usage = "SHARED_IMAGE_USAGE_DISPLAY_READ | SHARED_IMAGE_USAGE_WEBGPU_WRITE | SHARED_IMAGE_USAGE_SCANOUT"
        producer = " ".join(browser.replace("gpu::", "").split())
        consumer = " ".join(PATCH.replace("\n+", "\n").split())
        self.assertIn(f"kPremul_SkAlphaType, {usage}, kZanUISharedImage)", producer)
        self.assertIn(f"backing->usage() != ({usage})) {{ return nullptr;", consumer)

    def test_remote_buffer_lifetime(self):
        browser = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
        packet = browser.split("static int Packet(", 1)[1].split("int Reject(", 1)[0]
        self.assertNotIn("CreateSharedImage", packet)
        self.assertLess(packet.index("target != s.target"), packet.index("s.flow.Push("))
        submit = browser.split("void SubmitNext(", 1)[1].split("void Send(", 1)[0]
        self.assertLess(submit.index("s.pool.Acquire("), submit.index("s.flow.Start()"))
        self.assertNotIn("Reject(", submit)
        self.assertIn("buffer ? buffer->image->mailbox() : gpu::Mailbox()", browser)
        self.assertIn("channel_->SubmitZanFrame(std::move(f), {});", browser)
        self.assertEqual(browser.count("s.pool.Clear();"), 2)
        release = browser.split("void Release(uint64_t", 1)[1]
        self.assertLess(release.index("UpdateDestructionSyncToken"), release.index("key.epoch != epoch_"))
        self.assertIn("s.pool.FindInUse(buffer_id, key)", release)
        self.assertIn("buffer->image != image", release)

    def test_shade_applies_alpha_once(self):
        browser = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm").read_text(encoding="utf-8")
        shade = browser.split("void Shade(uint8_t alpha) {", 1)[1].split("\n  }", 1)[0]
        self.assertNotIn("band->SetColor(SkColor4f", shade)
        self.assertIn("band->SetColor(SkColors::kBlack);", shade)
        self.assertIn("band->SetOpacity(alpha / 255.0f);", shade)

    def test_submission_order(self):
        self.assertLess(WRITE.index("BeginAccess(false)"), WRITE.index("encodeWaitForEvent:"))
        self.assertLess(WRITE.rindex("encodeWaitForEvent:"), WRITE.index("!encode("))
        self.assertLess(WRITE.index("!encode("), WRITE.index("encodeSignalEvent:"))
        self.assertIn("if (completed)", WRITE)
        self.assertIn("MTLCommandBufferStatusCompleted", SERVICE)
        self.assertNotIn("Metal/Metal.h", SLOTS)
        self.assertNotIn("#import", SLOTS)
        self.assertNotIn("addScheduledHandler:", SERVICE)
        self.assertIn("!inner->purgeable_", WRITE)
        self.assertIn("if (!provider->GetDevice())", SERVICE)
        self.assertIn("client->Done(false, false, std::nullopt)", PATCH)
        self.assertLess(SLOTS.index("slot.write->End(ok)"), SLOTS.index("slot.client->Done(deliver"))
        self.assertEqual(SERVICE.count("newCommandQueue"), 1)
        self.assertNotIn("MTLCreateSystemDefaultDevice", SERVICE)

    def test_package(self):
        pack = (ROOT / "scripts/release/package-mac.mjs").read_text(encoding="utf-8")
        release = (ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8")
        self.assertIn('assertNativeInvarLib(gpuLibPath, "darwin")', pack)
        self.assertIn('assertNativeInvarLib(remoteLibPath, "darwin")', pack)
        self.assertIn("Contents/Frameworks/libzan_invar_gpu.dylib", SERVICE)
        self.assertNotIn("zan-invar-lib", SERVICE)
        self.assertIn('"Contents", "Frameworks", "libzan_invar_gpu.dylib"', pack)
        self.assertLess(pack.index("codesignTarget(gpuDylibOut, { withJitEntitlements: false"),
                        pack.index("codesignTarget(appPath,"))
        self.assertEqual(release.count("--invar-gpu-lib ui/out/libzan_invar_gpu.dylib"), 1)


if __name__ == "__main__":
    unittest.main()
