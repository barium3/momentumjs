#pragma once
#include <string>

namespace momentum {

// Active only while the ScriptUI property-source dialog is running. Native
// wheel deltas are shared with its drawn preview and prompt a repaint.
struct GetterPreviewWheelStats {
  int seen = 0;
  int applied = 0;
  int lastX = 0;
  int lastY = 0;
  int width = 0;
  int height = 0;
};
void StartGetterPreviewWheelBridge(const std::string& transportPath);
GetterPreviewWheelStats StopGetterPreviewWheelBridge();

}
