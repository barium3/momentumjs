#pragma once
#include <mutex>

namespace momentum {
enum class BitmapPlanningPhase { kRender, kPreRender };

// Pre-render runs before AE gives the effect its GPU context. Its requests
// may queue for the shared JS state; contention is not a cancelled preview.
// Render callbacks must still avoid waiting while holding AE's GPU context,
// which a concurrent source checkout could need to finish.
inline bool LockBitmapPlanningState(std::unique_lock<std::recursive_mutex>& lock,
  bool hasPixelGetter, BitmapPlanningPhase phase) {
  if (hasPixelGetter && phase == BitmapPlanningPhase::kRender)
    return lock.try_lock();
  lock.lock();
  return true;
}
} // namespace momentum
