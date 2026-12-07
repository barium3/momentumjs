#pragma once
#include "host/code/timeline.h"
#include <vector>

namespace momentum {
// Use the runtime's simulation grid, including setup at the Code cue time.
// AE display time can be a subframe; it is not the simulation target time.
inline std::vector<A_long> NativeGetterReplayTimes(
  const A_Time& displayTime, const A_Time& codeStart, A_long step, A_u_long scale
) {
  const long target = ResolveCodeTimelineFrame(displayTime, codeStart, step, scale,
    CodeTimelineFrameRounding::kDown);
  std::vector<A_long> times;
  for (long frame = 0; frame <= target; ++frame) {
    const auto time = ResolveCodeTimelineFrameTimeValue(frame, codeStart, step, scale);
    if (times.empty() || times.back() != time) times.push_back(time);
  }
  return times;
}
} // namespace momentum
