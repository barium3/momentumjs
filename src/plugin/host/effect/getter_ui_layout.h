#pragma once
#include "host/ae_sdk.h"
#include "AE_EffectUI.h"
#include <algorithm>
#include <array>

namespace momentum {
constexpr A_short kGetterRowHeight = 22;
constexpr A_short kGetterSummaryLineHeight = 16;
constexpr A_short kGetterSummaryGap = 6;
constexpr A_short kBoundPropertyGetterHeight =
  kGetterRowHeight + kGetterSummaryGap + 2 * kGetterSummaryLineHeight;
struct GetterControlLayout {
  DRAWBOT_RectF32 propertyName{}, location{};
  std::array<DRAWBOT_RectF32, 2> fields{};
  int count = 0;
  int Hit(const PF_Point& point) const {
    for (int i = 0; i < count; ++i) {
      const auto& rect = fields[i];
      if (rect.width > 0 && rect.height > 0 && point.h >= rect.left &&
          point.h < rect.left + rect.width && point.v >= rect.top &&
          point.v < rect.top + rect.height) return i;
    }
    return -1;
  }
};
inline GetterControlLayout LayoutGetterControl(const PF_EffectWindowInfo& area, bool pixels) {
  GetterControlLayout result;
  const auto frame = area.current_frame;
  constexpr float margin = 2;
  constexpr float gap = 4;
  const float left = float(frame.left) + margin;
  const float top = float(frame.top) + margin;
  const float width = std::max(0.0f, float(frame.right - frame.left) - margin * 2);
  const float height = std::max(0.0f, float(frame.bottom - frame.top) - margin * 2);
  if (width <= 0 || height <= 0) return result;
  if (!pixels) {
    result.fields[0] = {left, top, width, std::min(height, float(kGetterRowHeight) - margin * 2)};
    if (height >= kBoundPropertyGetterHeight - margin * 2) {
      result.propertyName = {left, top + result.fields[0].height + kGetterSummaryGap, width, kGetterSummaryLineHeight};
      result.location = {left, result.propertyName.top + kGetterSummaryLineHeight, width, kGetterSummaryLineHeight};
    }
    result.count = 1;
    return result;
  }
  const float fieldWidth = std::max(0.0f, (width - gap) * .5f);
  result.fields[0] = {left, top, fieldWidth, height};
  result.fields[1] = {left + fieldWidth + gap, top, fieldWidth, height};
  result.count = 2;
  return result;
}
} // namespace momentum
