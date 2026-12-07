#include "host/effect/getter_preview_wheel.h"
#include <windows.h>
#include <windowsx.h>
#include <filesystem>
#include <fstream>

namespace momentum {
namespace {
HHOOK hook = nullptr;
GetterPreviewWheelStats stats;
std::string transportPath;
double wheelTotal = 0;

void PublishWheelTotal() {
  std::ofstream output(std::filesystem::u8path(transportPath), std::ios::trunc);
  if (output) output << wheelTotal;
}

LRESULT CALLBACK RedirectWheel(int code, WPARAM mode, LPARAM parameter) {
  if (code >= 0 && mode == PM_REMOVE) {
    MSG* message = reinterpret_cast<MSG*>(parameter);
    if (message && message->message == WM_MOUSEWHEEL) {
      HWND window = GetAncestor(message->hwnd, GA_ROOT);
      wchar_t title[128]{};
      if (window && GetWindowTextW(window, title, 128) &&
          lstrcmpW(title, L"Property source") == 0) {
        ++stats.seen;
        POINT pointer{GET_X_LPARAM(message->lParam), GET_Y_LPARAM(message->lParam)};
        POINT local = pointer;
        RECT bounds{};
        if (ScreenToClient(window, &local) && GetClientRect(window, &bounds)) {
          const LONG width = bounds.right - bounds.left;
          const LONG height = bounds.bottom - bounds.top;
          stats.lastX = local.x;
          stats.lastY = local.y;
          stats.width = width;
          stats.height = height;
          if (local.x >= 12 && local.x < width - 28 &&
              local.y >= height - 205 && local.y < height - 65) {
            wheelTotal -= static_cast<double>(GET_WHEEL_DELTA_WPARAM(message->wParam)) *
              (24.0 / static_cast<double>(WHEEL_DELTA));
            PublishWheelTotal();
            RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            ++stats.applied;
            message->message = WM_NULL;
          }
        }
      }
    }
  }
  return CallNextHookEx(hook, code, mode, parameter);
}
}

void StartGetterPreviewWheelBridge(const std::string& path) {
  if (hook) return;
  stats = {};
  transportPath = path;
  wheelTotal = 0;
  PublishWheelTotal();
  hook = SetWindowsHookExW(WH_GETMESSAGE, RedirectWheel, nullptr,
    GetCurrentThreadId());
}

GetterPreviewWheelStats StopGetterPreviewWheelBridge() {
  if (hook) {
    UnhookWindowsHookEx(hook);
    hook = nullptr;
  }
  return stats;
}
}
