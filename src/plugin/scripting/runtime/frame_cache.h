#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "controllers/types.h"
#include "rendering/bitmap/planning/plan.h"

namespace momentum {

// Private to one evaluator, under its render lock. Returned scene pointers pin
// immutable data independently of eviction, playback direction and cancellation.
class FrameHistory {
 public:
  FrameHistory();
  ~FrameHistory();
  FrameHistory(FrameHistory&&) noexcept;
  FrameHistory& operator=(FrameHistory&&) noexcept;
  FrameHistory(const FrameHistory&) = delete;
  FrameHistory& operator=(const FrameHistory&) = delete;

  bool Store(long frame, const ScenePayload& scene, const ControllerPoolState* controllers,
             std::size_t budget, std::string* error);
  std::shared_ptr<const ScenePayload> Read(long frame, std::string* error) const;
  const ControllerPoolState* Controllers(long frame) const;
  const bitmap::BitmapDrawPlan* Plan(long frame) const;
  void CachePlan(long frame, const bitmap::BitmapDrawPlan& plan, std::size_t budget);
  void ClearPlans();
  void EraseFrom(long firstFrame);
  bool Contains(long frame) const;
  std::size_t ResidentBytes() const;
  std::uint64_t ArchiveBytes() const;

 private:
  struct Storage;
  std::unique_ptr<Storage> storage_;
};

}  // namespace momentum
