#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <vector>
#include <optional>
#include <cassert>
#include <memory>
#include <dlfcn.h>
#include "gpu/command_buffer/service/shared_image/zan/zan_target.h"
#include "gpu/ipc/service/zan/zan_gpu_api.h"
#include "gpu/ipc/service/zan/zan_submissions.h"
#include "iv_wire.h"

struct TestWrite {
  int* outcome;
  void End(bool ok) {
    assert(*outcome == -1);
    *outcome = ok;
  }
};

struct TestClient {
  int* reply;
  bool is_connected() const { return true; }
  TestClient* operator->() { return this; }
  void Done(bool success, bool, std::optional<std::vector<uint8_t>>) {
    assert(*reply == -1);
    *reply = success;
  }
  void reset() { reply = nullptr; }
};

struct TestSlot {
  ZanLease key;
  std::unique_ptr<TestWrite> write;
  id<MTLCommandBuffer> buffer;
  TestClient client;
  bool cancelled = false;
};

static void Run(const ZanGpuApi* api, id<MTLDevice> device, uint64_t epoch) {
  auto queue = [device newCommandQueue];
  auto reader = [device newCommandQueue];
  auto fence = [device newSharedEvent];
  auto gate = [device newSharedEvent];
  auto gpu = api->create((__bridge void*)device, (__bridge void*)queue, epoch);
  assert(gpu && reader && fence);
  NSDictionary* info = @{(id)kIOSurfaceWidth: @64, (id)kIOSurfaceHeight: @64,
                         (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @(0x42475241u)};
  auto surface = IOSurfaceCreate((__bridge CFDictionaryRef)info);
  auto target = gpu::ZanTarget(device, surface);
  auto sample = gpu::ZanTarget(device, surface);
  assert(target && sample && target.iosurface == sample.iosurface);
  CFRelease(surface);
  NSString* source = @"#include <metal_stdlib>\nusing namespace metal;\n"
      @"kernel void check(texture2d<float, access::read> t [[texture(0)]], "
      @"device uchar4* dst [[buffer(0)]], uint2 p [[thread_position_in_grid]]) {"
      @"dst[p.y * 64 + p.x] = uchar4(round(t.read(p) * 255));}";
  NSError* error = nil;
  auto lib = [device newLibraryWithSource:source options:nil error:&error];
  auto pipe = [device newComputePipelineStateWithFunction:[lib newFunctionWithName:@"check"] error:&error];
  assert(pipe);
  auto oracle = [device newBufferWithLength:64 * 64 * 4 options:MTLResourceStorageModeShared];
  gpu::ZanSubmissions<int, TestSlot> slots;
  for (unsigned n = 0; n < 4; ++n) {
    iv_frame f = {};
    f.struct_size = sizeof(f);
    f.abi_version = IV_WIRE_V1;
    f.flags = n < 3 ? IV_FULL_FRAME | IV_FULL_RESOURCES : IV_FULL_FRAME;
    f.epoch = epoch;
    f.surface = n % 2 + 1;
    f.generation = n == 2 ? 4 : 3;
    f.serial = n + 1;
    f.slot = n % 3;
    f.width = f.logical_width = f.height = f.logical_height = 64;
    f.scale = f.atlas_generation = 1;
    f.clear[n % 2] = f.clear[3] = 1;
    const uint8_t bgra[4] = {255, 0, static_cast<uint8_t>(n < 2 ? 0 : 255), 255};
    f.update_count = f.instance_count = 1;
    f.updates[0] = {42, IV_BGRA8_PREMUL, {0, 0, 1, 1}, 4, bgra};
    float quad[IV_INSTANCE_FLOATS] = {0, 0, 32, 64, 0, 4, 0, 0, 1, 1, 1, 1};
    quad[14] = quad[15] = 1;
    quad[18] = quad[19] = 64;
    quad[20] = 42;
    uint8_t packet[1024];
    size_t length;
    assert(iv_wire_encode(&f, quad, IV_INSTANCE_FLOATS, packet, sizeof(packet), &length) == IV_OK);
    ZanLease key{epoch, f.generation, f.serial, f.surface, f.slot};
    auto encode = [&](id<MTLCommandBuffer> cb, size_t bytes) {
      return api->encode(gpu, key, (__bridge void*)cb, (__bridge void*)target, packet, bytes);
    };
    assert(!encode([queue commandBuffer], ZAN_MAX_FRAME + 1));
    assert(!encode([queue commandBuffer], length - 1));
    packet[0] ^= 1;
    assert(!encode([queue commandBuffer], length));
    packet[0] ^= 1;
    // Single-field serial mismatch must be rejected before iv_gpu_bind/encode.
    ZanLease bad_serial = key;
    bad_serial.serial = key.serial + 1;
    assert(!api->encode(gpu, bad_serial, (__bridge void*)[queue commandBuffer],
                        (__bridge void*)target, packet, length));
    // Single-field epoch mismatch must be rejected on encode, retire and unbind.
    ZanLease bad_epoch = key;
    bad_epoch.epoch = epoch + 99;
    assert(!api->encode(gpu, bad_epoch, (__bridge void*)[queue commandBuffer],
                        (__bridge void*)target, packet, length));
    assert(!api->retire(gpu, bad_epoch));
    assert(!api->unbind(gpu, bad_epoch));
    // Truncated higher-generation packet with matching outer lease must be
    // rejected by iv_wire_inspect before iv_gpu_bind disturbs the live binding.
    {
      iv_frame high_f = f;
      high_f.flags = IV_FULL_FRAME | IV_FULL_RESOURCES;
      high_f.generation = f.generation + 1;
      uint8_t high_pkt[1024];
      size_t high_len = 0;
      assert(iv_wire_encode(&high_f, quad, IV_INSTANCE_FLOATS, high_pkt,
                            sizeof(high_pkt), &high_len) == IV_OK);
      assert(high_len > 160);
      ZanLease high_key{epoch, high_f.generation, high_f.serial, high_f.surface,
                        high_f.slot};
      assert(!api->encode(gpu, high_key, (__bridge void*)[queue commandBuffer],
                          (__bridge void*)target, high_pkt, high_len - 1));
      // Structurally valid higher-generation wire v2 packet sent to a v1 device
      // must also be pre-rejected before iv_gpu_bind.
      high_f.abi_version = IV_WIRE_V2;
      size_t v2_len = 0;
      assert(iv_wire_encode(&high_f, quad, IV_INSTANCE_FLOATS, high_pkt,
                            sizeof(high_pkt), &v2_len) == IV_OK);
      assert(!api->encode(gpu, high_key, (__bridge void*)[queue commandBuffer],
                          (__bridge void*)target, high_pkt, v2_len));
      // Structurally valid higher-generation wire v1 packet claiming an
      // ungranted capability (IV_CAP_BACKDROP) must also be pre-rejected
      // before iv_gpu_bind so original generation binding survives.
      high_f.abi_version = IV_WIRE_V1;
      high_f.capabilities = IV_CAP_BACKDROP;
      size_t cap_len = 0;
      assert(iv_wire_encode(&high_f, quad, IV_INSTANCE_FLOATS, high_pkt,
                            sizeof(high_pkt), &cap_len) == IV_OK);
      assert(!api->encode(gpu, high_key, (__bridge void*)[queue commandBuffer],
                          (__bridge void*)target, high_pkt, cap_len));
    }
    auto cb = [queue commandBuffer];
    int ended = -1, reply = -1, retires = 0;
    auto retire = [&](ZanLease k) {
      assert(k == key && ended != -1 && ++retires == 1);
      return api->retire(gpu, k);
    };
    slots.Register(n);
    assert(slots.Available(n));
    [cb encodeWaitForEvent:gate value:n+1];
    if (n)
      [cb encodeWaitForEvent:fence value:n*2];
    assert(encode(cb, length));
    [cb encodeSignalEvent:fence value:n*2+1];
    slots.Add(n, {key, std::make_unique<TestWrite>(&ended), cb, {&reply}});
    assert(!slots.Available(n));
    ZanLease stale = key;
    ++stale.serial;
    assert(!slots.Release(n, stale));
    [cb commit];
    if (n == 1) {
      assert(slots.Release(n, key));
      assert(slots.Release(n, key));
    }
    if (n == 2) slots.Forget(n);
    assert(ended == -1 && !retires && cb.status != MTLCommandBufferStatusCompleted);
    gate.signaledValue = n+1;
    if (n == 3) {
      assert(slots.Drain(retire, [](TestSlot& s) {
        [s.buffer waitUntilCompleted];
      }));
      assert(ended == 0 && reply == -1 && retires == 1);
    }
    auto read = [reader commandBuffer];
    [read encodeWaitForEvent:fence value:n*2+1];
    auto c = [read computeCommandEncoder];
    [c setComputePipelineState:pipe];
    [c setTexture:sample atIndex:0];
    [c setBuffer:oracle offset:0 atIndex:0];
    [c dispatchThreadgroups:MTLSizeMake(8,8,1) threadsPerThreadgroup:MTLSizeMake(8,8,1)];
    [c endEncoding];
    [read encodeSignalEvent:fence value:n*2+2];
    [read commit];
    [cb waitUntilCompleted];
    [read waitUntilCompleted];
    // waitUntilCompleted may return before the CPU-visible signaledValue catches up with the read's final signal
    // (seen on the Apple Paravirtual GPU): wait for it, bounded, then fail with every field the verdict rests on.
    const uint64_t expected = n*2+2;
    if (fence.signaledValue < expected)
      [fence waitUntilSignaledValue:expected timeoutMS:1000];
    const uint64_t signaled = fence.signaledValue;
    if (cb.status != MTLCommandBufferStatusCompleted || read.status != MTLCommandBufferStatusCompleted ||
        signaled != expected) {
      fprintf(stderr, "epoch=%llu n=%u cb.status=%ld cb.error=%s read.status=%ld read.error=%s "
              "fence.signaledValue=%llu expected=%llu\n", epoch, n, (long)cb.status,
              cb.error.description.UTF8String ?: "(null)", (long)read.status,
              read.error.description.UTF8String ?: "(null)", signaled, expected);
      abort();
    }
    auto pixels = static_cast<const uint32_t*>(oracle.contents);
    const uint32_t image = n < 2 ? 0xffff0000u : 0xffff00ffu;
    const uint32_t clear = n % 2 ? 0xff00ff00u : 0xff0000ffu;
    for (int j = 0; j < 4096; ++j)
      assert(pixels[j] == (j % 64 < 32 ? image : clear));
    if (n < 3) {
      assert(slots.Finish(
          n,
          [](const TestSlot& s) {
            return s.buffer.status == MTLCommandBufferStatusCompleted;
          },
          retire, [](uint32_t) { return false; },
          [] { return std::optional<std::vector<uint8_t>>(); }));
      assert(ended == (n != 2) && reply == (n == 0));
      if (!n) {
        // The consumer is still sampling this mailbox. A new generation may
        // bind without reusing the old mailbox or waiting for its release.
        assert(retires == 1 && !slots.Available(n));
        assert(api->unbind(gpu, key));
        assert(!slots.Release(n, stale));
        assert(slots.Release(n, key));
        assert(slots.Release(n, key));
      }
      assert(slots.Available(n) == (n < 2));
    }
    assert(retires == 1 && !api->retire(gpu, key));
    assert(slots.Release(n, key) == (n < 2));
    if (n >= 2)
      assert(api->unbind(gpu, key));
  }
  assert(api->destroy(gpu));
  printf("epoch=%llu surfaces=2 frames=4 same IOSurface, scheduled, bidirectional waits, "
         "full + incremental image, 16384 pixels exact, corrupt/truncated/oversize/stale/serial/epoch/high-gen-v2 rejected, release/cancel/forget/context drain retired once\n", epoch);
}

static void RunV2Smoke(const ZanGpuApi2* api2, id<MTLDevice> device, uint64_t epoch) {
  assert(api2 && api2->struct_size >= sizeof(ZanGpuApi2) && api2->take_report);
  auto queue = [device newCommandQueue];
  auto gpu = api2->calls.create((__bridge void*)device, (__bridge void*)queue, epoch);
  assert(gpu);
  NSDictionary* info = @{(id)kIOSurfaceWidth: @32, (id)kIOSurfaceHeight: @32,
                         (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @(0x42475241u)};
  auto surface = IOSurfaceCreate((__bridge CFDictionaryRef)info);
  auto target = gpu::ZanTarget(device, surface);
  CFRelease(surface);
  iv_frame f = {};
  f.struct_size = sizeof(f);
  f.abi_version = IV_WIRE_V2;
  f.flags = IV_FULL_FRAME | IV_FULL_RESOURCES;
  f.epoch = epoch;
  f.surface = 1;
  f.generation = 1;
  f.serial = 1;
  f.slot = 0;
  f.width = f.logical_width = f.height = f.logical_height = 32;
  f.scale = f.atlas_generation = 1;
  f.clear[3] = 1;
  uint8_t pkt[512];
  size_t len = 0;
  assert(iv_wire_encode(&f, nullptr, 0, pkt, sizeof(pkt), &len) == IV_OK);
  ZanLease key{epoch, f.generation, f.serial, f.surface, f.slot};
  ZanLease bad_epoch = key;
  bad_epoch.epoch = epoch + 1;
  assert(!api2->calls.encode(gpu, bad_epoch, (__bridge void*)[queue commandBuffer],
                             (__bridge void*)target, pkt, len));
  auto cb = [queue commandBuffer];
  assert(api2->calls.encode(gpu, key, (__bridge void*)cb, (__bridge void*)target, pkt, len));
  [cb commit];
  [cb waitUntilCompleted];
  assert(cb.status == MTLCommandBufferStatusCompleted);
  uint8_t report[ZAN_MAX_REPORT];
  (void)api2->take_report(gpu, report, sizeof(report));
  // Busy lease: destroy MUST return false without freeing handle; after retire
  // it MUST succeed cleanly.
  assert(!api2->calls.destroy(gpu));
  assert(!api2->calls.retire(gpu, bad_epoch));
  assert(api2->calls.retire(gpu, key));
  assert(!api2->calls.unbind(gpu, bad_epoch));
  assert(api2->calls.unbind(gpu, key));
  assert(api2->calls.destroy(gpu));
  printf("epoch=%llu zan_gpu_v2 wire-v2 encode/retire/unbind/destroy ok\n", epoch);
}

int main(int argc, char** argv) {
  @autoreleasepool {
    assert(argc == 2);
    auto handle = dlopen(argv[1], RTLD_LOCAL | RTLD_NOW);
    if (!handle) fprintf(stderr, "%s\n", dlerror());
    assert(handle);
    auto api = reinterpret_cast<const ZanGpuApi* (*)()>(dlsym(handle, "zan_gpu_v1"));
    auto api2 = reinterpret_cast<const ZanGpuApi2* (*)()>(dlsym(handle, "zan_gpu_v2"));
    assert(api && api2);
    auto device = MTLCreateSystemDefaultDevice();
    if (!device) {
      puts("No Metal device, checked GPU library load only");
      return 77;
    }
    printf("%s loaded %s\n", device.name.UTF8String, argv[1]);
    Run(api(), device, 1);
    Run(api(), device, 2);
    RunV2Smoke(api2(), device, 3);
  }
  return 0;
}
