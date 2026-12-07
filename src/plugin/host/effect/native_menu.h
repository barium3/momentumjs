#pragma once
#include <string>
#include <vector>
namespace momentum {
struct NativeMenuItem {
  std::string label;
  bool enabled = true;
  bool selected = false;
};
// Called only from an AE UI event on the main thread. Cancellation returns -1.
int ShowNativeMenu(const std::vector<NativeMenuItem>& items);
}
