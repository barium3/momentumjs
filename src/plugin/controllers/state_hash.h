#pragma once
#include "controllers/types.h"
#include <iomanip>
#include <sstream>

namespace momentum {
inline std::string BuildControllerStateHash(const ControllerPoolState& state, bool includeGetterSamples = true) {
  std::ostringstream stream;
  stream << std::fixed << std::setprecision(17);
  for (const ControllerSliderValue& slider : state.sliders) {
    stream << "s:" << slider.value << ';';
  }
  for (const ControllerAngleValue& angle : state.angles) {
    stream << "a:" << angle.degrees << ';';
  }
  for (const ControllerColorValue& color : state.colors) {
    stream << "c:" << color.r << ',' << color.g << ',' << color.b << ',' << color.a << ';';
  }
  for (const ControllerCheckboxValue& checkbox : state.checkboxes) {
    stream << "b:" << (checkbox.checked ? 1 : 0) << ';';
  }
  for (const ControllerSelectValue& select : state.selects) {
    stream << "o:" << select.index << ';';
  }
  for (const ControllerPointValue& point : state.points) {
    stream << "t:" << point.x << ',' << point.y << ';';
  }
  if (!includeGetterSamples) return stream.str();
  for (const auto& sample : state.pixelGetters) stream << "pg:" << sample.fingerprint.size() << ":" << sample.fingerprint;
  for (const auto& sample : state.propertyGetters) stream << "vg:" << sample.fingerprint.size() << ":" << sample.fingerprint << ":dependency:" << sample.dependencyStamp;
  return stream.str();
}

} // namespace momentum
