#pragma once
#include "host/ae_sdk.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace momentum {
struct GetterPixelCopyStats {
  int left = 0, top = 0, right = 0, bottom = 0;
  std::size_t copied = 0, visible = 0, nonBlack = 0;
};

// Copy a receipt whose pixel origin is already in output coordinates.
// Do not infer a layer receipt's coordinate space from its dimensions.
inline GetterPixelCopyStats CopyGetterPixelsToComp(
  const PF_Pixel* data, std::size_t rowBytes, int worldWidth, int worldHeight,
  const A_LRect& region, PF_Pixel* output, int outputWidth, int outputHeight,
  double opacity
) {
  GetterPixelCopyStats stats;
  if (!data || !output || worldWidth <= 0 || worldHeight <= 0 ||
      outputWidth <= 0 || outputHeight <= 0 ||
      rowBytes < static_cast<std::size_t>(worldWidth) * sizeof(PF_Pixel)) return stats;
  const std::int64_t left = std::max<std::int64_t>(0, region.left);
  const std::int64_t top = std::max<std::int64_t>(0, region.top);
  const std::int64_t right = std::min<std::int64_t>({outputWidth, region.right,
    static_cast<std::int64_t>(region.left) + worldWidth});
  const std::int64_t bottom = std::min<std::int64_t>({outputHeight, region.bottom,
    static_cast<std::int64_t>(region.top) + worldHeight});
  if (right <= left || bottom <= top) return stats;
  stats.left = static_cast<int>(left); stats.top = static_cast<int>(top);
  stats.right = static_cast<int>(right); stats.bottom = static_cast<int>(bottom);
  const std::size_t span = static_cast<std::size_t>(right - left);
  const std::size_t sourceX = static_cast<std::size_t>(left - region.left);
  const double alphaScale = std::clamp(opacity, 0.0, 1.0);
  for (int y = stats.top; y < stats.bottom; ++y) {
    const std::size_t sourceY = static_cast<std::size_t>(y - region.top);
    const auto* source = reinterpret_cast<const PF_Pixel*>(
      reinterpret_cast<const unsigned char*>(data) + sourceY * rowBytes) + sourceX;
    PF_Pixel* destination = output + static_cast<std::size_t>(y) * outputWidth + stats.left;
    std::memcpy(destination, source, span * sizeof(PF_Pixel));
    for (std::size_t x = 0; x < span; ++x) {
      PF_Pixel& pixel = destination[x];
      if (alphaScale != 1.0) {
        pixel.alpha = static_cast<A_u_char>(std::lround(pixel.alpha * alphaScale));
      }
      if (pixel.alpha == 0) {
        pixel.red = pixel.green = pixel.blue = 0;
      }
      ++stats.copied;
      stats.visible += pixel.alpha != 0;
      stats.nonBlack += pixel.red != 0 || pixel.green != 0 || pixel.blue != 0;
    }
  }
  return stats;
}

inline std::uint64_t HashGetterSparsePixels(
  const PF_Pixel* output, int width, int height,
  const GetterPixelCopyStats& area
) {
  constexpr std::uint64_t kOffset = 14695981039346656037ULL;
  constexpr std::uint64_t kPrime = 1099511628211ULL;
  std::uint64_t hash = kOffset;
  if (!output || width <= 0 || height <= 0) return hash;
  const auto skipZeros = [&](std::uint64_t count) {
    std::uint64_t factor = kPrime;
    std::uint64_t multiplier = 1;
    while (count) {
      if (count & 1) multiplier *= factor;
      factor *= factor;
      count >>= 1;
    }
    hash *= multiplier;
  };
  if (area.right <= area.left || area.bottom <= area.top) {
    skipZeros(static_cast<std::uint64_t>(width) * height * sizeof(PF_Pixel));
    return hash;
  }
  const std::uint64_t rowBytes = static_cast<std::uint64_t>(width) * sizeof(PF_Pixel);
  skipZeros(rowBytes * area.top);
  for (int y = area.top; y < area.bottom; ++y) {
    skipZeros(static_cast<std::uint64_t>(area.left) * sizeof(PF_Pixel));
    const auto* bytes = reinterpret_cast<const unsigned char*>(
      output + static_cast<std::size_t>(y) * width + area.left);
    const std::size_t length = static_cast<std::size_t>(area.right - area.left) * sizeof(PF_Pixel);
    for (std::size_t i = 0; i < length; ++i) hash = (hash ^ bytes[i]) * kPrime;
    skipZeros(static_cast<std::uint64_t>(width - area.right) * sizeof(PF_Pixel));
  }
  skipZeros(rowBytes * (height - area.bottom));
  return hash;
}

