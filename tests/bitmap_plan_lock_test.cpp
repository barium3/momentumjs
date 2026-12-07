#include "scripting/runtime/bitmap_plan_lock.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

int main() {
  using namespace momentum;
  using namespace std::chrono_literals;
  std::recursive_mutex mutex;
  std::unique_lock<std::recursive_mutex> first(mutex);
  // Another frame holding the interpreter is expected during AE preview.
  // All pre-render requests must eventually succeed instead of cancelling.
  std::vector<std::future<bool>> requests;
  std::vector<std::future<void>> entered;
  for (int frame=0;frame<4;++frame) {
    std::promise<void> start;
    entered.push_back(start.get_future());
    requests.push_back(std::async(std::launch::async,[&,signal=std::move(start)]() mutable {
      std::unique_lock<std::recursive_mutex> next(mutex,std::defer_lock);
      signal.set_value();
      return LockBitmapPlanningState(next,true,BitmapPlanningPhase::kPreRender) && next.owns_lock();
    }));
  }
  for (auto& start:entered) start.get();
  for (auto& request:requests) assert(request.wait_for(20ms)==std::future_status::timeout);
  // A GPU render callback must not wait for that same interpreter: the owner
  // may itself be awaiting a nested source render on AE's GPU context.
  auto render=std::async(std::launch::async,[&] {
    std::unique_lock<std::recursive_mutex> next(mutex,std::defer_lock);
    return LockBitmapPlanningState(next,true,BitmapPlanningPhase::kRender);
  });
  assert(render.wait_for(1s)==std::future_status::ready);
  assert(!render.get());
  first.unlock();
  for(auto& request:requests) { assert(request.wait_for(1s)==std::future_status::ready);assert(request.get()); }
  // Uncontended and recursive requests retain the original behavior.
  first.lock();
  std::unique_lock<std::recursive_mutex> recursive(mutex,std::defer_lock);
  assert(LockBitmapPlanningState(recursive,true,BitmapPlanningPhase::kRender));
}
