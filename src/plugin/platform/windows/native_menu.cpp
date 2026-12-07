#include "host/effect/native_menu.h"
#include <windows.h>
namespace momentum {
int ShowNativeMenu(const std::vector<NativeMenuItem>& items) {
  HMENU menu = CreatePopupMenu();
  if (!menu) return -1;
  for (size_t i = 0; i < items.size(); ++i) {
    const auto& item = items[i];
    const int length = MultiByteToWideChar(CP_UTF8, 0, item.label.c_str(), -1, nullptr, 0);
    std::wstring label(static_cast<size_t>(length), L'\0');
    if (length) MultiByteToWideChar(CP_UTF8, 0, item.label.c_str(), -1, label.data(), length);
    AppendMenuW(menu, MF_STRING | (item.enabled ? MF_ENABLED : MF_GRAYED) |
      (item.selected ? MF_CHECKED : 0), i + 1, label.c_str());
  }
  POINT point{};
  GetCursorPos(&point);
  HWND owner = GetForegroundWindow();
  const UINT choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
    point.x, point.y, 0, owner, nullptr);
  DestroyMenu(menu);
  return choice ? static_cast<int>(choice - 1) : -1;
}
}
