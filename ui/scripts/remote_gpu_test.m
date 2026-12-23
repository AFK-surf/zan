#import <Metal/Metal.h>
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include "gpu/ipc/service/zan/zan_gpu_api.h"

static uint8_t packet[ZAN_MAX_FRAME];

static __attribute__((noreturn)) void fail_frame(const char *stage, id<MTLDevice> device,
                                                 ZanLease k, uint32_t w, uint32_t h, uint32_t n,
                                                 id<MTLCommandBuffer> cb) {
  NSError *err = cb.error;
  fprintf(stderr,
          "remote_gpu_test: %s device=%s epoch=%llu generation=%llu surface=%u serial=%llu "
          "slot=%u size=%ux%u bytes=%u cb=%p cb.status=%ld cb.error.domain=%s "
          "cb.error.code=%ld cb.error=%s\n",
          stage, device.name.UTF8String ?: "(null)",
          (unsigned long long)k.epoch, (unsigned long long)k.generation,
          k.surface, (unsigned long long)k.serial, k.slot, w, h, n,
          (__bridge void *)cb, cb ? (long)cb.status : -1L,
          err.domain.UTF8String ?: "(null)", err ? (long)err.code : 0L,
          err.description.UTF8String ?: "(null)");
  fflush(stderr);
  abort();
}

int main(int argc, char **argv) {
  @autoreleasepool {
    if (argc == 1) return MTLCreateSystemDefaultDevice() ? 0 : 77;
    assert(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    const ZanGpuApi *(*get)(void) = dlsym(lib, "zan_gpu_v1");
    assert(get);
    const ZanGpuApi *api = get();
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    assert(queue);
    void *gpu = NULL;
    id<MTLTexture> target = nil;
    ZanLease previous = {};
    ZanLease k;
    while (fread(&k, sizeof(k), 1, stdin)) @autoreleasepool {
      if (gpu && previous.epoch != k.epoch) {
        if (target && !api->unbind(gpu, previous))
          fail_frame("unbind failed", device, previous, 0, 0, 0, nil);
        target = nil;
        if (!api->destroy(gpu))
          fail_frame("destroy failed", device, previous, 0, 0, 0, nil);
        gpu = NULL;
        previous = (ZanLease){};
      }
      if (!gpu) {
        gpu = api->create((__bridge void *)device, (__bridge void *)queue, k.epoch);
        if (!gpu) fail_frame("create failed", device, k, 0, 0, 0, nil);
      }
      uint32_t w, h, n;
      assert(fread(&w, sizeof(w), 1, stdin) && fread(&h, sizeof(h), 1, stdin));
      assert(w && h && w <= 4096 && h <= 4096);
      if (!target || previous.generation != k.generation) {
        if (target && !api->unbind(gpu, previous))
          fail_frame("unbind failed", device, previous, w, h, 0, nil);
        MTLTextureDescriptor *desc = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        target = [device newTextureWithDescriptor:desc];
      }
      previous = k;
      if (!target || target.width != w || target.height != h)
        fail_frame("target texture mismatch", device, k, w, h, 0, nil);
      assert(fread(&n, sizeof(n), 1, stdin) && n <= sizeof(packet));
      assert(fread(packet, 1, n, stdin) == n);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      if (!cb) fail_frame("commandBuffer nil", device, k, w, h, n, nil);
      if (!api->encode(gpu, k, (__bridge void *)cb, (__bridge void *)target, packet, n))
        fail_frame("encode failed", device, k, w, h, n, cb);
      [cb commit];
      [cb waitUntilCompleted];
      if (cb.status != MTLCommandBufferStatusCompleted)
        fail_frame("command buffer failed", device, k, w, h, n, cb);
      NSMutableData *pixels = [NSMutableData dataWithLength:4 * w * h];
      [target getBytes:pixels.mutableBytes bytesPerRow:4 * w
            fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
      uint8_t digest[32];
      CC_SHA256(pixels.bytes, (CC_LONG)pixels.length, digest);
      if (!api->retire(gpu, k)) fail_frame("retire failed", device, k, w, h, n, cb);
      assert(fwrite(digest, sizeof(digest), 1, stdout));
      fflush(stdout);
    }
    assert(api->destroy(gpu));
  }
}