// Convert a full-resolution, straight-alpha layer frame into comp coordinates.
// Bilinear filtering uses premultiplied colors to avoid fringes at transparency.
inline PF_Pixel SampleGetterPixel(const PF_Pixel* data, std::size_t rowBytes,
  int width, int height, double x, double y, double opacity) {
  PF_Pixel result{0, 0, 0, 0};
  if (!data || !std::isfinite(x) || !std::isfinite(y) ||
      x <= -1 || y <= -1 || x >= width || y >= height) return result;
  // Inverting an exact quarter-turn can put an aligned edge microscopically
  // between two texels. At half opacity this changes rounded alpha by one.
  const double alignedX = std::round(x), alignedY = std::round(y);
  if (std::abs(x - alignedX) < 1e-10) x = alignedX;
  if (std::abs(y - alignedY) < 1e-10) y = alignedY;
  const int ix = static_cast<int>(std::floor(x));
  const int iy = static_cast<int>(std::floor(y));
  const double fx = x - ix, fy = y - iy;
  double alpha = 0, red = 0, green = 0, blue = 0;
  for (int j = 0; j < 2; ++j) {
    for (int i = 0; i < 2; ++i) {
      const int xx = ix + i, yy = iy + j;
      if (xx < 0 || yy < 0 || xx >= width || yy >= height) continue;
      const auto* row = reinterpret_cast<const PF_Pixel*>(
        reinterpret_cast<const unsigned char*>(data) + static_cast<std::size_t>(yy) * rowBytes);
      const PF_Pixel& pixel = row[xx];
      const double weight = (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
      const double coverage = weight * pixel.alpha;
      alpha += coverage;
      red += coverage * pixel.red;
      green += coverage * pixel.green;
      blue += coverage * pixel.blue;
    }
  }
  const auto byte = [](double value) { return static_cast<A_u_char>(std::lround(std::clamp(value, 0.0, 255.0))); };
  // AE rasterizes the layer into an 8-bit world before applying its opacity.
  // Each stage rounds independently, including partially covered edge pixels.
  result.alpha = byte(byte(alpha) * std::clamp(opacity, 0.0, 1.0));
  if (result.alpha != 0) {
    result.red = byte(red / alpha);
    result.green = byte(green / alpha);
    result.blue = byte(blue / alpha);
  }
  return result;
}
struct GetterAffineTransform {
  double a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0;
};

inline GetterPixelCopyStats TransformGetterPixelsToComp(const PF_Pixel* data,
    std::size_t rowBytes, int width, int height, const A_LRect& region,
    PF_Pixel* output, int outputWidth, int outputHeight, double opacity,
    const GetterAffineTransform& m) {
  GetterPixelCopyStats stats;
  const double det = m.a * m.d - m.b * m.c;
  if (!data || !output || width <= 0 || height <= 0 || outputWidth <= 0 || outputHeight <= 0 ||
      region.right <= region.left || region.bottom <= region.top || rowBytes < width * sizeof(PF_Pixel) ||
      !std::isfinite(det) || std::abs(det) < 1e-12 || !std::isfinite(m.tx) || !std::isfinite(m.ty)) return stats;
  const auto minx = static_cast<double>(region.left) - .5;
  const auto maxx = std::min<double>(region.right, static_cast<double>(region.left) + width) + .5;
  const auto miny = static_cast<double>(region.top) - .5;
  const auto maxy = std::min<double>(region.bottom, static_cast<double>(region.top) + height) + .5;
  stats.left = outputWidth; stats.top = outputHeight;
  for (double x : {minx, maxx}) for (double y : {miny, maxy}) {
    const auto px = std::clamp(x * m.a + y * m.c + m.tx, 0.0, double(outputWidth));
    const auto py = std::clamp(x * m.b + y * m.d + m.ty, 0.0, double(outputHeight));
    stats.left = std::min(stats.left, static_cast<int>(std::floor(px)));
    stats.top = std::min(stats.top, static_cast<int>(std::floor(py)));
    stats.right = std::max(stats.right, static_cast<int>(std::ceil(px)));
    stats.bottom = std::max(stats.bottom, static_cast<int>(std::ceil(py)));
  }
  for (int y = stats.top; y < stats.bottom; ++y) for (int x = stats.left; x < stats.right; ++x) {
    const double dx = x + .5 - m.tx, dy = y + .5 - m.ty;
    const auto p = SampleGetterPixel(data, rowBytes, width, height,
      (dx * m.d - dy * m.c) / det - region.left - .5,
      (dy * m.a - dx * m.b) / det - region.top - .5, opacity);
    output[static_cast<std::size_t>(y) * outputWidth + x] = p;
    ++stats.copied; stats.visible += p.alpha != 0; stats.nonBlack += p.red || p.green || p.blue;
  }
  return stats;
}
} // namespace momentum
