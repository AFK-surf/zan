#!/usr/bin/env python3
"""Offline C++20 behavior test for VizProcessTransportFactory software-compositing re-entrancy.

Compiles Zan's patched VizProcessTransportFactory hunks (extracted directly from engine/patches
via patch_source, not copied) against a minimal mock GPU channel factory and verifies:
  1. Original M159 crash path: EstablishGpuChannelSync() synchronously re-enters
     OnEstablishedGpuChannel(compositor, sw_channel), disables GPU compositing, installs
     software sink once with sw_channel, and SharedMainThreadRasterContextProvider() returns
     nullptr with 0 CHECK failures and 0 duplicate DisableGpuCompositing() calls.
  2. Retry ownership path (P1): OnEstablishedGpuChannel(compositor, nullptr) retries via
     EstablishGpuChannelSync(), re-entrantly disables GPU compositing and returns retry_channel;
     OnEstablishedGpuChannel receives non-null retry_channel, avoids null-channel FATAL, does not
     double-disable GPU compositing, and installs the software sink once with retry_channel.
  3. Hardware GPU normal path: OnEstablishedGpuChannel(compositor, hw_channel) creates
     main_context_provider_ without moving from gpu_channel_host, leaving hw_channel non-null for
     CreateClientSharedImageInterface() and installing the hardware sink once.
  4. Compositor teardown during retry: if compositor_weak_ptr expires during
     TryCreateContextsForGpuCompositing(), OnEstablishedGpuChannel() returns safely.
"""
from cpp_host_harness import compile_and_run, upto
from patch_sources import patch_source

HDR = patch_source("content/browser/compositor/viz_process_transport_factory.h")
CC = patch_source("content/browser/compositor/viz_process_transport_factory.cc")

decl_try_create = (
    upto(
        HDR,
        "  gpu::ContextResult TryCreateContextsForGpuCompositing(",
        "gpu_channel_host);",
    )
    + "gpu_channel_host);\n"
)
shared_hunk = upto(
    CC,
    "  if (!main_context_provider_) {",
    "    // null.",
) + "    // null.\n  }\n"
on_established_raw = (
    upto(
        CC,
        "  if (gpu_compositing) {",
        "    }\n  }\n",
    )
    + "    }\n  }\n"
)
# Re-insert the single unchanged line between the two -U3 hunks in OnEstablishedGpuChannel.
on_established_hunk = on_established_raw.replace(
    "      gpu_channel_establish_factory_->EstablishGpuChannel(\n"
    "\n"
    "                         weak_ptr_factory_.GetWeakPtr(), compositor_weak_ptr));",
    "      gpu_channel_establish_factory_->EstablishGpuChannel(\n"
    "          base::BindOnce(&VizProcessTransportFactory::OnEstablishedGpuChannel,\n"
    "                         weak_ptr_factory_.GetWeakPtr(), compositor_weak_ptr));",
)
assert "base::BindOnce(&VizProcessTransportFactory::OnEstablishedGpuChannel," in on_established_hunk
try_sig_and_check = (
    upto(
        CC,
        "gpu::ContextResult\nVizProcessTransportFactory::TryCreateContextsForGpuCompositing(",
        "CHECK(!is_gpu_compositing_disabled_, base::NotFatalUntil::M159);",
    )
    + "CHECK(!is_gpu_compositing_disabled_, base::NotFatalUntil::M159);\n"
)
try_cc = CC.split("VizProcessTransportFactory::TryCreateContextsForGpuCompositing(", 1)[1]
try_retry_hunk = (
    "    gpu_channel_host =\n"
    + upto(
        try_cc,
        "        gpu_channel_establish_factory_->EstablishGpuChannelSync();",
        "\n  if (!gpu_channel_host) {",
    )
)
# Capture full CreateContextProvider(...) + SetDefaultTaskRunner(...) statement.
try_create_main_hunk = (
    "    main_context_provider_ = CreateContextProvider("
    + CC.split("main_context_provider_ = CreateContextProvider(", 1)[1].split(
        "SetDefaultTaskRunner(resize_task_runner_);", 1
    )[0]
    + "SetDefaultTaskRunner(resize_task_runner_);\n"
)

