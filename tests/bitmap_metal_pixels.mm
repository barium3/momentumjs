#import <Metal/Metal.h>

#include <stdexcept>
#include "rendering/bitmap/backends/gpu/renderer.h"

// The host supplies these same Metal resources when it calls the backend.
namespace momentum::bitmap::metal {
PF_Err Render(const gpu::Target&, const BitmapFramePlan&, std::string*);
}

bool CheckMetalPixels(const momentum::bitmap::BitmapFramePlan& plan,
                      const std::vector<PF_Pixel>& expected) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) return false;
    id<MTLCommandQueue> queue = [device newCommandQueue];
    const auto count = static_cast<size_t>(plan.width) * plan.height;
    id<MTLBuffer> buffer = [device newBufferWithLength:count * 4 * sizeof(float)
                                               options:MTLResourceStorageModeShared];
    PF_EffectWorld world{};
    world.width = plan.width;
    world.height = plan.height;
    world.rowbytes = plan.width * 4 * sizeof(float);
    momentum::bitmap::gpu::Target target{};
    target.outputWorld = &world;
    target.outputWorldData = (__bridge void*)buffer;
    target.logicalWidth = plan.width;
    target.logicalHeight = plan.height;
    target.pixelFormat = PF_PixelFormat_GPU_BGRA128;
    target.deviceInfo.devicePV = (__bridge void*)device;
    target.deviceInfo.command_queuePV = (__bridge void*)queue;
    std::string error;
    if (momentum::bitmap::metal::Render(target, plan, &error) != PF_Err_NONE) {
      throw std::runtime_error(error.empty() ? "Metal bitmap render failed" : error);
    }
    const float* data = static_cast<const float*>(buffer.contents);
    for (size_t i = 0; i < count; ++i) {
      const float bgra[] = {expected[i].blue / 255.f, expected[i].green / 255.f, expected[i].red / 255.f,
                            expected[i].alpha / 255.f};
      for (size_t channel = 0; channel < 4; ++channel) {
        if (std::abs(data[i * 4 + channel] - bgra[channel]) > 0.002f) {
          throw std::runtime_error("Metal readback differs at pixel " + std::to_string(i) + ", channel " +
                                   std::to_string(channel) + ": " + std::to_string(data[i * 4 + channel]));
        }
      }
    }
    return true;
  }
}
