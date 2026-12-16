#import <Metal/Metal.h>
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <dlfcn.h>
#include "gpu/ipc/service/zan/zan_gpu_api.h"

static uint8_t packet[ZAN_MAX_FRAME];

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
      if (!gpu) gpu = api->create((__bridge void *)device, (__bridge void *)queue, k.epoch);
      uint32_t w, h, n;
      assert(fread(&w, sizeof(w), 1, stdin) && fread(&h, sizeof(h), 1, stdin));
      assert(w && h && w <= 4096 && h <= 4096);
      if (previous.generation != k.generation) {
        if (target) assert(api->unbind(gpu, previous));
        MTLTextureDescriptor *desc = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        target = [device newTextureWithDescriptor:desc];
      }
      previous = k;
      assert(target.width == w && target.height == h);
      assert(gpu && fread(&n, sizeof(n), 1, stdin) && n <= sizeof(packet));
      assert(fread(packet, 1, n, stdin) == n);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      assert(api->encode(gpu, k, (__bridge void *)cb, (__bridge void *)target, packet, n));
      [cb commit];
      [cb waitUntilCompleted];
      assert(cb.status == MTLCommandBufferStatusCompleted);
      NSMutableData *pixels = [NSMutableData dataWithLength:4 * w * h];
      [target getBytes:pixels.mutableBytes bytesPerRow:4 * w
            fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0];
      uint8_t digest[32];
      CC_SHA256(pixels.bytes, (CC_LONG)pixels.length, digest);
      assert(api->retire(gpu, k));
      assert(fwrite(digest, sizeof(digest), 1, stdout));
      fflush(stdout);
    }
    assert(api->destroy(gpu));
  }
}
