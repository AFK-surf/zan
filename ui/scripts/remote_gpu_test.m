#import <Metal/Metal.h>
#include <CommonCrypto/CommonDigest.h>
#include <assert.h>
#include <dlfcn.h>
#include "gpu/ipc/service/zan/zan_gpu_api.h"

static uint8_t packet[ZAN_MAX_FRAME], pixels[720][960][4];

int main(int argc, char **argv) {
  @autoreleasepool {
    if (argc == 1) return MTLCreateSystemDefaultDevice() ? 0 : 77;
    assert(argc == 2 || argc == 3);
    const unsigned width = argc == 3 ? 960 : 240, height = argc == 3 ? 720 : 640;
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    assert(lib);
    const ZanGpuApi *(*get)(void) = dlsym(lib, "zan_gpu_v1");
    assert(get);
    const ZanGpuApi *api = get();
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    id<MTLCommandQueue> queue = [device newCommandQueue];
    assert(queue);
    void *gpu = NULL;
    MTLTextureDescriptor *desc = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:width height:height mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> target = [device newTextureWithDescriptor:desc];
    ZanLease k;
    while (fread(&k, sizeof(k), 1, stdin)) @autoreleasepool {
      if (!gpu) gpu = api->create((__bridge void *)device, (__bridge void *)queue, k.epoch);
      uint32_t n;
      assert(gpu && fread(&n, sizeof(n), 1, stdin) && n <= sizeof(packet));
      assert(fread(packet, 1, n, stdin) == n);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      assert(api->encode(gpu, k, (__bridge void *)cb, (__bridge void *)target, packet, n));
      [cb commit];
      [cb waitUntilCompleted];
      assert(cb.status == MTLCommandBufferStatusCompleted);
      [target getBytes:pixels bytesPerRow:width * 4 fromRegion:MTLRegionMake2D(0,0,width,height) mipmapLevel:0];
      uint8_t digest[32];
      CC_SHA256(pixels, width * height * 4, digest);
      assert(api->retire(gpu, k));
      assert(fwrite(digest, sizeof(digest), 1, stdout));
      fflush(stdout);
    }
    assert(api->destroy(gpu));
  }
}
