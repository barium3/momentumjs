#pragma once

#include <array>
#include <string>
#include <vector>

namespace momentum {

constexpr int kControllerSlotCount = 16;
// Getter bindings use the same logical capacity as the controller pool. The
// 127-parameter limit in AE_Effect.h applies only through AE 6.5; current AE
// versions explicitly support an unlimited number of effect parameters.
constexpr int kGetterSlotCount = kControllerSlotCount;
constexpr int kControllerParamKindsPerSlot = 8;
// Persisted disk IDs use the original seven-parameter layout. Keep their
// stride independent from the Effect Controls display order.
constexpr int kControllerParamDiskIdsPerSlot = 7;
constexpr int kControllerSliderSlotCount = kControllerSlotCount;
constexpr int kControllerAngleSlotCount = kControllerSlotCount;
constexpr int kControllerColorSlotCount = kControllerSlotCount;
constexpr int kControllerCheckboxSlotCount = kControllerSlotCount;
constexpr int kControllerSelectSlotCount = kControllerSlotCount;
constexpr int kControllerPointSlotCount = kControllerSlotCount;

struct ControllerSliderValue {
  double value = 0.0;
};

struct ControllerAngleValue {
  double degrees = 0.0;
};

struct ControllerColorValue {
  double r = 1.0;
  double g = 1.0;
  double b = 1.0;
  double a = 1.0;
};

struct ControllerCheckboxValue {
  bool checked = false;
};

struct ControllerSelectValue {
  int index = 0;
};

struct ControllerPointValue {
  double x = 0.0;
  double y = 0.0;
};

struct GetterSample {
  std::string infoJson = "{\"status\":\"unbound\"}";
  std::string valueJson = "null";
  std::string fingerprint;
  std::string dependencyStamp; // Source edits at other times must invalidate valueAtTime renders.
  std::string bindingJson;
  long timeValue = 0;
  unsigned long timeScale = 1;
  int width = 0;
  int height = 0;
};

struct ControllerPoolState {
  std::array<ControllerSliderValue, kControllerSliderSlotCount> sliders{};
  std::array<ControllerAngleValue, kControllerAngleSlotCount> angles{};
  std::array<ControllerColorValue, kControllerColorSlotCount> colors{};
  std::array<ControllerCheckboxValue, kControllerCheckboxSlotCount> checkboxes{};
  std::array<ControllerSelectValue, kControllerSelectSlotCount> selects{};
  std::array<ControllerPointValue, kControllerPointSlotCount> points{};
  std::array<GetterSample, kControllerSlotCount> pixelGetters{};
  std::array<GetterSample, kControllerSlotCount> propertyGetters{};
  std::string stateHash;
};

struct RuntimePointControllerSpec {
  std::string label;
  ControllerPointValue defaultValue;
  bool hasDefaultValue = false;
};

struct RuntimeSliderControllerSpec {
  std::string label;
  double minValue = 0.0;
  double maxValue = 100.0;
  double defaultValue = 0.0;
  double step = 0.0;
  bool hasDefaultValue = false;
};

struct RuntimeAngleControllerSpec {
  std::string label;
  double defaultValue = 0.0;
  bool hasDefaultValue = false;
};

struct RuntimeColorControllerSpec {
  std::string label;
  ControllerColorValue defaultValue;
  bool hasDefaultValue = false;
};

struct RuntimeCheckboxControllerSpec {
  std::string label;
  bool defaultValue = false;
  bool hasDefaultValue = false;
};

struct RuntimeSelectControllerOptionSpec {
  std::string label;
};

struct RuntimeSelectControllerSpec {
  std::string label;
  std::vector<RuntimeSelectControllerOptionSpec> options;
  int defaultValue = 0;
  bool hasDefaultValue = false;
};

enum class RuntimeControllerSlotKind {
  kNone = 0,
  kSlider = 1,
  kAngle = 2,
  kColor = 3,
  kCheckbox = 4,
  kSelect = 5,
  kPoint = 6,
  kPixelGetter = 7,
  kPropertyGetter = 8,
};

struct RuntimeControllerSlotSpec {
  std::string getterBinding; // Resolved initial source; copied into AE-owned stream at creation.
  RuntimeControllerSlotKind kind = RuntimeControllerSlotKind::kNone;
  std::string id;
  std::string label;
  RuntimeSliderControllerSpec slider;
  RuntimeAngleControllerSpec angle;
  RuntimeColorControllerSpec color;
  RuntimeCheckboxControllerSpec checkbox;
  RuntimeSelectControllerSpec select;
  RuntimePointControllerSpec point;
};

}  // namespace momentum