source = (
    r'''#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

template <class T>
using scoped_refptr = std::shared_ptr<T>;

int g_check_failures = 0;
#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      ++g_check_failures;                                                      \
      std::fprintf(stderr, "CHECK failed: %s\n", #cond);                       \
    }                                                                          \
  } while (0)
#define UMA_HISTOGRAM_BOOLEAN(name, val)                                       \
  do {                                                                         \
    (void)(name);                                                              \
    (void)(val);                                                               \
  } while (0)

namespace base {
enum class NotFatalUntil { M159 };
struct SingleThreadTaskRunner {};
template <class T>
class WeakPtr {
 public:
  WeakPtr() = default;
  explicit WeakPtr(std::shared_ptr<T*> slot) : slot_(std::move(slot)) {}
  T* get() const { return slot_ ? *slot_ : nullptr; }
  explicit operator bool() const { return get() != nullptr; }
 private:
  std::shared_ptr<T*> slot_;
};
template <class T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* owner) : slot_(std::make_shared<T*>(owner)) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(slot_); }
  void InvalidateWeakPtrs() { *slot_ = nullptr; }
 private:
  std::shared_ptr<T*> slot_;
};
template <class Method, class WeakObj, class WeakArg>
auto BindOnce(Method m, WeakObj obj, WeakArg arg) {
  return [m, obj, arg](auto ch) {
    if (auto* self = obj.get()) (self->*m)(arg, std::move(ch));
  };
}
}  // namespace base

namespace gpu {
enum class ContextResult { kSuccess, kTransientFailure, kFatalFailure, kSurfaceFailure };
inline bool IsFatalOrSurfaceFailure(ContextResult r) {
  return r == ContextResult::kFatalFailure || r == ContextResult::kSurfaceFailure;
}
struct SharedImageInterface {};
struct GpuChannelHost {
  std::string tag;
  bool gpu_compositing_enabled = false;
  scoped_refptr<SharedImageInterface> CreateClientSharedImageInterface() {
    return std::make_shared<SharedImageInterface>();
  }
};
struct GpuChannelEstablishFactory {
  std::function<scoped_refptr<GpuChannelHost>()> on_sync;
  int async_establish_calls = 0;
  scoped_refptr<GpuChannelHost> EstablishGpuChannelSync() {
    return on_sync ? on_sync() : nullptr;
  }
  template <class Cb>
  void EstablishGpuChannel(Cb&&) {
    ++async_establish_calls;
  }
};
}  // namespace gpu

namespace viz {
namespace command_buffer_metrics {
enum class ContextType { BROWSER_MAIN_THREAD };
}
struct RasterContextProvider {
  scoped_refptr<gpu::GpuChannelHost> channel;
  void SetDefaultTaskRunner(scoped_refptr<base::SingleThreadTaskRunner>) {}
};
using ContextProviderCommandBuffer = RasterContextProvider;
}  // namespace viz

namespace ui {
struct Compositor {
  struct SinkInstall {
    bool gpu_compositing = false;
    scoped_refptr<gpu::GpuChannelHost> channel;
  };
  std::vector<SinkInstall> installs;
  base::WeakPtrFactory<Compositor> weak_factory{this};
  base::WeakPtr<Compositor> GetWeakPtr() { return weak_factory.GetWeakPtr(); }
};
}  // namespace ui

namespace content {

class VizProcessTransportFactory {
 public:
  explicit VizProcessTransportFactory(gpu::GpuChannelEstablishFactory* factory)
      : gpu_channel_establish_factory_(factory) {}

  scoped_refptr<viz::RasterContextProvider> SharedMainThreadRasterContextProvider() {
    if (is_gpu_compositing_disabled_) {
      return nullptr;
    }
'''
    + shared_hunk
    + r'''    return main_context_provider_;
  }

  void OnEstablishedGpuChannel(
      base::WeakPtr<ui::Compositor> compositor_weak_ptr,
      scoped_refptr<gpu::GpuChannelHost> gpu_channel_host) {
    ui::Compositor* compositor = compositor_weak_ptr.get();
    if (!compositor) return;
    bool gpu_compositing = !is_gpu_compositing_disabled_;
'''
    + on_established_hunk
    + r'''
    if (!gpu_compositing && !gpu_channel_host) {
      ++null_sw_channel_fatals_;
      return;
    }
    if (!gpu_channel_host) {
      ++null_sii_derefs_;
      return;
    }
    auto sii = gpu_channel_host->CreateClientSharedImageInterface();
    (void)sii;
    compositor->installs.push_back({gpu_compositing, gpu_channel_host});
  }

  int disable_gpu_compositing_calls() const { return disable_gpu_compositing_calls_; }
  int null_sw_channel_fatals() const { return null_sw_channel_fatals_; }
  int null_sii_derefs() const { return null_sii_derefs_; }
  bool is_gpu_compositing_disabled() const { return is_gpu_compositing_disabled_; }

 private:
'''
    + decl_try_create
    + r'''

  void DisableGpuCompositing(ui::Compositor*) {
    ++disable_gpu_compositing_calls_;
    is_gpu_compositing_disabled_ = true;
    main_context_provider_.reset();
  }

  scoped_refptr<viz::ContextProviderCommandBuffer> CreateContextProvider(
      scoped_refptr<gpu::GpuChannelHost> channel,
      bool,
      viz::command_buffer_metrics::ContextType) {
    auto p = std::make_shared<viz::ContextProviderCommandBuffer>();
    p->channel = std::move(channel);
    return p;
  }

  gpu::GpuChannelEstablishFactory* gpu_channel_establish_factory_ = nullptr;
  scoped_refptr<viz::ContextProviderCommandBuffer> main_context_provider_;
  scoped_refptr<base::SingleThreadTaskRunner> resize_task_runner_ =
      std::make_shared<base::SingleThreadTaskRunner>();
  bool is_gpu_compositing_disabled_ = false;
  int disable_gpu_compositing_calls_ = 0;
  int null_sw_channel_fatals_ = 0;
  int null_sii_derefs_ = 0;
  base::WeakPtrFactory<VizProcessTransportFactory> weak_ptr_factory_{this};
};

'''
    + try_sig_and_check
    + r'''
  if (!gpu_channel_host) {
'''
    + try_retry_hunk
    + r'''
  if (!gpu_channel_host) {
    return gpu::ContextResult::kFatalFailure;
  }
  if (!gpu_channel_host->gpu_compositing_enabled) {
    return gpu::ContextResult::kFatalFailure;
  }
  if (!main_context_provider_) {
'''
    + try_create_main_hunk
    + r'''  }
  return gpu::ContextResult::kSuccess;
}

}  // namespace content

#define EXPECT(cond)                                                           \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond);             \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

int main() {
  // 1. Original M159 crash path: SharedMainThreadRasterContextProvider ->
  //    EstablishGpuChannelSync() synchronously re-enters OnEstablishedGpuChannel
  //    which falls back to software compositing.
  {
    g_check_failures = 0;
    gpu::GpuChannelEstablishFactory gpu_factory;
    content::VizProcessTransportFactory transport(&gpu_factory);
    ui::Compositor compositor;
    auto sw_channel = std::make_shared<gpu::GpuChannelHost>(
        gpu::GpuChannelHost{"sw_channel", /*gpu_compositing_enabled=*/false});
    gpu_factory.on_sync = [&]() {
      transport.OnEstablishedGpuChannel(compositor.GetWeakPtr(), sw_channel);
      return sw_channel;
    };
    auto provider = transport.SharedMainThreadRasterContextProvider();
    EXPECT(provider == nullptr);
    EXPECT(g_check_failures == 0);
    EXPECT(transport.is_gpu_compositing_disabled());
    EXPECT(transport.disable_gpu_compositing_calls() == 1);
    EXPECT(transport.null_sw_channel_fatals() == 0);
    EXPECT(transport.null_sii_derefs() == 0);
    EXPECT(compositor.installs.size() == 1);
    EXPECT(!compositor.installs[0].gpu_compositing);
    EXPECT(compositor.installs[0].channel == sw_channel);
  }

  // 2. Astra P1 retry path: OnEstablishedGpuChannel(compositor, nullptr) enters
  //    TryCreateContextsForGpuCompositing() retry EstablishGpuChannelSync();
  //    during retry, a re-entrant callback disables GPU compositing and retry
  //    returns retry_channel. Caller must observe retry_channel, not nullptr.
  {
    g_check_failures = 0;
    gpu::GpuChannelEstablishFactory gpu_factory;
    content::VizProcessTransportFactory transport(&gpu_factory);
    ui::Compositor compositor;
    ui::Compositor other_compositor;
    auto retry_channel = std::make_shared<gpu::GpuChannelHost>(
        gpu::GpuChannelHost{"retry_channel", /*gpu_compositing_enabled=*/false});
    bool retried = false;
    gpu_factory.on_sync = [&]() {
      EXPECT(!retried);
      retried = true;
      // Re-entrant pending callback for another compositor disables GPU compositing.
      transport.OnEstablishedGpuChannel(other_compositor.GetWeakPtr(), retry_channel);
      return retry_channel;
    };
    transport.OnEstablishedGpuChannel(compositor.GetWeakPtr(), nullptr);
    EXPECT(retried);
    EXPECT(g_check_failures == 0);
    EXPECT(transport.is_gpu_compositing_disabled());
    EXPECT(transport.disable_gpu_compositing_calls() == 1);
    EXPECT(transport.null_sw_channel_fatals() == 0);
    EXPECT(transport.null_sii_derefs() == 0);
    EXPECT(compositor.installs.size() == 1);
    EXPECT(!compositor.installs[0].gpu_compositing);
    EXPECT(compositor.installs[0].channel == retry_channel);
  }

  // 3. Hardware GPU normal path: CreateContextProvider must not std::move
  //    gpu_channel_host out of OnEstablishedGpuChannel.
  {
    g_check_failures = 0;
    gpu::GpuChannelEstablishFactory gpu_factory;
    content::VizProcessTransportFactory transport(&gpu_factory);
    ui::Compositor compositor;
    auto hw_channel = std::make_shared<gpu::GpuChannelHost>(
        gpu::GpuChannelHost{"hw_channel", /*gpu_compositing_enabled=*/true});
    transport.OnEstablishedGpuChannel(compositor.GetWeakPtr(), hw_channel);
    EXPECT(g_check_failures == 0);
    EXPECT(!transport.is_gpu_compositing_disabled());
    EXPECT(transport.disable_gpu_compositing_calls() == 0);
    EXPECT(transport.null_sw_channel_fatals() == 0);
    EXPECT(transport.null_sii_derefs() == 0);
    EXPECT(compositor.installs.size() == 1);
    EXPECT(compositor.installs[0].gpu_compositing);
    EXPECT(compositor.installs[0].channel == hw_channel);
  }

  // 4. Compositor destroyed during re-entrant retry: OnEstablishedGpuChannel
  //    returns safely without touching the destroyed compositor.
  {
    g_check_failures = 0;
    gpu::GpuChannelEstablishFactory gpu_factory;
    content::VizProcessTransportFactory transport(&gpu_factory);
    ui::Compositor compositor;
    auto retry_channel = std::make_shared<gpu::GpuChannelHost>(
        gpu::GpuChannelHost{"retry_channel", /*gpu_compositing_enabled=*/false});
    gpu_factory.on_sync = [&]() {
      compositor.weak_factory.InvalidateWeakPtrs();
      return retry_channel;
    };
    transport.OnEstablishedGpuChannel(compositor.GetWeakPtr(), nullptr);
    EXPECT(g_check_failures == 0);
    EXPECT(compositor.installs.empty());
    EXPECT(transport.disable_gpu_compositing_calls() == 0);
  }

  std::puts("VIZ_REENTRANCY_TEST_PASS (4 scenarios: reentrant-fallback, p1-retry-channel, hw-no-move, compositor-destroyed)");
  return 0;
}
'''
)

compile_and_run(source, "viz_reentrancy_test")
