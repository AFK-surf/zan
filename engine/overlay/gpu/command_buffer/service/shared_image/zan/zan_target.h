#ifndef GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_TARGET_H_
#define GPU_COMMAND_BUFFER_SERVICE_SHARED_IMAGE_ZAN_ZAN_TARGET_H_

#import <Metal/Metal.h>

namespace gpu {
inline id<MTLTexture> ZanTarget(id<MTLDevice> device, IOSurfaceRef surface) {
  auto* d = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                  width:IOSurfaceGetWidth(surface)
                                 height:IOSurfaceGetHeight(surface)
                              mipmapped:NO];
  d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
  d.storageMode = MTLStorageModeShared;
  return [device newTextureWithDescriptor:d iosurface:surface plane:0];
}
}  // namespace gpu

#endif
