#pragma once

#include "host/ae_sdk.h"
#include <JavaScriptCore/JavaScript.h>
#include <vector>

namespace momentum {
// A JS-owned editable snapshot. Never alias the immutable AE/native image:
// user writes become visible to rendering only through updatePixels().
inline JSObjectRef MakeRgbaPixelBuffer(JSContextRef ctx, const std::vector<PF_Pixel>& pixels,
                                     JSValueRef* exception) {
#if defined(__APPLE__)
  JSObjectRef buffer = JSObjectMakeTypedArray(ctx, kJSTypedArrayTypeUint8ClampedArray,
                                            pixels.size() * 4, exception);
  if (!buffer) return nullptr;
  auto* bytes = static_cast<unsigned char*>(JSObjectGetTypedArrayBytesPtr(ctx, buffer, exception));
  if (!bytes && !pixels.empty()) return nullptr;
  // No JS API calls while the temporary backing-store pointer is in use.
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    bytes[4*i] = pixels[i].red; bytes[4*i+1] = pixels[i].green;
    bytes[4*i+2] = pixels[i].blue; bytes[4*i+3] = pixels[i].alpha;
  }
  return buffer;
#else
  // The QuickJS compatibility layer currently exposes ordinary arrays only.
  // Batch construction preserves that platform's existing public behavior.
  std::vector<JSValueRef> values(pixels.size() * 4);
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    values[4*i] = JSValueMakeNumber(ctx, pixels[i].red);
    values[4*i+1] = JSValueMakeNumber(ctx, pixels[i].green);
    values[4*i+2] = JSValueMakeNumber(ctx, pixels[i].blue);
    values[4*i+3] = JSValueMakeNumber(ctx, pixels[i].alpha);
  }
  return JSObjectMakeArray(ctx, values.size(), values.data(), exception);
#endif
}

inline bool CopyRgbaByteBuffer(JSContextRef ctx, JSObjectRef object,
                               std::vector<unsigned char>* result) {
#if defined(__APPLE__)
  const auto type = JSValueGetTypedArrayType(ctx, object, nullptr);
  if (type != kJSTypedArrayTypeUint8ClampedArray && type != kJSTypedArrayTypeUint8Array)
    return false;
  const std::size_t length = JSObjectGetTypedArrayByteLength(ctx, object, nullptr);
  const std::size_t offset = JSObjectGetTypedArrayByteOffset(ctx, object, nullptr);
  const auto* bytes = static_cast<const unsigned char*>(JSObjectGetTypedArrayBytesPtr(ctx, object, nullptr));
  if (length && !bytes) return false;
  if (length) result->assign(bytes + offset, bytes + offset + length);
  else result->clear();
  return true;
#else
  return false;
#endif
}
} // namespace momentum
