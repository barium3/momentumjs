#include "controllers/state_hash.h"
#include "controllers/getter_binding.h"
#include "controllers/getter_native.h"
#include "scripting/runtime/core.h"
#include "scripting/runtime/internal.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "scripting/api/callbacks/data.h"
#include "scripting/runtime/frame_cache.h"
#include "scripting/runtime/loop_control.h"
#include "host/code/timeline.h"
#include "host/code/snapshot.h"
#include "host/parameter_layout.h"
#include "rendering/bitmap/planning/planner.h"
#include "rendering/bitmap/backends/gpu/renderer.h"
#include "rendering/bitmap/resources/cache.h"
#include "controllers/schema.h"
#include "scripting/runtime/frame_sequence.h"
#include "rendering/software/rasterizer.h"

namespace momentum {

thread_local JsHostRuntime* g_activeRuntime = NULL;
thread_local const RuntimeSketchBundle* g_activeRuntimeDocument = NULL;
using ControllerTimeline = FrameSequence<std::shared_ptr<const ControllerPoolState>>;
thread_local const ControllerTimeline* g_activeControllerTimeline = NULL;

class ScopedRuntimeDocument final {
 public:
  explicit ScopedRuntimeDocument(const RuntimeSketchBundle* document)
    : previous_(g_activeRuntimeDocument) {
    g_activeRuntimeDocument = document;
  }

  ~ScopedRuntimeDocument() {
    g_activeRuntimeDocument = previous_;
  }

 private:
  const RuntimeSketchBundle* previous_ = NULL;
};

class ScopedControllerTimeline final {
 public:
  explicit ScopedControllerTimeline(const ControllerTimeline* timeline)
    : previous_(g_activeControllerTimeline) {
    g_activeControllerTimeline = timeline;
  }

  ~ScopedControllerTimeline() {
    g_activeControllerTimeline = previous_;
  }

 private:
  const ControllerTimeline* previous_ = NULL;
};

class ScopedActiveRuntime final {
 public:
  explicit ScopedActiveRuntime(JsHostRuntime* runtime)
    : previous_(g_activeRuntime) {
    g_activeRuntime = runtime;
  }

  ~ScopedActiveRuntime() {
    g_activeRuntime = previous_;
  }

 private:
  JsHostRuntime* previous_ = NULL;
};

class ScopedRuntimeUserDraw final {
 public:
  explicit ScopedRuntimeUserDraw(RuntimeLoopState* state)
    : state_(state), previous_(state ? state->inUserDraw : false) {
    EnterRuntimeUserDraw(state_);
  }

  ~ScopedRuntimeUserDraw() {
    if (previous_) {
      EnterRuntimeUserDraw(state_);
    } else {
      ExitRuntimeUserDraw(state_);
    }
  }

 private:
  RuntimeLoopState* state_ = NULL;
  bool previous_ = false;
};

namespace {

using runtime_internal::CallFunction;
using runtime_internal::CaptureRuntimeState;
using runtime_internal::EvaluateScript;
using runtime_internal::GetBindingValue;
using runtime_internal::ResolveEffectRuntimeKey;
using runtime_internal::GetFrameRate;
using runtime_internal::BuildBindingRegistrationScript;
using runtime_internal::EffectRuntimeKey;
using runtime_internal::ExtractTopLevelBindings;
using runtime_internal::ReadRuntimeSketchSource;
using runtime_internal::ReadTextFile;
using runtime_internal::RestoreRuntimeState;

void ResetCachedSketchState(CachedSketchState* cache);
void ClearCachedBitmapFramePlansByKey(std::uint64_t cacheKey);

double ExpandDownsampledPointCoordinate(
  double renderedCoordinate,
  const PF_RationalScale& downsample
) {
  if (downsample.num <= 0 || downsample.den <= 0) {
    return renderedCoordinate;
  }
  return renderedCoordinate *
    static_cast<double>(downsample.den) /
    static_cast<double>(downsample.num);
}

struct EffectRuntimeState {
  std::recursive_mutex mutex;
  // A nested AE source checkout can wait for AE's GPU device. Never let a
  // second render wait on this mutex while AE may hold that device for it.
  std::atomic<bool> hasPixelGetter{false};
  RuntimeSketchBundle document;
  bool hasDocument = false;
  ControllerTimeline controllerTimeline;
  FrameSequence<std::uint64_t> controllerTimelinePrefixHashes;
  std::vector<PF_ParamIndex> controllerDependencyParamIndices;
  std::vector<PF_State> controllerDependencyStates;
  bool hasControllerDependencyStates = false;
  std::string controllerGetterRevision;
  std::string controllerTimelineDocument;
  std::string controllerTimelineHash;
  double controllerTimelineFrameRate = 0.0;
  long controllerTimelineTargetFrame = -1;
  bool hasControllerTimeline = false;
  CachedSketchState sketch;
  std::set<long> independentSurfaceFrames;
  std::string syncedControllerUiHash;
};

bool DocumentHasPixelGetter(const RuntimeSketchBundle& document) {
  for (int slot = 0; slot < kControllerSlotCount; ++slot) {
    if (ResolveControllerSlotKind(document, slot) == RuntimeControllerSlotKind::kPixelGetter) {
      return true;
    }
  }
  return false;
}

bool LockBitmapRenderState(
  EffectRuntimeState& state,
  std::unique_lock<std::recursive_mutex>* lock,
  std::string* errorMessage,
  BitmapPlanningPhase phase = BitmapPlanningPhase::kRender
) {
  if (!lock) return false;
  if (!LockBitmapPlanningState(*lock,
        state.hasPixelGetter.load(std::memory_order_acquire), phase)) {
    if (errorMessage) *errorMessage = "pixel-getter-render-busy";
    return false;
  }
  return true;
}

std::mutex gEffectRuntimeStatesMutex;
std::unordered_map<EffectRuntimeKey, std::shared_ptr<EffectRuntimeState>> gEffectRuntimeStates;
std::mutex gEffectDocumentCacheIdentitiesMutex;
std::unordered_map<std::uint64_t, std::unordered_set<std::uint64_t>>
  gEffectDocumentCacheIdentities;

constexpr std::uintptr_t kPersistentRuntimeNamespace =
  static_cast<std::uintptr_t>(0x4d00000000000000ULL);
constexpr std::uintptr_t kPersistentRuntimeRoleShift = 48;

std::uintptr_t BuildPersistentRuntimeKey(
  std::uint64_t lineageIdentity,
  std::uintptr_t role
) {
  std::uint64_t mixed = lineageIdentity ? lineageIdentity : 1ULL;
  mixed ^= mixed >> 33;
  mixed *= 0xff51afd7ed558ccdULL;
  mixed ^= mixed >> 33;
  return kPersistentRuntimeNamespace |
    ((role & static_cast<std::uintptr_t>(0xffU)) << kPersistentRuntimeRoleShift) |
    static_cast<std::uintptr_t>(mixed & 0x0000ffffffffffffULL);
}

std::shared_ptr<EffectRuntimeState> ResolveEffectRuntimeState(
  EffectRuntimeKey runtimeKey,
  bool create
) {
  if (!runtimeKey) {
    return std::shared_ptr<EffectRuntimeState>();
  }
  const std::lock_guard<std::mutex> lock(gEffectRuntimeStatesMutex);
  const auto existing = gEffectRuntimeStates.find(runtimeKey);
  if (existing != gEffectRuntimeStates.end()) {
    return existing->second;
  }
  if (!create) {
    return std::shared_ptr<EffectRuntimeState>();
  }
  auto state = std::make_shared<EffectRuntimeState>();
  gEffectRuntimeStates[runtimeKey] = state;
  return state;
}

std::shared_ptr<EffectRuntimeState> RemoveEffectRuntimeState(EffectRuntimeKey runtimeKey) {
  if (!runtimeKey) {
    return std::shared_ptr<EffectRuntimeState>();
  }
  const std::lock_guard<std::mutex> lock(gEffectRuntimeStatesMutex);
  const auto existing = gEffectRuntimeStates.find(runtimeKey);
  if (existing == gEffectRuntimeStates.end()) {
    return std::shared_ptr<EffectRuntimeState>();
  }
  const auto state = existing->second;
  gEffectRuntimeStates.erase(existing);
  return state;
}

ControllerColorValue ResolveColorControllerValue(
  PF_InData* in_data,
  const PF_ParamDef* colorParam,
  const ControllerColorValue& fallbackColor
) {
  ControllerColorValue color = fallbackColor;
  if (!in_data || !colorParam || !colorParam->u.arb_d.value) {
    return color;
  }
  ControllerColorValue* data =
    reinterpret_cast<ControllerColorValue*>(PF_LOCK_HANDLE(colorParam->u.arb_d.value));
  if (!data) {
    return color;
  }
  color = *data;
  PF_UNLOCK_HANDLE(colorParam->u.arb_d.value);
  if (!std::isfinite(color.a) || std::isnan(color.a) || color.a < 0.0) {
    return fallbackColor;
  }
  color.r = ClampColorComponent(color.r, fallbackColor.r);
  color.g = ClampColorComponent(color.g, fallbackColor.g);
  color.b = ClampColorComponent(color.b, fallbackColor.b);
  color.a = ClampColorComponent(color.a, fallbackColor.a);
  return color;
}

void ClearCachedBitmapFramePlansByKey(std::uint64_t cacheKey) {
  const auto state = ResolveEffectRuntimeState(static_cast<std::uintptr_t>(cacheKey), false);
  if (!state) {
    return;
  }
  const std::lock_guard<std::recursive_mutex> lock(state->mutex);
  state->sketch.history.ClearPlans();
  state->independentSurfaceFrames.clear();
}

void InvalidateCachedHistoryFromFrame(
  CachedSketchState* cache,
  std::uint64_t cacheKey,
  long frameThreshold
) {
  if (!cache || frameThreshold < 0) {
    return;
  }

  cache->history.EraseFrom(frameThreshold);
  for (auto it = cache->frameControllerTimelineHashes.begin();
       it != cache->frameControllerTimelineHashes.end();) {
    if (it->first >= frameThreshold) {
      it = cache->frameControllerTimelineHashes.erase(it);
    } else {
      ++it;
    }
  }

  ClearCachedBitmapFramePlansByKey(cacheKey);
  bitmap::gpu::ClearCache(cacheKey);
}


double FixedToDouble(PF_Fixed value) {
  return static_cast<double>(value) / 65536.0;
}

bool CheckoutControllerStateAtTime(
  PF_InData* in_data,
  A_long timeValue,
  ControllerPoolState* outState,
  std::string* errorMessage
) {
  if (!in_data || !outState) {
    if (errorMessage) {
      *errorMessage = "Controller checkout request is missing input state.";
    }
    return false;
  }

  *outState = ControllerPoolState();
  const RuntimeSketchBundle* bundle = g_activeRuntimeDocument;
  if (!bundle) {
    if (errorMessage) {
      *errorMessage = "Controller checkout requires the active Code document.";
    }
    return false;
  }
  int pixelGetterSlot = 0, propertyGetterSlot = 0;
  PF_ParamDef param;
  auto checkoutParam =
    [&](PF_ParamIndex index, A_long checkoutTime, PF_ParamDef* outParam, bool reportFailure = true) -> bool {
    AEFX_CLR_STRUCT(*outParam);
    const PF_Err err = PF_CHECKOUT_PARAM(
      in_data,
      index,
      checkoutTime,
      in_data->time_step,
      in_data->time_scale,
      outParam
    );
    if (err == PF_Err_NONE) {
      return true;
    }
    if (reportFailure && errorMessage) {
      *errorMessage = "Controller parameter checkout failed for animated replay.";
    }
    return false;
  };

  int sliderSlot = 0;
  int angleSlot = 0;
  int colorSlot = 0;
  int checkboxSlot = 0;
  int selectSlot = 0;
  int pointSlot = 0;
  for (int logicalSlot = 0; logicalSlot < kControllerSlotCount; ++logicalSlot) {
    const RuntimeControllerSlotKind kind = ResolveControllerSlotKind(*bundle, logicalSlot);
    if (kind == RuntimeControllerSlotKind::kNone) {
      continue;
    }

    if (kind == RuntimeControllerSlotKind::kPixelGetter || kind == RuntimeControllerSlotKind::kPropertyGetter) {
      const int getterSlot = GetterStreamSlotForControllerSlot(*bundle, logicalSlot);
      if (getterSlot < 0) {
        if (errorMessage) *errorMessage = "The Pixel/Property Getter controller pool is full.";
        return false;
      }
      if (!checkoutParam(GetterParamIndex(getterSlot), timeValue, &param)) return false;
      CodeSnapshotValue binding;
      const bool read = ReadCodeSnapshotHandle(in_data, param.u.arb_d.value, &binding);
      PF_CHECKIN_PARAM(in_data, &param);
      if (!read) { if (errorMessage) *errorMessage = "Could not read getter binding."; return false; }
      const bool pixels = kind == RuntimeControllerSlotKind::kPixelGetter;
      GetterSample& sample = pixels ? outState->pixelGetters[pixelGetterSlot++] : outState->propertyGetters[propertyGetterSlot++];
      if (!CheckoutGetterSample(in_data, timeValue, binding.sourceText, pixels, &sample, errorMessage)) return false;
      // A timeline replay checks the same source many times. Log transitions
      // rather than every checkout so the binding diagnostics stay readable.
      static std::mutex statusMutex;
      static std::unordered_map<std::string, std::string> previousStatus;
      const std::string statusKey =
        std::to_string(runtime_internal::ResolveLiveEffectSessionId(in_data)) +
        ':' + std::to_string(logicalSlot);
      bool changed = false;
      {
        std::lock_guard<std::mutex> lock(statusMutex);
        if (previousStatus.size() > 1024) previousStatus.clear();
        std::string& last = previousStatus[statusKey];
        changed = last != sample.infoJson;
        if (changed) last = sample.infoJson;
      }
      if (changed) {
        runtime_internal::AppendEffectRuntimeDiagnostic(
          in_data, "getter-source-status", 0, GetterParamIndex(getterSlot), -1,
          "slot=" + std::to_string(logicalSlot) + " " + sample.infoJson
        );
      }
      continue;
    }
    PF_ParamIndex paramIndex = ControllerPointParamIndex(logicalSlot);
    if (kind == RuntimeControllerSlotKind::kSlider) {
      paramIndex = ControllerSliderParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kAngle) {
      paramIndex = ControllerAngleValueParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kCheckbox) {
      paramIndex = ControllerCheckboxParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kSelect) {
      paramIndex = ControllerSelectParamIndex(logicalSlot);
    }
    if (kind == RuntimeControllerSlotKind::kColor) {
      if (colorSlot < kControllerColorSlotCount) {
        PF_ParamDef colorParam;
        if (!checkoutParam(ControllerColorValueParamIndex(logicalSlot), timeValue, &colorParam)) {
          return false;
        }
        const ControllerColorValue defaultColor =
          ResolveColorControllerDefaultValue(*bundle, logicalSlot);
        outState->colors[static_cast<std::size_t>(colorSlot)] =
          ResolveColorControllerValue(in_data, &colorParam, defaultColor);
        PF_CHECKIN_PARAM(in_data, &colorParam);
      }
      colorSlot += 1;
      continue;
    }

    if (!checkoutParam(paramIndex, timeValue, &param)) {
      return false;
    }

    if (kind == RuntimeControllerSlotKind::kSlider) {
      if (sliderSlot < kControllerSliderSlotCount) {
        const RuntimeSliderControllerSpec config =
          ResolveSliderControllerSpecWithDefaults(*bundle, logicalSlot);
        outState->sliders[static_cast<std::size_t>(sliderSlot)].value =
          ClampAndSnapSliderValue(param.u.fs_d.value, config);
      }
      sliderSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kAngle) {
      if (angleSlot < kControllerAngleSlotCount) {
        outState->angles[static_cast<std::size_t>(angleSlot)].degrees =
          static_cast<double>(param.u.fs_d.value);
      }
      angleSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kCheckbox) {
      if (checkboxSlot < kControllerCheckboxSlotCount) {
        outState->checkboxes[static_cast<std::size_t>(checkboxSlot)].checked =
          param.u.bd.value != FALSE;
      }
      checkboxSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kSelect) {
      if (selectSlot < kControllerSelectSlotCount) {
        const RuntimeSelectControllerSpec config =
          ResolveSelectControllerSpecWithDefaults(*bundle, logicalSlot);
        int rawValue = static_cast<int>(param.u.pd.value);
        int clampedIndex = config.defaultValue;
        if (IsValidRawSelectControllerValue(rawValue, config)) {
          clampedIndex = ClampSelectControllerIndex(rawValue - 1, config);
        }
        outState->selects[static_cast<std::size_t>(selectSlot)].index = clampedIndex;
      }
      selectSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kPoint) {
      if (pointSlot < kControllerPointSlotCount) {
        ControllerPointValue& point = outState->points[static_cast<std::size_t>(pointSlot)];
        // AE adapts native PF_POINT values to the active render downsample.
        // Momentum's script and retained controller timeline stay in the
        // createCanvas() logical coordinate space, so restore the full-size
        // coordinate here. Executor output scaling then happens exactly once.
        point.x = ExpandDownsampledPointCoordinate(
          FixedToDouble(param.u.td.x_value),
          in_data->downsample_x
        );
        point.y = ExpandDownsampledPointCoordinate(
          FixedToDouble(param.u.td.y_value),
          in_data->downsample_y
        );
      }
      pointSlot += 1;
    }

    PF_CHECKIN_PARAM(in_data, &param);
  }

  outState->stateHash = BuildControllerStateHash(*outState);
  return true;
}

A_long SketchFrameToTimeValue(
  long frame,
  double simulationFrameRate,
  A_u_long timeScale
) {
  if (!(simulationFrameRate > 0.0) || timeScale == 0) {
    return 0;
  }
  const long clampedFrame = std::max<long>(0, frame);
  const double timeSeconds =
    clampedFrame <= 0
      ? 0.0
      : static_cast<double>(clampedFrame - 1) / simulationFrameRate;
  return static_cast<A_long>(std::llround(timeSeconds * static_cast<double>(timeScale)));
}

long TimeValueToSketchFrame(
  A_long timeValue,
  A_u_long timeScale,
  double frameRate
) {
  if (!(frameRate > 0.0) || timeScale == 0) {
    return 0;
  }
  const double timeSeconds = static_cast<double>(timeValue) / static_cast<double>(timeScale);
  return std::max<long>(
    0,
    static_cast<long>(std::floor(timeSeconds * frameRate)) + 1L
  );
}

bool CheckoutControllerStateForSketchFrame(
  PF_InData* in_data,
  long frame,
  double simulationFrameRate,
  ControllerPoolState* outState,
  std::string* errorMessage
) {
  if (g_activeControllerTimeline && frame >= 0) {
    if (g_activeControllerTimeline->empty()) {
      *outState = ControllerPoolState{};
      return true;
    }
    const std::size_t frameIndex = static_cast<std::size_t>(frame);
    if (frameIndex < g_activeControllerTimeline->size()) {
      *outState = *(*g_activeControllerTimeline)[frameIndex];
      return true;
    }
    if (errorMessage) {
      *errorMessage = "Controller timeline does not contain the requested sketch frame.";
    }
    return false;
  }
  const A_long timeValue =
    SketchFrameToTimeValue(frame, simulationFrameRate, in_data ? in_data->time_scale : 0);
  return CheckoutControllerStateAtTime(
    in_data,
    timeValue,
    outState,
    errorMessage
  );
}

long ResolveControllerHistoryStartFrameForStateMismatch(
  PF_InData* in_data,
  const ControllerPoolState& cachedState,
  const ControllerPoolState& liveState
) {
  if (!in_data) {
    return 0;
  }

  for (int slot = 0; slot < kControllerSlotCount; ++slot) {
    if (cachedState.pixelGetters[slot].fingerprint != liveState.pixelGetters[slot].fingerprint ||
        cachedState.propertyGetters[slot].fingerprint != liveState.propertyGetters[slot].fingerprint ||
        cachedState.propertyGetters[slot].dependencyStamp != liveState.propertyGetters[slot].dependencyStamp) return 0;
  }
  const double frameRate = ResolveSketchSimulationFrameRate(in_data);
  if (!(frameRate > 0.0)) {
    return 0;
  }

  AEFX_SuiteScoper<PF_ParamUtilsSuite3> paramUtilsSuite(
    in_data,
    kPFParamUtilsSuite,
    kPFParamUtilsSuiteVersion3,
    NULL
  );
  if (!paramUtilsSuite.get()) {
    return 0;
  }

  const RuntimeSketchBundle* bundle = g_activeRuntimeDocument;
  if (!bundle) {
    return 0;
  }
  bool foundMismatchingSlot = false;
  long earliestDirtyFrame = 0;
  int sliderSlot = 0;
  int angleSlot = 0;
  int colorSlot = 0;
  int checkboxSlot = 0;
  int selectSlot = 0;
  int pointSlot = 0;
  for (int logicalSlot = 0; logicalSlot < kControllerSlotCount; ++logicalSlot) {
    const RuntimeControllerSlotKind kind = ResolveControllerSlotKind(*bundle, logicalSlot);
    bool differs = false;
    PF_ParamIndex paramIndex = ControllerPointParamIndex(logicalSlot);

    if (kind == RuntimeControllerSlotKind::kSlider) {
      const double cachedValue = cachedState.sliders[static_cast<std::size_t>(sliderSlot)].value;
      const double liveValue = liveState.sliders[static_cast<std::size_t>(sliderSlot)].value;
      differs = std::fabs(cachedValue - liveValue) > 1e-6;
      paramIndex = ControllerSliderParamIndex(logicalSlot);
      sliderSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kAngle) {
      const double cachedValue = cachedState.angles[static_cast<std::size_t>(angleSlot)].degrees;
      const double liveValue = liveState.angles[static_cast<std::size_t>(angleSlot)].degrees;
      differs = std::fabs(cachedValue - liveValue) > 1e-6;
      paramIndex = ControllerAngleValueParamIndex(logicalSlot);
      angleSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kColor) {
      const ControllerColorValue& cachedColor =
        cachedState.colors[static_cast<std::size_t>(colorSlot)];
      const ControllerColorValue& liveColor =
        liveState.colors[static_cast<std::size_t>(colorSlot)];
      differs =
        std::fabs(cachedColor.r - liveColor.r) > 1e-6 ||
        std::fabs(cachedColor.g - liveColor.g) > 1e-6 ||
        std::fabs(cachedColor.b - liveColor.b) > 1e-6 ||
        std::fabs(cachedColor.a - liveColor.a) > 1e-6;
      paramIndex = ControllerColorValueParamIndex(logicalSlot);
      colorSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kCheckbox) {
      const bool cachedValue =
        cachedState.checkboxes[static_cast<std::size_t>(checkboxSlot)].checked;
      const bool liveValue =
        liveState.checkboxes[static_cast<std::size_t>(checkboxSlot)].checked;
      differs = cachedValue != liveValue;
      paramIndex = ControllerCheckboxParamIndex(logicalSlot);
      checkboxSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kSelect) {
      const int cachedValue = cachedState.selects[static_cast<std::size_t>(selectSlot)].index;
      const int liveValue = liveState.selects[static_cast<std::size_t>(selectSlot)].index;
      differs = cachedValue != liveValue;
      paramIndex = ControllerSelectParamIndex(logicalSlot);
      selectSlot += 1;
    } else if (kind == RuntimeControllerSlotKind::kPoint) {
      const ControllerPointValue& cachedPoint = cachedState.points[static_cast<std::size_t>(pointSlot)];
      const ControllerPointValue& livePoint = liveState.points[static_cast<std::size_t>(pointSlot)];
      differs =
        std::fabs(cachedPoint.x - livePoint.x) > 1e-6 ||
        std::fabs(cachedPoint.y - livePoint.y) > 1e-6;
      paramIndex = ControllerPointParamIndex(logicalSlot);
      pointSlot += 1;
    } else {
      continue;
    }

    if (!differs) {
      continue;
    }

    foundMismatchingSlot = true;
    PF_Boolean foundPreviousKey = FALSE;
    PF_KeyIndex previousKeyIndex = PF_KeyIndex_NONE;
    A_long previousKeyTime = 0;
    A_u_long previousKeyTimeScale = in_data->time_scale;
    const PF_Err findErr = paramUtilsSuite->PF_FindKeyframeTime(
      in_data->effect_ref,
      paramIndex,
      in_data->current_time,
      in_data->time_scale,
      PF_TimeDir_LESS_THAN,
      &foundPreviousKey,
      &previousKeyIndex,
      &previousKeyTime,
      &previousKeyTimeScale
    );
    if (findErr != PF_Err_NONE || !foundPreviousKey || previousKeyTime <= 0) {
      return 0;
    }

    const long slotDirtyFrame =
      TimeValueToSketchFrame(previousKeyTime, previousKeyTimeScale, frameRate);
    earliestDirtyFrame = earliestDirtyFrame > 0
      ? std::min<long>(earliestDirtyFrame, slotDirtyFrame)
      : slotDirtyFrame;
  }

  return foundMismatchingSlot ? earliestDirtyFrame : -1;
}

bool EnsureControllerStateFreshForTargetFrame(
  PF_InData* in_data,
  long targetFrame,
  CachedSketchState* cache,
  std::string* errorMessage
) {
  if (!in_data || !cache || !cache->valid || cache->controllerHistoryDirty || targetFrame < 0) {
    return true;
  }

  const auto* recordedState = cache->history.Controllers(targetFrame);
  if (!recordedState) {
    return true;
  }

  const double simulationFrameRate = ResolveSketchSimulationFrameRate(in_data);
  ControllerPoolState liveState;
  if (!CheckoutControllerStateForSketchFrame(
        in_data,
        targetFrame,
        simulationFrameRate,
        &liveState,
        errorMessage
      )) {
    return false;
  }

  if (recordedState->stateHash == liveState.stateHash) {
    return true;
  }

  const long dirtyStartFrame = ResolveControllerHistoryStartFrameForStateMismatch(
    in_data,
    *recordedState,
    liveState
  );
  cache->controllerHistoryDirty = true;
  cache->controllerHistoryDirtyFrame =
    cache->controllerHistoryDirtyFrame < 0
      ? std::max<long>(0, dirtyStartFrame)
      : std::min<long>(cache->controllerHistoryDirtyFrame, std::max<long>(0, dirtyStartFrame));

  return true;
}

long FindControllerTimelineMismatchFrame(
  const CachedSketchState& cache,
  const FrameSequence<std::uint64_t>& livePrefixHashes,
  long targetFrame
) {
  targetFrame = std::min(targetFrame, cache.lastFrame);
  if (targetFrame < 0 ||
      targetFrame >= static_cast<long>(livePrefixHashes.size())) {
    return -1;
  }
  const auto targetCachedHash = cache.frameControllerTimelineHashes.find(targetFrame);
  if (targetCachedHash == cache.frameControllerTimelineHashes.end() ||
      targetCachedHash->second == livePrefixHashes[static_cast<std::size_t>(targetFrame)]) {
    return -1;
  }

  for (long frame = 0; frame <= targetFrame; ++frame) {
    const auto cachedHash = cache.frameControllerTimelineHashes.find(frame);
    if (cachedHash == cache.frameControllerTimelineHashes.end() ||
        cachedHash->second != livePrefixHashes[static_cast<std::size_t>(frame)]) {
      return frame;
    }
  }
  return 0;
}

bool CachedControllerTimelineMatchesTarget(
  const CachedSketchState& cache,
  const FrameSequence<std::uint64_t>& livePrefixHashes,
  long targetFrame
) {
  if (livePrefixHashes.empty()) return true;
  if (targetFrame < 0 ||
      targetFrame >= static_cast<long>(livePrefixHashes.size())) {
    return false;
  }
  const auto cachedHash = cache.frameControllerTimelineHashes.find(targetFrame);
  return cachedHash != cache.frameControllerTimelineHashes.end() &&
    cachedHash->second == livePrefixHashes[static_cast<std::size_t>(targetFrame)];
}

bool BuildBitmapFramePlanWithPlanCache(
  PF_LayerDef* output,
  std::uint64_t cacheKey,
  long targetFrame,
  const std::vector<std::pair<long, ScenePayload>>& scenes,
  bitmap::BitmapFramePlan* outPlan,
  std::string* errorMessage
) {
  if (!output || !outPlan) {
    if (errorMessage) {
      *errorMessage = "Bitmap frame plan request is missing an output target.";
    }
    return false;
  }

  bitmap::BitmapFramePlan framePlan;
  framePlan.cacheKey = cacheKey;
  framePlan.targetFrame = targetFrame;
  framePlan.width = output->width;
  framePlan.height = output->height;
  framePlan.logicalWidth = output->width;
  framePlan.logicalHeight = output->height;
  const auto runtimeState = ResolveEffectRuntimeState(
    static_cast<std::uintptr_t>(cacheKey),
    true
  );
  if (!runtimeState) {
    if (errorMessage) {
      *errorMessage = "Missing Effect runtime state for bitmap plan caching.";
    }
    return false;
  }
  const std::lock_guard<std::recursive_mutex> lock(runtimeState->mutex);
  auto& history = runtimeState->sketch.history;
  for (std::size_t index = 0; index < scenes.size(); index += 1) {
    bitmap::BitmapFramePlanOp op;
    op.frame = scenes[index].first;

    if (const auto* cached = history.Plan(op.frame)) {
      op.drawPlan = *cached;
    } else {
      if (!bitmap::planning::Build(
        output,
        cacheKey,
        scenes[index].first,
        scenes[index].second,
        &op.drawPlan,
        errorMessage
      )) {
        framePlan.supported = false;
        framePlan.unsupportedReason =
          errorMessage && !errorMessage->empty()
            ? *errorMessage
            : "The Bitmap frame planner does not support one or more commands in this sketch.";
        *outPlan = framePlan;
        return false;
      }
      history.CachePlan(op.frame, op.drawPlan, runtimeState->sketch.frameCacheBudgetBytes);
    }

    if (op.drawPlan.surfaceStart == bitmap::BITMAP_SURFACE_CLEAR) {
      runtimeState->independentSurfaceFrames.insert(op.frame);
      // A proven full-surface replacement makes every earlier frame
      // irrelevant. The executor applies this start before drawable culling.
      framePlan.operations.clear();
    }
    framePlan.operations.push_back(std::move(op));
  }

  *outPlan = std::move(framePlan);
  return true;
}

void ResetRuntimeTransientDrawingState(JsHostRuntime* runtime, bool resetTransform) {
  if (!runtime) {
    return;
  }

  if (resetTransform) {
    runtime->currentTransform = MakeIdentityTransform();
  }
  runtime->stateStack.clear();
  runtime->shapeVertices.clear();
  runtime->shapeContours.clear();
  runtime->curveVertices.clear();
  runtime->contourVertices.clear();
  runtime->contourCurveVertices.clear();
  runtime->shapeSubpath.segments.clear();
  runtime->shapeSubpath.isContour = false;
  runtime->shapeContourSubpaths.clear();
  runtime->contourSubpath.segments.clear();
  runtime->contourSubpath.isContour = false;
  runtime->shapeUsesCurve = false;
  runtime->contourUsesCurve = false;
  runtime->insideContour = false;
  runtime->shapeKind = BEGIN_SHAPE_DEFAULT;
}

RuntimeEngineState CaptureRuntimeEngineState(const JsHostRuntime& runtime) {
  RuntimeEngineState state;
  state.loopState = runtime.loopState;
  state.currentFill = runtime.currentFill;
  state.hasFill = runtime.hasFill;
  state.fillExplicit = runtime.fillExplicit;
  state.currentStroke = runtime.currentStroke;
  state.hasStroke = runtime.hasStroke;
  state.strokeExplicit = runtime.strokeExplicit;
  state.strokeWeight = runtime.strokeWeight;
  state.currentTransform = runtime.currentTransform;
  state.rectMode = runtime.rectMode;
  state.ellipseMode = runtime.ellipseMode;
  state.colorMode = runtime.colorMode;
  state.strokeCap = runtime.strokeCap;
  state.strokeJoin = runtime.strokeJoin;
  state.curveTightness = runtime.curveTightness;
  state.angleMode = runtime.angleMode;
  state.blendMode = runtime.blendMode;
  state.eraseActive = runtime.eraseActive;
  state.eraseFillStrength = runtime.eraseFillStrength;
  state.eraseStrokeStrength = runtime.eraseStrokeStrength;
  state.clipCapturing = runtime.clipCapturing;
  state.clipInvert = runtime.clipInvert;
  state.textFontName = runtime.textFontName;
  state.textStyle = runtime.textStyle;
  state.textWrap = runtime.textWrap;
  state.textSize = runtime.textSize;
  state.textLeading = runtime.textLeading;
  state.textLeadingExplicit = runtime.textLeadingExplicit;
  state.textAlignH = runtime.textAlignH;
  state.textAlignV = runtime.textAlignV;
  state.randomState = runtime.randomState;
  state.gaussianHasSpare = runtime.gaussianHasSpare;
  state.gaussianSpare = runtime.gaussianSpare;
  state.noiseSeed = runtime.noiseSeed;
  state.noiseOctaves = runtime.noiseOctaves;
  state.noiseFalloff = runtime.noiseFalloff;
  return state;
}

void RestoreRuntimeEngineState(JsHostRuntime* runtime, const RuntimeEngineState& state) {
  if (!runtime) {
    return;
  }

  runtime->loopState = state.loopState;
  runtime->currentFill = state.currentFill;
  runtime->hasFill = state.hasFill;
  runtime->fillExplicit = state.fillExplicit;
  runtime->currentStroke = state.currentStroke;
  runtime->hasStroke = state.hasStroke;
  runtime->strokeExplicit = state.strokeExplicit;
  runtime->strokeWeight = state.strokeWeight;
  runtime->currentTransform = state.currentTransform;
  runtime->rectMode = state.rectMode;
  runtime->ellipseMode = state.ellipseMode;
  runtime->colorMode = state.colorMode;
  runtime->strokeCap = state.strokeCap;
  runtime->strokeJoin = state.strokeJoin;
  runtime->curveTightness = state.curveTightness;
  runtime->angleMode = state.angleMode;
  runtime->blendMode = state.blendMode;
  runtime->eraseActive = state.eraseActive;
  runtime->eraseFillStrength = state.eraseFillStrength;
  runtime->eraseStrokeStrength = state.eraseStrokeStrength;
  runtime->clipCapturing = state.clipCapturing;
  runtime->clipInvert = state.clipInvert;
  runtime->textFontName = state.textFontName;
  runtime->textStyle = state.textStyle;
  runtime->textWrap = state.textWrap;
  runtime->textSize = state.textSize;
  runtime->textLeading = state.textLeading;
  runtime->textLeadingExplicit = state.textLeadingExplicit;
  runtime->textAlignH = state.textAlignH;
  runtime->textAlignV = state.textAlignV;
  runtime->randomState = state.randomState;
  runtime->gaussianHasSpare = state.gaussianHasSpare;
  runtime->gaussianSpare = state.gaussianSpare;
  runtime->noiseSeed = state.noiseSeed;
  runtime->noiseOctaves = state.noiseOctaves;
  runtime->noiseFalloff = state.noiseFalloff;
  runtime->noiseInitialized = false;
  runtime->noiseValues.clear();
  ResetRuntimeTransientDrawingState(runtime, false);
}

void UpdateFrameGlobals(
  JSContextRef ctx,
  JSObjectRef globalObject,
  JsHostRuntime* runtime,
  const ScenePayload& scene,
  PF_LayerDef* output,
  double frameRate,
  double currentTime,
  long frameCount
) {
  if (runtime) {
    runtime->currentFrameCount = frameCount;
    runtime->currentTimeSeconds = currentTime;
  }
  SetJsNumber(ctx, globalObject, "width", GetSceneWidth(scene, output));
  SetJsNumber(ctx, globalObject, "height", GetSceneHeight(scene, output));
  SetJsNumber(ctx, globalObject, "frameCount", static_cast<double>(frameCount));
  SetJsNumber(ctx, globalObject, "time", currentTime);
  SetJsNumber(ctx, globalObject, "deltaTime", frameRate > 0.0 ? (1000.0 / frameRate) : 0.0);
  SetJsNumber(ctx, globalObject, "millis", currentTime * 1000.0);
}

bool BuildSettledDisplaySceneForFrame(
  PF_InData* in_data,
  CachedSketchState* cache,
  PF_LayerDef* output,
  JSObjectRef globalObject,
  long frame,
  double simulationFrameRate,
  const ControllerPoolState& frameControllerState,
  ScenePayload* settledSceneOut,
  std::string* errorMessage
) {
  if (!cache || !cache->context || !cache->drawFn || !settledSceneOut) {
    if (errorMessage) {
      *errorMessage = "Invalid state for settled display evaluation.";
    }
    return false;
  }

  std::string primaryRuntimeStateJson;
  if (const auto captured = CaptureRuntimeState(cache->context, errorMessage)) {
    primaryRuntimeStateJson = *captured;
  } else {
    if (errorMessage && errorMessage->empty()) {
      *errorMessage = "Failed to capture runtime state for settled display evaluation.";
    }
    return false;
  }

  const RuntimeEngineState primaryEngineState = CaptureRuntimeEngineState(cache->runtime);
  const ScenePayload primaryRuntimeScene = cache->runtime.scene;

  cache->runtime.scene.commands.clear();
  cache->runtime.scene.imageAssets.clear();
  ResetRuntimeTransientDrawingState(&cache->runtime, true);
  UpdateFrameGlobals(
    cache->context,
    globalObject,
    &cache->runtime,
    cache->runtime.scene,
    output,
    simulationFrameRate,
    simulationFrameRate > 0.0 ? static_cast<double>(frame - 1) / simulationFrameRate : 0.0,
    std::max<long>(1, cache->runtime.loopState.drawCount)
  );

  bool controllerApplied = false;
  {
    const ScopedActiveRuntime activeRuntime(&cache->runtime);
    controllerApplied = ApplyControllerStateToRuntime(
      in_data,
      &cache->runtime,
      cache->context,
      frameControllerState,
      false,
      errorMessage
    );
  }
  if (!controllerApplied) {
    return false;
  }

  bool drawOk = false;
  {
    const ScopedActiveRuntime activeRuntime(&cache->runtime);
    const ScopedRuntimeUserDraw userDraw(&cache->runtime.loopState);
    drawOk = CallFunction(cache->context, globalObject, cache->drawFn, errorMessage);
  }
  if (!drawOk) {
    return false;
  }

  *settledSceneOut = cache->runtime.scene;

  if (!RestoreRuntimeState(cache->context, primaryRuntimeStateJson, errorMessage)) {
    return false;
  }
  RestoreRuntimeEngineState(&cache->runtime, primaryEngineState);
  cache->runtime.scene = primaryRuntimeScene;
  cache->controllerState = frameControllerState;
  cache->controllerStateHash = frameControllerState.stateHash;
  cache->hasControllerState = true;
  return true;
}

void ResetCachedSketchState(CachedSketchState* cache) {
  if (!cache) {
    return;
  }

  if (cache->context) {
    if (cache->drawFn) {
      JSValueUnprotect(cache->context, cache->drawFn);
      cache->drawFn = NULL;
    }
    JSGlobalContextRelease(cache->context);
    cache->context = NULL;
  }

  cache->latestScene = ScenePayload();
  cache->runtime = JsHostRuntime();
  cache->source.clear();
  cache->sourceHash.clear();
  cache->controllerHash.clear();
  cache->softCodeCues.clear();
  cache->nextSoftCodeCueIndex = 0;
  cache->controllerStateHash.clear();
  cache->controllerState = ControllerPoolState();
  cache->hasControllerState = false;
  cache->frameCacheBudgetBytes = kDefaultRecentFrameBudgetBytes;
  cache->checkpointInterval = 12;
  cache->codeStartTime = A_Time{0, 1};
  cache->hostTimeStep = 0;
  cache->hostTimeScale = 1;
  cache->outputWidth = 0;
  cache->outputHeight = 0;
  cache->lastFrame = 0;
  cache->simulatedFrame = 0;
  cache->controllerHistoryDirty = false;
  cache->controllerHistoryDirtyFrame = -1;
  cache->valid = false;
  cache->history = FrameHistory();
  cache->frameControllerTimelineHashes.clear();
}

bool ApplySoftCodeCuesForFrame(
  CachedSketchState* cache, PF_InData* in_data, long frame, std::string* errorMessage
);

bool InitializeCachedSketchState(
  CachedSketchState* cache,
  PF_InData* in_data,
  PF_LayerDef* output,
  const std::string& source,
  const std::string& sourceHash,
  const std::string& debugTracePath,
  const std::string& controllerHash,
  const std::vector<RuntimeSoftCodeCue>& softCodeCues,
  const A_Time& codeStartTime,
  const ControllerPoolState* controllerState,
  double pixelDensity,
  std::size_t frameCacheBudgetBytes,
  long checkpointInterval,
  std::string* errorMessage
) {
  if (!cache || !output) {
    if (errorMessage) {
      *errorMessage = "Invalid cache initialization request.";
    }
    return false;
  }

  ResetCachedSketchState(cache);

  cache->context = JSGlobalContextCreate(NULL);
  if (!cache->context) {
    if (errorMessage) {
      *errorMessage = "Could not create JavaScript runtime.";
    }
    return false;
  }

  cache->source = source;
  cache->sourceHash = sourceHash;
  cache->controllerHash = controllerHash;
  cache->softCodeCues = softCodeCues;
  cache->nextSoftCodeCueIndex = 0;
  cache->codeStartTime = NormalizeCodeCueTime(codeStartTime);
  cache->hostTimeStep = in_data ? in_data->time_step : 0;
  cache->hostTimeScale = in_data
    ? std::max<A_u_long>(1, in_data->time_scale)
    : 1;
  cache->frameCacheBudgetBytes = frameCacheBudgetBytes > 0 ? frameCacheBudgetBytes : kDefaultRecentFrameBudgetBytes;
  cache->checkpointInterval = checkpointInterval > 0 ? checkpointInterval : 12;
  cache->outputWidth = output->width;
  cache->outputHeight = output->height;
  cache->runtime.scene.canvasWidth = static_cast<double>(output->width);
  cache->runtime.scene.canvasHeight = static_cast<double>(output->height);
  // The first displayed scene owns the initial transparent canvas, including
  // setup-only drawings and setup pixels read by the first draw.
  SceneCommand initialClear;
  initialClear.type = "clear";
  cache->runtime.scene.commands.push_back(std::move(initialClear));
  cache->runtime.desiredFrameRate = GetFrameRate(in_data);
  cache->runtime.randomState = 0x12345678UL;
  cache->runtime.pixelDensity = std::max(1.0, pixelDensity);
  cache->runtime.debugTracePath = debugTracePath;
  cache->runtime.currentFrameCount = 0;
  cache->runtime.currentTimeSeconds = 0.0;

  ControllerPoolState initialControllerState = controllerState ? *controllerState : ControllerPoolState();
  if (in_data &&
      !CheckoutControllerStateForSketchFrame(
        in_data,
        0,
        cache->runtime.desiredFrameRate,
        &initialControllerState,
        errorMessage
      )) {
    ResetCachedSketchState(cache);
    return false;
  }
  const bool hasControllerInputs = !g_activeControllerTimeline || !g_activeControllerTimeline->empty();
  if (hasControllerInputs) initialControllerState.stateHash = BuildControllerStateHash(initialControllerState);
  cache->controllerStateHash = initialControllerState.stateHash;
  cache->controllerState = initialControllerState;
  cache->hasControllerState = true;

  JSObjectRef globalObject = JSContextGetGlobalObject(cache->context);
  InstallRuntimeBootstrap(cache->context, globalObject);
  UpdateFrameGlobals(
    cache->context,
    globalObject,
    &cache->runtime,
    cache->runtime.scene,
    output,
    cache->runtime.desiredFrameRate,
    0.0,
    0
  );

  const std::vector<runtime_internal::CapturedBinding> capturedBindings =
    ExtractTopLevelBindings(source);
  const std::string bindingRegistrationScript =
    BuildBindingRegistrationScript(capturedBindings);

  std::string instrumentedSource = source;
  if (!bindingRegistrationScript.empty()) {
    instrumentedSource.push_back('\n');
    instrumentedSource.append(bindingRegistrationScript);
  }

  bool sourceEvaluated = false;
  {
    const ScopedActiveRuntime activeRuntime(&cache->runtime);
    sourceEvaluated = EvaluateScript(
      cache->context,
      instrumentedSource,
      "momentum-sketch.js",
      NULL,
      errorMessage
    );
  }
  if (!sourceEvaluated) {
    ResetCachedSketchState(cache);
    return false;
  }

  JSValueRef setupFn = GetBindingValue(cache->context, "setup", errorMessage);
  if (errorMessage && !errorMessage->empty()) {
    ResetCachedSketchState(cache);
    return false;
  }

  JSValueRef preloadFn = GetBindingValue(cache->context, "preload", errorMessage);
  if (errorMessage && !errorMessage->empty()) {
    ResetCachedSketchState(cache);
    return false;
  }

  JSValueRef drawFn = GetBindingValue(cache->context, "draw", errorMessage);
  if (errorMessage && !errorMessage->empty()) {
    ResetCachedSketchState(cache);
    return false;
  }

  if (preloadFn && !JSValueIsNull(cache->context, preloadFn) && !JSValueIsUndefined(cache->context, preloadFn)) {
    if (!ApplyControllerStateToRuntime(
          in_data,
          &cache->runtime,
          cache->context,
          initialControllerState,
          false,
          errorMessage
        )) {
      ResetCachedSketchState(cache);
      return false;
    }
    const ScopedActiveRuntime activeRuntime(&cache->runtime);
    const bool preloadOk = CallFunction(cache->context, globalObject, preloadFn, errorMessage);
    if (!preloadOk) {
      ResetCachedSketchState(cache);
      return false;
    }
  }

  if (!ApplyControllerStateToRuntime(
        in_data,
        &cache->runtime,
        cache->context,
        initialControllerState,
        false,
        errorMessage
      )) {
    ResetCachedSketchState(cache);
    return false;
  }
  bool setupOk = false;
  {
    const ScopedActiveRuntime activeRuntime(&cache->runtime);
    setupOk = CallFunction(cache->context, globalObject, setupFn, errorMessage);
  }
  if (!setupOk) {
    ResetCachedSketchState(cache);
    return false;
  }
  CompleteRuntimeSetup(&cache->runtime.loopState);

  if (drawFn && !JSValueIsNull(cache->context, drawFn) && !JSValueIsUndefined(cache->context, drawFn)) {
    cache->drawFn = drawFn;
    JSValueProtect(cache->context, cache->drawFn);

    if (!ApplySoftCodeCuesForFrame(cache, in_data, 1, errorMessage)) {
      ResetCachedSketchState(cache);
      return false;
    }
    // AE frame 1 is the segment origin. setup and the first draw share it.
    if (BeginRuntimeDrawTick(&cache->runtime.loopState)) {
      ResetRuntimeTransientDrawingState(&cache->runtime, true);
      UpdateFrameGlobals(
        cache->context,
        globalObject,
        &cache->runtime,
        cache->runtime.scene,
        output,
        cache->runtime.desiredFrameRate,
        0.0,
        cache->runtime.loopState.drawCount + 1
      );

      bool initialDrawOk = false;
      {
        const ScopedActiveRuntime activeRuntime(&cache->runtime);
        const ScopedRuntimeUserDraw userDraw(&cache->runtime.loopState);
        initialDrawOk = CallFunction(
          cache->context,
          globalObject,
          cache->drawFn,
          errorMessage
        );
      }
      if (!initialDrawOk) {
        ResetCachedSketchState(cache);
        return false;
      }
      CompleteRuntimeDraw(&cache->runtime.loopState);
    }
  }

  cache->latestScene = cache->runtime.scene;
  cache->lastFrame = 1;
  cache->simulatedFrame = 1;
  cache->valid = true;
  if (!cache->history.Store(1, cache->latestScene, initialControllerState.stateHash.empty() ? nullptr : &cache->controllerState, cache->frameCacheBudgetBytes, errorMessage)) {
    ResetCachedSketchState(cache);
    return false;
  }
#if defined(_WIN32)
  JSGarbageCollect(cache->context);
#endif
  return true;
}

double GetSimulationFrameRate(const CachedSketchState& cache, PF_InData* in_data) {
  return cache.runtime.desiredFrameRate > 0.0 ? cache.runtime.desiredFrameRate : GetFrameRate(in_data);
}

long ResolveRuntimeTimelineFrame(
  const A_Time& time,
  const A_Time& startTime,
  PF_InData* in_data,
  CodeTimelineFrameRounding rounding
) {
  // Code Cues belong to AE's host timeline. A sketch-level frameRate() call
  // may change animation globals, but it must never move an AE keyframe.
  return ResolveCodeTimelineFrame(
    time,
    startTime,
    in_data ? in_data->time_step : 0,
    in_data ? std::max<A_u_long>(1, in_data->time_scale) : 1,
    rounding
  );
}

long ResolveSoftCodeCueFrame(
  const RuntimeSoftCodeCue& cue,
  const CachedSketchState& cache,
  PF_InData* in_data
) {
  return ResolveRuntimeTimelineFrame(
    cue.time,
    cache.codeStartTime,
    in_data,
    CodeTimelineFrameRounding::kUp
  );
}

bool ApplySoftCodeCuesForFrame(
  CachedSketchState* cache,
  PF_InData* in_data,
  long frame,
  std::string* errorMessage
) {
  if (!cache || !cache->context) {
    return false;
  }

  while (cache->nextSoftCodeCueIndex < cache->softCodeCues.size()) {
    const RuntimeSoftCodeCue& cue =
      cache->softCodeCues[cache->nextSoftCodeCueIndex];
    if (ResolveSoftCodeCueFrame(cue, *cache, in_data) > frame) {
      break;
    }

    bool cueEvaluated = false;
    {
      const ScopedActiveRuntime activeRuntime(&cache->runtime);
      cueEvaluated = EvaluateScript(
        cache->context,
        cue.patchSource,
        "momentum-soft-code-cue.js",
        NULL,
        errorMessage
      );
    }
    if (!cueEvaluated) {
      return false;
    }
    JSValueRef nextDrawFn = GetBindingValue(
      cache->context,
      "draw",
      errorMessage
    );
    if ((errorMessage && !errorMessage->empty()) ||
        !nextDrawFn ||
        JSValueIsNull(cache->context, nextDrawFn) ||
        JSValueIsUndefined(cache->context, nextDrawFn)) {
      if (errorMessage && errorMessage->empty()) {
        *errorMessage = "Soft Code Cue did not produce a callable draw function.";
      }
      return false;
    }

    JSValueProtect(cache->context, nextDrawFn);
    if (cache->drawFn) {
      JSValueUnprotect(cache->context, cache->drawFn);
    }
    cache->drawFn = nextDrawFn;
    runtime_internal::AppendEffectRuntimeDiagnostic(
      in_data,
      "soft-code-cue-applied",
      0,
      static_cast<PF_ParamIndex>(-1),
      frame,
      "cueIndex=" + std::to_string(cache->nextSoftCodeCueIndex) +
        " sourceHash=" + cue.sourceHash
    );
    cache->nextSoftCodeCueIndex += 1;
  }
  return true;
}

bool AdvanceCachedSketchState(
  CachedSketchState* cache,
  PF_InData* in_data,
  PF_LayerDef* output,
  long targetFrame,
  const FrameSequence<std::uint64_t>& timelineHashes,
  const std::function<bool()>& shouldCancel,
  std::string* errorMessage
) {
  if (!cache || !cache->valid || !output) {
    if (errorMessage) {
      *errorMessage = "Invalid cached sketch state.";
    }
    return false;
  }

  if (!cache->drawFn) {
    cache->latestScene = cache->runtime.scene;
    cache->simulatedFrame = cache->lastFrame;
    return true;
  }

  const double simulationFrameRate = GetSimulationFrameRate(*cache, in_data);
  JSObjectRef globalObject = JSContextGetGlobalObject(cache->context);

  for (long frame = cache->simulatedFrame + 1; frame <= targetFrame; ++frame) {
    // Cancel between complete ticks to keep the published frames and the live
    // JavaScript continuation available to other render invocations.
    if (shouldCancel && shouldCancel()) {
      if (errorMessage) {
        *errorMessage = "render-cancelled";
      }
      return false;
    }
    if (!ApplySoftCodeCuesForFrame(
          cache,
          in_data,
          frame,
          errorMessage
        )) {
      return false;
    }
    const bool hasControllerInputs = !g_activeControllerTimeline || !g_activeControllerTimeline->empty();
    const std::string previousControllerStateHash = hasControllerInputs
      ? BuildControllerStateHash(cache->controllerState, false) : std::string();
    const bool hadPreviousControllerState = cache->hasControllerState;
    ControllerPoolState frameControllerState;
    if (!CheckoutControllerStateForSketchFrame(
          in_data,
          frame,
          simulationFrameRate,
          &frameControllerState,
          errorMessage
        )) {
      return false;
    }
    cache->runtime.scene.commands.clear();
    cache->runtime.scene.imageAssets.clear();

    if (hasControllerInputs) {
      const ScopedActiveRuntime activeRuntime(&cache->runtime);
      if (!ApplyControllerStateToRuntime(
            in_data, &cache->runtime, cache->context, frameControllerState, true, errorMessage)) {
        cache->valid = false;
        return false;
      }
    }
    const bool shouldDraw = BeginRuntimeDrawTick(&cache->runtime.loopState);

    bool drawAgain = shouldDraw;
    long drawsThisTick = 0;
    while (drawAgain) {
      ResetRuntimeTransientDrawingState(&cache->runtime, true);
      UpdateFrameGlobals(
        cache->context,
        globalObject,
        &cache->runtime,
        cache->runtime.scene,
        output,
        simulationFrameRate,
        simulationFrameRate > 0.0 ? static_cast<double>(frame - 1) / simulationFrameRate : 0.0,
        cache->runtime.loopState.drawCount + 1
      );

      bool drawOk = false;
      {
        const ScopedActiveRuntime activeRuntime(&cache->runtime);
        const ScopedRuntimeUserDraw userDraw(&cache->runtime.loopState);
        drawOk = CallFunction(
          cache->context,
          globalObject,
          cache->drawFn,
          errorMessage
        );
      }
      if (!drawOk) {
        cache->valid = false;
        return false;
      }
      CompleteRuntimeDraw(&cache->runtime.loopState);
      drawsThisTick += 1;

      drawAgain =
        drawsThisTick < kMaxPendingRedraws &&
        ConsumeRuntimeQueuedRedraw(&cache->runtime.loopState);
    }

    ScenePayload frameScene = cache->runtime.scene;
    // Source time/revision changes are frame inputs, not interactive edits.
    // Including their fingerprints here ran draw() a second time every frame,
    // including full JS state capture and another loadPixels(). Cache identity
    // still includes getters; only the legacy interactive settling pass omits them.
    if (hasControllerInputs && shouldDraw && drawsThisTick == 1 && hadPreviousControllerState &&
        previousControllerStateHash != BuildControllerStateHash(frameControllerState, false)) {
      ScenePayload settledScene;
      if (!BuildSettledDisplaySceneForFrame(
            in_data,
            cache,
            output,
            globalObject,
            frame,
            simulationFrameRate,
            frameControllerState,
            &settledScene,
            errorMessage
          )) {
        cache->valid = false;
        return false;
      }
      frameScene = settledScene;
    }
    // Keep the live evaluator as a forward-only lane. Both executors consume
    // these immutable per-frame command deltas through BitmapFramePlan; the
    // evaluator no longer owns a backend-specific raster history.
    cache->latestScene = frameScene;
    cache->runtime.scene = frameScene;

    cache->lastFrame = frame;
    cache->simulatedFrame = frame;
    cache->controllerState = frameControllerState;
    cache->controllerStateHash = frameControllerState.stateHash;
    cache->hasControllerState = true;
    // On a controller edit JS rebuilds its state by running from setup. Keep
    // the recorded output of unchanged frames, including unseeded randomness.
    const auto* snapshot = frame == targetFrame && hasControllerInputs ? &cache->controllerState : nullptr;
    if (!cache->history.Contains(frame) &&
        !cache->history.Store(frame, frameScene, snapshot, cache->frameCacheBudgetBytes, errorMessage)) {
      cache->valid = false;
      return false;
    }
    if (static_cast<std::size_t>(frame) < timelineHashes.size()) {
      cache->frameControllerTimelineHashes[frame] = timelineHashes[static_cast<std::size_t>(frame)];
    }
  }

#if defined(_WIN32)
  JSGarbageCollect(cache->context);
#endif
  return true;
}

}  // namespace

bool ResolveInvocationColorControllerDefault(
  PF_InData* in_data,
  PF_ParamIndex colorParamIndex,
  ControllerColorValue* outColor
) {
  if (!outColor || colorParamIndex < ControllerColorValueParamIndex(0) ||
      colorParamIndex > ControllerColorValueParamIndex(kControllerSlotCount - 1)) {
    return false;
  }
  const int relativeIndex = static_cast<int>(
    colorParamIndex - ControllerColorValueParamIndex(0)
  );
  if ((relativeIndex % kControllerParamKindsPerSlot) != 0) {
    return false;
  }
  const int logicalSlot = relativeIndex / kControllerParamKindsPerSlot;
  if (logicalSlot < 0 || logicalSlot >= kControllerSlotCount) {
    return false;
  }

  const RuntimeSketchBundle* bundle = g_activeRuntimeDocument;
  if (!bundle) {
    return false;
  }

  const RuntimeControllerSlotSpec* slotSpec = FindControllerSlotSpec(*bundle, logicalSlot);
  if (!slotSpec || slotSpec->kind != RuntimeControllerSlotKind::kColor) {
    return false;
  }

  *outColor = ResolveColorControllerDefaultValue(*bundle, logicalSlot);
  return true;
}

std::uint64_t ResolveEffectDocumentCacheIdentity(
  std::uint64_t lineageIdentity,
  const std::string& sourceHash,
  const A_Time& codeStartTime
) {
  std::uint64_t hash = 1469598103934665603ULL;
  auto mixByte = [&](std::uint8_t byte) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  };
  for (int byteIndex = 0; byteIndex < 8; ++byteIndex) {
    mixByte(static_cast<std::uint8_t>(
      (lineageIdentity >> (byteIndex * 8)) & 0xffU
    ));
  }
  for (const unsigned char byte : sourceHash) {
    mixByte(byte);
  }
  const A_Time normalizedStart = NormalizeCodeCueTime(codeStartTime);
  const std::uint64_t startValue = static_cast<std::uint64_t>(
    static_cast<std::int64_t>(normalizedStart.value)
  );
  const std::uint64_t startScale = normalizedStart.scale;
  for (int byteIndex = 0; byteIndex < 8; ++byteIndex) {
    mixByte(static_cast<std::uint8_t>(
      (startValue >> (byteIndex * 8)) & 0xffU
    ));
    mixByte(static_cast<std::uint8_t>(
      (startScale >> (byteIndex * 8)) & 0xffU
    ));
  }
  const std::uint64_t documentIdentity = hash ? hash : 1ULL;
  {
    const std::lock_guard<std::mutex> lock(gEffectDocumentCacheIdentitiesMutex);
    gEffectDocumentCacheIdentities[lineageIdentity].insert(documentIdentity);
  }
  return documentIdentity;
}

std::uintptr_t ResolveEffectPreparationCacheKey(std::uint64_t lineageIdentity) {
  return BuildPersistentRuntimeKey(lineageIdentity, 1);
}

std::uintptr_t ResolveEffectRenderCacheKey(std::uint64_t lineageIdentity) {
  return BuildPersistentRuntimeKey(lineageIdentity, 2);
}

std::uintptr_t ResolveEffectRenderCacheKeyForScale(
  std::uint64_t lineageIdentity,
  double scaleX,
  double scaleY
) {
  const double safeScale = std::min(
    std::max(0.0, scaleX),
    std::max(0.0, scaleY)
  );
  if (safeScale >= 0.999999) {
    return ResolveEffectRenderCacheKey(lineageIdentity);
  }
  // Keep AE's interactive downsample canvases away from the exact lane so a
  // preview resize cannot evict full-resolution checkpoints.
  const std::uint32_t lane = safeScale > 0.60
    ? 4U
    : safeScale > 0.40
      ? 5U
      : safeScale > 0.28
        ? 6U
        : 7U;
  return BuildPersistentRuntimeKey(lineageIdentity, lane);
}

void InvalidateEffectPersistentRenderCaches(
  std::uint64_t lineageIdentity,
  const char* reason
) {
  if (lineageIdentity == 0) {
    return;
  }
  std::vector<std::uint64_t> cacheIdentities = {lineageIdentity};
  {
    const std::lock_guard<std::mutex> lock(gEffectDocumentCacheIdentitiesMutex);
    const auto found = gEffectDocumentCacheIdentities.find(lineageIdentity);
    if (found != gEffectDocumentCacheIdentities.end()) {
      cacheIdentities.insert(
        cacheIdentities.end(),
        found->second.begin(),
        found->second.end()
      );
      gEffectDocumentCacheIdentities.erase(found);
    }
  }
  for (const std::uint64_t cacheIdentity : cacheIdentities) {
    ClearCachedSketchByKey(ResolveEffectPreparationCacheKey(cacheIdentity), reason);
    ClearCachedSketchByKey(ResolveEffectRenderCacheKey(cacheIdentity), reason);
    for (std::uint32_t lane = 4U; lane <= 7U; ++lane) {
      ClearCachedSketchByKey(BuildPersistentRuntimeKey(cacheIdentity, lane), reason);
    }
  }
}

std::string GetEffectSessionControllerUiHash(std::uintptr_t sessionKey) {
  const auto state = ResolveEffectRuntimeState(sessionKey, false);
  if (!state) {
    return std::string();
  }
  const std::lock_guard<std::recursive_mutex> lock(state->mutex);
  return state->syncedControllerUiHash;
}

void SetEffectSessionControllerUiHash(
  std::uintptr_t sessionKey,
  const std::string& hash
) {
  const auto state = ResolveEffectRuntimeState(sessionKey, true);
  if (!state) {
    return;
  }
  const std::lock_guard<std::recursive_mutex> lock(state->mutex);
  state->syncedControllerUiHash = hash;
}

void ClearCachedSketchByKey(std::uintptr_t cacheKey, const char* reason) {
  if (!cacheKey) {
    return;
  }
  const auto runtimeState = RemoveEffectRuntimeState(cacheKey);
  if (runtimeState) {
    const std::lock_guard<std::recursive_mutex> lock(runtimeState->mutex);
    runtimeState->sketch.history.ClearPlans();
    runtimeState->independentSurfaceFrames.clear();
    ResetCachedSketchState(&runtimeState->sketch);
  }
  bitmap::gpu::ClearCache(static_cast<std::uint64_t>(cacheKey));
  bitmap::resources::Clear(static_cast<std::uint64_t>(cacheKey));
}

void ClearAllCachedSketches() {
  ClearNativeGetterFrames();
  std::vector<std::shared_ptr<EffectRuntimeState>> runtimeStates;
  {
    const std::lock_guard<std::mutex> lock(gEffectRuntimeStatesMutex);
    for (const auto& entry : gEffectRuntimeStates) {
      runtimeStates.push_back(entry.second);
    }
    gEffectRuntimeStates.clear();
  }
  for (const auto& runtimeState : runtimeStates) {
    const std::lock_guard<std::recursive_mutex> lock(runtimeState->mutex);
    runtimeState->sketch.history.ClearPlans();
    runtimeState->independentSurfaceFrames.clear();
    ResetCachedSketchState(&runtimeState->sketch);
  }
  {
    const std::lock_guard<std::mutex> lock(gEffectDocumentCacheIdentitiesMutex);
    gEffectDocumentCacheIdentities.clear();
  }
  bitmap::resources::ClearAll();
}

long ResolveSketchTargetFrame(
  PF_InData* in_data,
  std::uintptr_t runtimeKey
) {
  const A_Time currentTime = in_data
    ? A_Time{
        in_data->current_time,
        std::max<A_u_long>(1, in_data->time_scale)
      }
    : A_Time{0, 1};
  A_Time codeStartTime = {0, 1};
  const auto runtimeState = ResolveEffectRuntimeState(runtimeKey, false);
  if (runtimeState) {
    const std::lock_guard<std::recursive_mutex> lock(runtimeState->mutex);
    if (runtimeState->hasDocument) {
      codeStartTime = runtimeState->document.codeStartTime;
    }
  }
  return ResolveCodeTimelineFrame(
    currentTime,
    codeStartTime,
    in_data ? in_data->time_step : 0,
    in_data ? std::max<A_u_long>(1, in_data->time_scale) : 1,
    CodeTimelineFrameRounding::kDown
  );
}

double ResolveSketchSimulationFrameRate(
  PF_InData* in_data,
  std::uintptr_t runtimeKey
) {
  const std::uintptr_t cacheKey = runtimeKey
    ? runtimeKey
    : ResolveEffectRuntimeKey(in_data);
  double simulationFrameRate = GetFrameRate(in_data);
  const auto runtimeState = ResolveEffectRuntimeState(cacheKey, false);
  if (runtimeState) {
    const std::lock_guard<std::recursive_mutex> lock(runtimeState->mutex);
    if (runtimeState->sketch.valid) {
      simulationFrameRate = GetSimulationFrameRate(runtimeState->sketch, in_data);
    }
  }
  return simulationFrameRate;
}

bool PrepareEffectRuntimeDocument(
  PF_InData* in_data,
  std::uintptr_t invocationKey,
  std::uintptr_t preparationCacheKey,
  const RuntimeSketchBundle* documentOverride,
  std::string* errorMessage
) {
  if (!invocationKey || !preparationCacheKey) {
    if (errorMessage) {
      *errorMessage = "PreRender could not allocate an isolated render runtime.";
    }
    return false;
  }

  const auto preparationState = ResolveEffectRuntimeState(preparationCacheKey, true);
  const auto invocationState = ResolveEffectRuntimeState(invocationKey, true);
  if (!preparationState || !invocationState) {
    if (errorMessage) {
      *errorMessage = "Could not create Effect-local runtime state during PreRender.";
    }
    return false;
  }

  RuntimeSketchBundle preparedDocument;
  {
    const std::lock_guard<std::recursive_mutex> lock(preparationState->mutex);
    if (!documentOverride || !documentOverride->hasEmbeddedSource) {
      if (errorMessage) {
        *errorMessage =
          "PreRender requires a Code document checked out from AE parameters.";
      }
      return false;
    }
    RuntimeSketchBundle loadedDocument = *documentOverride;
    if (errorMessage) {
      errorMessage->clear();
    }

    if (!preparationState->hasDocument ||
        preparationState->document.sourceHash != loadedDocument.sourceHash ||
        preparationState->document.controllerHash != loadedDocument.controllerHash ||
        !CodeCueTimesEqual(
          preparationState->document.codeStartTime,
          loadedDocument.codeStartTime
        )) {
      preparationState->document = std::move(loadedDocument);
      preparationState->hasDocument = true;
      preparationState->controllerTimeline.clear();
      preparationState->controllerTimelinePrefixHashes.clear();
      preparationState->controllerDependencyParamIndices.clear();
      preparationState->controllerDependencyStates.clear();
      preparationState->hasControllerDependencyStates = false;
      preparationState->controllerTimelineHash.clear();
      preparationState->controllerTimelineFrameRate = 0.0;
      preparationState->controllerTimelineTargetFrame = -1;
      preparationState->hasControllerTimeline = false;
    }
    preparedDocument = preparationState->document;
    preparationState->hasPixelGetter.store(
      DocumentHasPixelGetter(preparedDocument), std::memory_order_release);
  }

  {
    const std::lock_guard<std::recursive_mutex> lock(invocationState->mutex);
    invocationState->document = std::move(preparedDocument);
    invocationState->hasDocument = true;
    invocationState->hasPixelGetter.store(
      DocumentHasPixelGetter(invocationState->document), std::memory_order_release);
  }
  return true;
}

bool CopyInvocationPixelGetterTimeline(std::uintptr_t invocationKey, int pixelSlot,
  std::vector<std::shared_ptr<const GetterSample>>* samples) {
  if (!samples || pixelSlot < 0 || pixelSlot >= kControllerSlotCount) return false;
  const auto state = ResolveEffectRuntimeState(invocationKey, false);
  if (!state) return false;
  const std::lock_guard<std::recursive_mutex> lock(state->mutex);
  if (!state->hasControllerTimeline) return false;
  samples->clear();
  samples->reserve(state->controllerTimeline.size());
  for (std::size_t i = 0; i < state->controllerTimeline.size(); ++i) {
    const auto& frame = state->controllerTimeline[i];
    samples->emplace_back(frame, &frame->pixelGetters[pixelSlot]);
  }
  return true;
}

bool CaptureEffectControllerTimeline(
  PF_InData* in_data,
  std::uintptr_t invocationKey,
  std::uintptr_t preparationCacheKey,
  long* targetFrameOut,
  std::string* timelineHashOut,
  std::string* errorMessage
) {
  if (!in_data || !invocationKey || !preparationCacheKey) {
    if (errorMessage) {
      *errorMessage = "Controller timeline capture is missing its render invocation.";
    }
    return false;
  }

  const auto invocationState = ResolveEffectRuntimeState(invocationKey, false);
  const auto preparationState = ResolveEffectRuntimeState(preparationCacheKey, false);
  if (!invocationState || !preparationState) {
    if (errorMessage) {
      *errorMessage = "Controller timeline capture could not resolve the render runtime.";
    }
    return false;
  }

  RuntimeSketchBundle document;
  {
    const std::lock_guard<std::recursive_mutex> lock(invocationState->mutex);
    if (!invocationState->hasDocument) {
      if (errorMessage) {
        *errorMessage = "Controller timeline capture requires a prepared Sketch Document.";
      }
      return false;
    }
    document = invocationState->document;
  }
  const ScopedRuntimeDocument documentScope(&document);
  const double simulationFrameRate = GetFrameRate(in_data);
  const A_Time currentTime = {
    in_data->current_time,
    std::max<A_u_long>(1, in_data->time_scale)
  };
  const long targetFrame = ResolveCodeTimelineFrame(
    currentTime,
    document.codeStartTime,
    in_data->time_step,
    in_data->time_scale,
    CodeTimelineFrameRounding::kDown
  );

  bool hasGetters = false;
  std::vector<PF_ParamIndex> dependencyParamIndices;
  for (int logicalSlot = 0; logicalSlot < kControllerSlotCount; ++logicalSlot) {
    const RuntimeControllerSlotKind kind = ResolveControllerSlotKind(document, logicalSlot);
    if (kind == RuntimeControllerSlotKind::kNone) {
      continue;
    }
    if (kind == RuntimeControllerSlotKind::kPixelGetter || kind == RuntimeControllerSlotKind::kPropertyGetter) {
      hasGetters = true;
      const int getterSlot = GetterStreamSlotForControllerSlot(document, logicalSlot);
      if (getterSlot >= 0) dependencyParamIndices.push_back(GetterParamIndex(getterSlot));
      continue;
    }
    PF_ParamIndex paramIndex = ControllerPointParamIndex(logicalSlot);
    if (kind == RuntimeControllerSlotKind::kSlider) {
      paramIndex = ControllerSliderParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kAngle) {
      paramIndex = ControllerAngleValueParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kColor) {
      paramIndex = ControllerColorValueParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kCheckbox) {
      paramIndex = ControllerCheckboxParamIndex(logicalSlot);
    } else if (kind == RuntimeControllerSlotKind::kSelect) {
      paramIndex = ControllerSelectParamIndex(logicalSlot);
    }
    dependencyParamIndices.push_back(paramIndex);
  }

  if (dependencyParamIndices.empty() && !hasGetters) {
    const std::lock_guard<std::recursive_mutex> lock(invocationState->mutex);
    invocationState->controllerTimeline.clear();
    invocationState->controllerTimelinePrefixHashes.clear();
    invocationState->controllerTimelineHash = "no-controllers";
    invocationState->controllerTimelineFrameRate = simulationFrameRate;
    invocationState->controllerTimelineTargetFrame = targetFrame;
    invocationState->hasControllerTimeline = true;
    if (targetFrameOut) *targetFrameOut = targetFrame;
    if (timelineHashOut) *timelineHashOut = invocationState->controllerTimelineHash;
    return true;
  }

  AEFX_SuiteScoper<PF_ParamUtilsSuite3> paramUtilsSuite(
    in_data,
    kPFParamUtilsSuite,
    kPFParamUtilsSuiteVersion3,
    NULL
  );
  std::vector<PF_State> dependencyStates;
  bool capturedDependencyStates = paramUtilsSuite.get() != NULL;
  if (capturedDependencyStates) {
    dependencyStates.reserve(dependencyParamIndices.size());
    for (const PF_ParamIndex paramIndex : dependencyParamIndices) {
      PF_State state;
      AEFX_CLR_STRUCT(state);
      const PF_Err stateErr = paramUtilsSuite->PF_GetCurrentState(
        in_data->effect_ref,
        paramIndex,
        NULL,
        NULL,
        &state
      );
      if (stateErr != PF_Err_NONE) {
        capturedDependencyStates = false;
        dependencyStates.clear();
        break;
      }
      dependencyStates.push_back(state);
    }
  }

  ControllerTimeline timeline;
  FrameSequence<std::uint64_t> timelinePrefixHashes;
  const std::string getterRevision = hasGetters ? GetterProjectRevision(in_data) : std::string();
  const std::string timelineDocument = document.sourceHash + "/" + document.controllerHash +
    "@" + CodeCueTimeIdentity(document.codeStartTime);
  std::string timelineHashText;
  {
    const std::lock_guard<std::recursive_mutex> lock(preparationState->mutex);
    bool dependencyStatesMatch =
      capturedDependencyStates &&
      preparationState->controllerGetterRevision == getterRevision &&
      preparationState->hasControllerDependencyStates &&
      preparationState->controllerDependencyParamIndices == dependencyParamIndices &&
      preparationState->controllerDependencyStates.size() == dependencyStates.size();
    if (dependencyStatesMatch) {
      for (std::size_t index = 0; index < dependencyStates.size(); ++index) {
        A_Boolean identical = FALSE;
        const PF_Err compareErr = paramUtilsSuite->PF_AreStatesIdentical(
          in_data->effect_ref,
          &preparationState->controllerDependencyStates[index],
          &dependencyStates[index],
          &identical
        );
        if (compareErr != PF_Err_NONE || !identical) {
          dependencyStatesMatch = false;
          break;
        }
      }
    }
    const bool timelineCompatible =
      preparationState->hasControllerTimeline &&
      dependencyStatesMatch &&
      std::fabs(preparationState->controllerTimelineFrameRate - simulationFrameRate) < 1e-9 &&
      preparationState->controllerTimelineDocument == timelineDocument;
    if (!timelineCompatible) {
      preparationState->controllerTimeline.clear();
      preparationState->controllerTimelinePrefixHashes.clear();
      preparationState->controllerTimelineFrameRate = simulationFrameRate;
      preparationState->controllerTimelineTargetFrame = -1;
      preparationState->hasControllerTimeline = true;
    }
    preparationState->controllerDependencyParamIndices = dependencyParamIndices;
    preparationState->controllerGetterRevision = getterRevision;
    preparationState->controllerTimelineDocument = timelineDocument;
    preparationState->controllerDependencyStates = dependencyStates;
    preparationState->hasControllerDependencyStates = capturedDependencyStates;

    if (targetFrame < static_cast<long>(preparationState->controllerTimeline.size())) {
      ControllerPoolState liveTargetState;
      if (!CheckoutControllerStateAtTime(
            in_data,
            ResolveCodeTimelineFrameTimeValue(
              targetFrame,
              document.codeStartTime,
              in_data->time_step,
              in_data->time_scale
            ),
            &liveTargetState,
            errorMessage
          )) {
        return false;
      }
      const ControllerPoolState& cachedTargetState =
        *preparationState->controllerTimeline[static_cast<std::size_t>(targetFrame)];
      if (liveTargetState.stateHash != cachedTargetState.stateHash) {
        preparationState->controllerTimeline.clear();
        preparationState->controllerTimelinePrefixHashes.clear();
        preparationState->controllerTimelineTargetFrame = -1;
      }
    }

    std::uint64_t rollingHash = preparationState->controllerTimelinePrefixHashes.empty()
      ? 1469598103934665603ULL
      : preparationState->controllerTimelinePrefixHashes.back();
    const long firstMissingFrame = static_cast<long>(
      preparationState->controllerTimeline.size()
    );
    for (long frame = firstMissingFrame; frame <= targetFrame; ++frame) {
      ControllerPoolState state;
      if (!CheckoutControllerStateAtTime(
            in_data,
            ResolveCodeTimelineFrameTimeValue(
              frame,
              document.codeStartTime,
              in_data->time_step,
              in_data->time_scale
            ),
            &state,
            errorMessage
          )) {
        return false;
      }
      for (const unsigned char byte : state.stateHash) {
        rollingHash ^= static_cast<std::uint64_t>(byte);
        rollingHash *= 1099511628211ULL;
      }
      auto& history = preparationState->controllerTimeline;
      // Getter samples carry the exact checkout time even if their values match.
      auto sample = !hasGetters && !history.empty() && history.back()->stateHash == state.stateHash
        ? history.back() : std::make_shared<const ControllerPoolState>(std::move(state));
      history.push_back(std::move(sample));
      preparationState->controllerTimelinePrefixHashes.push_back(rollingHash);
    }

    if (targetFrame >= static_cast<long>(preparationState->controllerTimeline.size()) ||
        targetFrame >= static_cast<long>(preparationState->controllerTimelinePrefixHashes.size())) {
      if (errorMessage) {
        *errorMessage = "Controller timeline cache did not materialize the target frame.";
      }
      return false;
    }
    preparationState->controllerTimelineTargetFrame = std::max(
      preparationState->controllerTimelineTargetFrame,
      targetFrame
    );
    std::ostringstream hashStream;
    hashStream << std::hex << std::setfill('0') << std::setw(16)
               << preparationState->controllerTimelinePrefixHashes[static_cast<std::size_t>(targetFrame)];
    timelineHashText = hashStream.str();
    timeline = preparationState->controllerTimeline.prefix(targetFrame + 1);
    timelinePrefixHashes = preparationState->controllerTimelinePrefixHashes.prefix(targetFrame + 1);
  }

  {
    const std::lock_guard<std::recursive_mutex> lock(invocationState->mutex);
    invocationState->controllerTimeline = std::move(timeline);
    invocationState->controllerTimelinePrefixHashes = std::move(timelinePrefixHashes);
    invocationState->controllerTimelineHash = timelineHashText;
    invocationState->controllerTimelineFrameRate = simulationFrameRate;
    invocationState->controllerTimelineTargetFrame = targetFrame;
    invocationState->hasControllerTimeline = true;
  }

  if (targetFrameOut) {
    *targetFrameOut = targetFrame;
  }
  if (timelineHashOut) {
    *timelineHashOut = timelineHashText;
  }
  return true;
}

std::optional<ScenePayload> ExecuteSketchAtCurrentTime(
  PF_InData* in_data,
  std::uintptr_t invocationKey,
  std::uintptr_t renderCacheKey,
  PF_LayerDef* output,
  long* targetFrameOut,
  const std::function<bool()>& shouldCancel,
  std::string* errorMessage
) {
  const auto executeStarted = std::chrono::steady_clock::now();
  const auto invocationState = ResolveEffectRuntimeState(invocationKey, false);
  const auto renderState = ResolveEffectRuntimeState(renderCacheKey, true);
  if (!invocationState || !renderState) {
    if (errorMessage) {
      *errorMessage = "Could not resolve Effect-local runtime state.";
    }
    return std::nullopt;
  }
  if (shouldCancel && shouldCancel()) {
    if (errorMessage) {
      *errorMessage = "render-cancelled";
    }
    return std::nullopt;
  }
  const std::lock_guard<std::recursive_mutex> renderLock(renderState->mutex);
  const std::lock_guard<std::recursive_mutex> invocationLock(invocationState->mutex);
  if (!invocationState->hasDocument) {
    if (errorMessage) {
      *errorMessage =
        "PreRender did not prepare the requested Sketch Document for this invocation.";
    }
    return std::nullopt;
  }
  const RuntimeSketchBundle& bundle = invocationState->document;
  const ScopedRuntimeDocument documentScope(&bundle);
  if (!invocationState->hasControllerTimeline) {
    if (errorMessage) {
      *errorMessage = "PreRender did not capture the controller timeline for this invocation.";
    }
    return std::nullopt;
  }
  const ScopedControllerTimeline controllerTimelineScope(
    &invocationState->controllerTimeline
  );
  CachedSketchState& cache = renderState->sketch;
  std::ostringstream sourceIdentityStream;
    sourceIdentityStream
    << bundle.sourceHash << '@'
    << CodeCueTimeIdentity(bundle.codeStartTime);
  const std::string sourceIdentity = sourceIdentityStream.str();
  const bool sourceHashChanged =
    !bundle.sourceHash.empty() && cache.sourceHash != sourceIdentity;
  const bool controllerHashChanged = cache.controllerHash != bundle.controllerHash;
  const bool sizeChanged = cache.outputWidth != output->width || cache.outputHeight != output->height;
  const bool frameClockChanged = cache.valid && in_data && !CodeCueTimesEqual(
    A_Time{cache.hostTimeStep, std::max<A_u_long>(1, cache.hostTimeScale)},
    A_Time{in_data->time_step, std::max<A_u_long>(1, in_data->time_scale)}
  );
  std::optional<std::string> source;
  const long targetFrame = ResolveSketchTargetFrame(in_data, invocationKey);
  if (targetFrameOut) {
    *targetFrameOut = targetFrame;
  }

  if (!cache.valid ||
      sourceHashChanged ||
      controllerHashChanged ||
      sizeChanged ||
      frameClockChanged) {
    std::ostringstream invalidateReason;
    bool needsSeparator = false;
    auto appendInvalidateReason = [&](const char* token) {
      if (!token || !*token) {
        return;
      }
      if (needsSeparator) {
        invalidateReason << ',';
      }
      invalidateReason << token;
      needsSeparator = true;
    };
    if (!cache.valid) {
      appendInvalidateReason("cache-invalid");
    }
    if (sourceHashChanged) {
      appendInvalidateReason("source-changed");
    }
    if (controllerHashChanged) {
      appendInvalidateReason("controller-schema-changed");
    }
    if (sizeChanged) {
      appendInvalidateReason("output-size-changed");
    }
    if (frameClockChanged) {
      appendInvalidateReason("frame-clock-changed");
    }
    const std::string invalidateReasonText = invalidateReason.str();
    runtime_internal::AppendEffectRuntimeDiagnostic(
      in_data,
      "runtime-cache-rebuild",
      0,
      static_cast<PF_ParamIndex>(-1),
      targetFrame,
      invalidateReasonText
    );
    source = ReadRuntimeSketchSource(bundle);
    if (!source.has_value()) {
      if (errorMessage) {
        *errorMessage = "No runtime sketch source found.";
      }
      return std::nullopt;
    }

    // In stateful bitmap mode, the Metal accumulation canvas is keyed by the
    // same effect-local runtime key as the JS/frame cache. If the sketch source,
    // controller wiring, or output size changes, any retained GPU canvas is no
    // longer valid and must be discarded before the cache is rebuilt.
    ClearCachedBitmapFramePlansByKey(static_cast<std::uint64_t>(renderCacheKey));
    bitmap::gpu::ClearCache(static_cast<std::uint64_t>(renderCacheKey));
    bitmap::resources::Clear(static_cast<std::uint64_t>(renderCacheKey));
    ResetCachedSketchState(&cache);
    if (!InitializeCachedSketchState(
      &cache,
      in_data,
      output,
      *source,
      sourceIdentity,
      bundle.debugTracePath,
      bundle.controllerHash,
      bundle.softCodeCues,
      bundle.codeStartTime,
      NULL,
      bundle.pixelDensity,
      bundle.recentFrameBudgetBytes,
      bundle.checkpointInterval,
      errorMessage
    )) {
      return std::nullopt;
    }
  }
  const auto storeInitialHashes = [&]() {
    const auto& hashes = invocationState->controllerTimelinePrefixHashes;
    if (!hashes.empty()) cache.frameControllerTimelineHashes.emplace(0, hashes.front());
    if (hashes.size() > 1) cache.frameControllerTimelineHashes.emplace(1, hashes[1]);
  };
  storeInitialHashes();

  const long timelineMismatchFrame = FindControllerTimelineMismatchFrame(
    cache,
    invocationState->controllerTimelinePrefixHashes,
    targetFrame
  );
  if (timelineMismatchFrame >= 0) {
    cache.controllerHistoryDirty = true;
    cache.controllerHistoryDirtyFrame =
      cache.controllerHistoryDirtyFrame < 0
        ? timelineMismatchFrame
        : std::min<long>(cache.controllerHistoryDirtyFrame, timelineMismatchFrame);
  }
  if (!EnsureControllerStateFreshForTargetFrame(
        in_data,
        targetFrame,
        &cache,
        errorMessage
      )) {
    return std::nullopt;
  }

  const bool controllerHistoryAffectsTarget =
    cache.controllerHistoryDirty &&
    cache.controllerHistoryDirtyFrame >= 0 &&
    targetFrame >= cache.controllerHistoryDirtyFrame;
  const long dirtyStartFrame =
    controllerHistoryAffectsTarget ? cache.controllerHistoryDirtyFrame : -1;
  if (controllerHistoryAffectsTarget) {
    runtime_internal::AppendEffectRuntimeDiagnostic(
      in_data,
      "controller-history-replay",
      0,
      static_cast<PF_ParamIndex>(-1),
      targetFrame,
      "dirtyStartFrame=" + std::to_string(dirtyStartFrame)
    );
    InvalidateCachedHistoryFromFrame(
      &cache,
      static_cast<std::uint64_t>(renderCacheKey),
      dirtyStartFrame
    );
  }

  if (!cache.drawFn) {
    if (controllerHistoryAffectsTarget) {
      if (!source.has_value()) {
        source = ReadRuntimeSketchSource(bundle);
        if (!source.has_value()) {
          if (errorMessage) {
            *errorMessage = "No runtime sketch source found.";
          }
          return std::nullopt;
        }
      }

      ClearCachedBitmapFramePlansByKey(static_cast<std::uint64_t>(renderCacheKey));
      bitmap::gpu::ClearCache(static_cast<std::uint64_t>(renderCacheKey));
      ResetCachedSketchState(&cache);
      if (!InitializeCachedSketchState(
        &cache,
        in_data,
        output,
        *source,
        sourceIdentity,
        bundle.debugTracePath,
        bundle.controllerHash,
        bundle.softCodeCues,
        bundle.codeStartTime,
        NULL,
        bundle.pixelDensity,
        bundle.recentFrameBudgetBytes,
        bundle.checkpointInterval,
        errorMessage
      )) {
        return std::nullopt;
      }
    }

    if (controllerHistoryAffectsTarget) {
      cache.controllerHistoryDirty = false;
      cache.controllerHistoryDirtyFrame = -1;
    }

    storeInitialHashes();
    return cache.latestScene;
  }

  if (!controllerHistoryAffectsTarget && cache.history.Contains(targetFrame) &&
      CachedControllerTimelineMatchesTarget(cache, invocationState->controllerTimelinePrefixHashes, targetFrame)) {
    const auto recorded = cache.history.Read(targetFrame, errorMessage);
    return recorded ? std::optional<ScenePayload>(*recorded) : std::nullopt;
  }

  const long windowEnd = targetFrame;
  const bool canAdvanceFromCurrent = controllerHistoryAffectsTarget
    ? false
    : targetFrame > cache.lastFrame;

  if (!canAdvanceFromCurrent) {
    if (!source.has_value()) {
      source = ReadRuntimeSketchSource(bundle);
      if (!source.has_value()) {
        if (errorMessage) {
          *errorMessage = "No runtime sketch source found.";
        }
        return std::nullopt;
      }
    }

    FrameHistory preservedHistory = std::move(cache.history);
    std::unordered_map<long, std::uint64_t> preservedFrameTimelineHashes =
      cache.frameControllerTimelineHashes;

    ResetCachedSketchState(&cache);
    if (!InitializeCachedSketchState(
      &cache,
      in_data,
      output,
      *source,
      sourceIdentity,
      bundle.debugTracePath,
      bundle.controllerHash,
      bundle.softCodeCues,
      bundle.codeStartTime,
      NULL,
      bundle.pixelDensity,
      bundle.recentFrameBudgetBytes,
      bundle.checkpointInterval,
      errorMessage
    )) {
      return std::nullopt;
    }

    if (preservedHistory.Contains(1)) cache.history = std::move(preservedHistory);
    for (const auto& entry : preservedFrameTimelineHashes) {
      cache.frameControllerTimelineHashes[entry.first] = entry.second;
    }

  }

  storeInitialHashes();
  const long advanceStartFrame = cache.lastFrame;
  const auto advanceStarted = std::chrono::steady_clock::now();
  if (!AdvanceCachedSketchState(
    &cache,
    in_data,
    output,
    windowEnd,
    invocationState->controllerTimelinePrefixHashes,
    shouldCancel,
    errorMessage
  )) {
    return std::nullopt;
  }
  const double advanceMs = std::chrono::duration<double, std::milli>(
    std::chrono::steady_clock::now() - advanceStarted
  ).count();

  if (controllerHistoryAffectsTarget) {
    cache.controllerHistoryDirty = false;
    cache.controllerHistoryDirtyFrame = -1;
  }

  const double totalMs = std::chrono::duration<double, std::milli>(
    std::chrono::steady_clock::now() - executeStarted
  ).count();
  std::ostringstream timingDetail;
  timingDetail << std::fixed << std::setprecision(3)
    << "stage=evaluator cache=advance totalMs=" << totalMs
    << " advanceMs=" << advanceMs
    << " from=" << advanceStartFrame
    << " target=" << targetFrame
    << " frames=" << std::max<long>(0, targetFrame - advanceStartFrame)
    << " renderCache=" << renderCacheKey;
  runtime_internal::AppendEffectRuntimeDiagnostic(
    in_data,
    "render-timing",
    0,
    static_cast<PF_ParamIndex>(-1),
    targetFrame,
    timingDetail.str()
  );

  return cache.latestScene;
}

bool BuildBitmapFramePlanAtCurrentTime(
  PF_InData* in_data,
  std::uintptr_t invocationKey,
  std::uintptr_t renderCacheKey,
  PF_LayerDef* output,
  bitmap::BitmapFramePlan* outPlan,
  std::string* errorMessage,
  BitmapPlanningPhase phase
) {
  if (!output || !outPlan) {
    if (errorMessage) {
      *errorMessage = "Bitmap frame plan request is missing an output surface.";
    }
    return false;
  }

  const std::uintptr_t cacheKeyPtr = renderCacheKey;
  const std::uint64_t cacheKey = static_cast<std::uint64_t>(cacheKeyPtr);
  const auto runtimeState = ResolveEffectRuntimeState(cacheKeyPtr, true);
  if (!runtimeState) {
    if (errorMessage) {
      *errorMessage = "Could not resolve Effect-local runtime state for Bitmap planning.";
    }
    return false;
  }
  const auto invocationState = ResolveEffectRuntimeState(invocationKey, false);
  if (invocationState) {
    runtimeState->hasPixelGetter.store(
      invocationState->hasPixelGetter.load(std::memory_order_acquire),
      std::memory_order_release);
  }
  std::unique_lock<std::recursive_mutex> lock(runtimeState->mutex, std::defer_lock);
  const auto waitStarted = std::chrono::steady_clock::now();
  if (!LockBitmapRenderState(*runtimeState, &lock, errorMessage, phase)) return false;
  const double waitMs = std::chrono::duration<double, std::milli>(
    std::chrono::steady_clock::now() - waitStarted).count();
  if (waitMs >= 10.0) {
    runtime_internal::AppendEffectRuntimeDiagnostic(in_data, "getter-plan-wait", 0, -1, -1,
      "phase=pre-render waitMs=" + std::to_string(waitMs) + " result=acquired");
  }
  long targetFrame = 0;
  const auto scene = ExecuteSketchAtCurrentTime(
    in_data,
    invocationKey,
    renderCacheKey,
    output,
    &targetFrame,
    std::function<bool()>(),
    errorMessage
  );
  if (!scene.has_value()) {
    return false;
  }

  CachedSketchState& cache = runtimeState->sketch;
  if (!cache.valid) {
    if (errorMessage) {
      *errorMessage = "Missing cached sketch state for Bitmap planning.";
    }
    return false;
  }
  PF_LayerDef planSurface = *output;

  auto collectScenes = [&](long firstFrame, long lastFrame, std::vector<std::pair<long, ScenePayload>>* outScenes) -> bool {
    if (!outScenes || firstFrame > lastFrame) {
      return true;
    }
    outScenes->clear();
    outScenes->reserve(static_cast<std::size_t>(lastFrame - firstFrame + 1));
    for (long frame = firstFrame; frame <= lastFrame; ++frame) {
      const auto frameScene = cache.history.Read(frame, errorMessage);
      if (!frameScene) return false;
      outScenes->emplace_back(frame, *frameScene);
    }
    return true;
  };

  std::vector<std::pair<long, ScenePayload>> scenes;
  scenes.emplace_back(cache.drawFn ? targetFrame : 1L, *scene);
  bitmap::BitmapFramePlan targetOnlyPlan;
  if (!BuildBitmapFramePlanWithPlanCache(
        &planSurface,
        cacheKey,
        targetFrame,
        scenes,
        &targetOnlyPlan,
        errorMessage
      )) {
    return false;
  }

  const bool targetStartsIndependentSurface =
    !targetOnlyPlan.operations.empty() &&
    targetOnlyPlan.operations.front().drawPlan.surfaceStart == bitmap::BITMAP_SURFACE_CLEAR;
  if (targetStartsIndependentSurface) {
    targetOnlyPlan.logicalWidth = output->width;
    targetOnlyPlan.logicalHeight = output->height;
    targetOnlyPlan.checkpointInterval = cache.checkpointInterval;
    targetOnlyPlan.fallbackSurfaceStart = bitmap::BITMAP_SURFACE_CLEAR;
    targetOnlyPlan.fallbackSurfaceColor = PF_Pixel{0, 0, 0, 0};
    *outPlan = std::move(targetOnlyPlan);
    std::ostringstream planningDetail;
    planningDetail
      << "stage=planner mode=independent-surface"
      << " target=" << targetFrame
      << " ops=" << outPlan->operations.size()
      << " fallback=transparent"
      << " renderCache=" << renderCacheKey;
    runtime_internal::AppendEffectRuntimeDiagnostic(
      in_data,
      "render-timing",
      0,
      static_cast<PF_ParamIndex>(-1),
      targetFrame,
      planningDetail.str()
    );
    return true;
  }

  // Planning never depends on a mutable GPU cursor. AE may build several
  // plans concurrently and execute them in a different order, so a delta-only
  // plan can become invalid before Metal sees it. Start at the latest known
  // independent surface, or at the simulation origin when none exists.
  constexpr long firstFrame = 1;
  long fallbackStartFrame = firstFrame;
  const auto barrierAfterTarget = runtimeState->independentSurfaceFrames.upper_bound(targetFrame);
  if (barrierAfterTarget != runtimeState->independentSurfaceFrames.begin()) {
    const auto nearestBarrier = std::prev(barrierAfterTarget);
    if (*nearestBarrier >= firstFrame) {
      fallbackStartFrame = *nearestBarrier;
    }
  }
  if (!collectScenes(fallbackStartFrame, targetFrame, &scenes)) return false;

  const bool planOk = BuildBitmapFramePlanWithPlanCache(
    &planSurface,
    cacheKey,
    targetFrame,
    scenes,
    outPlan,
    errorMessage
  );
  if (planOk && outPlan) {
    const bool startsAtKnownBarrier =
      !outPlan->operations.empty() &&
      outPlan->operations.front().drawPlan.surfaceStart == bitmap::BITMAP_SURFACE_CLEAR;
    const char* planMode = startsAtKnownBarrier
      ? "self-contained-from-barrier"
      : "self-contained-history";
    outPlan->logicalWidth = output->width;
    outPlan->logicalHeight = output->height;
    outPlan->checkpointInterval = cache.checkpointInterval;
    outPlan->fallbackSurfaceStart = bitmap::BITMAP_SURFACE_CLEAR;
    outPlan->fallbackSurfaceColor = PF_Pixel{0, 0, 0, 0};
    std::ostringstream planningDetail;
    planningDetail
      << "stage=planner mode=" << planMode
      << " target=" << targetFrame
      << " ops=" << outPlan->operations.size()
      << " fallback=transparent"
      << " renderCache=" << renderCacheKey;
    runtime_internal::AppendEffectRuntimeDiagnostic(
      in_data,
      "render-timing",
      0,
      static_cast<PF_ParamIndex>(-1),
      targetFrame,
      planningDetail.str()
    );
  }
  return planOk;
}

bool BuildBitmapCpuFramePlanAtCurrentTime(
  PF_InData* in_data,
  std::uintptr_t invocationKey,
  std::uintptr_t renderCacheKey,
  PF_LayerDef* output,
  const std::function<bool()>& shouldCancel,
  bitmap::BitmapFramePlan* outPlan,
  std::string* errorMessage
) {
  if (!output || !outPlan) {
    if (errorMessage) {
      *errorMessage = "Bitmap CPU frame plan request is missing an output surface.";
    }
    return false;
  }
  auto cancelled = [&]() {
    return shouldCancel && shouldCancel();
  };
  if (cancelled()) {
    if (errorMessage) {
      *errorMessage = "render-cancelled";
    }
    return false;
  }

  const std::uint64_t cacheKey = static_cast<std::uint64_t>(renderCacheKey);
  const auto runtimeState = ResolveEffectRuntimeState(renderCacheKey, true);
  if (!runtimeState) {
    if (errorMessage) {
      *errorMessage = "Could not resolve Effect-local runtime state for CPU planning.";
    }
    return false;
  }
  const auto invocationState = ResolveEffectRuntimeState(invocationKey, false);
  if (invocationState) {
    runtimeState->hasPixelGetter.store(
      invocationState->hasPixelGetter.load(std::memory_order_acquire),
      std::memory_order_release);
  }
  std::unique_lock<std::recursive_mutex> lock(runtimeState->mutex, std::defer_lock);
  if (!LockBitmapRenderState(*runtimeState, &lock, errorMessage)) return false;
  long targetFrame = 0;
  const auto scene = ExecuteSketchAtCurrentTime(
    in_data,
    invocationKey,
    renderCacheKey,
    output,
    &targetFrame,
    shouldCancel,
    errorMessage
  );
  if (!scene.has_value() || cancelled()) {
    if (cancelled() && errorMessage) {
      *errorMessage = "render-cancelled";
    }
    return false;
  }

  CachedSketchState& cache = runtimeState->sketch;
  if (!cache.valid) {
    if (errorMessage) {
      *errorMessage = "Missing cached sketch state for bitmap CPU planning.";
    }
    return false;
  }

  PF_LayerDef planSurface = *output;
  std::vector<std::pair<long, ScenePayload>> scenes;
  scenes.emplace_back(cache.drawFn ? targetFrame : 1L, *scene);
  bitmap::BitmapFramePlan targetOnlyPlan;
  if (!BuildBitmapFramePlanWithPlanCache(
        &planSurface,
        cacheKey,
        targetFrame,
        scenes,
        &targetOnlyPlan,
        errorMessage
      )) {
    return false;
  }

  std::string planMode = "independent-surface";
  const bool targetStartsIndependentSurface =
    !targetOnlyPlan.operations.empty() &&
    targetOnlyPlan.operations.front().drawPlan.surfaceStart == bitmap::BITMAP_SURFACE_CLEAR;
  if (targetStartsIndependentSurface) {
    *outPlan = std::move(targetOnlyPlan);
  } else {
    planMode = "stateful-full-replay";
    long firstFrame = 1;
    const auto barrierEnd = runtimeState->independentSurfaceFrames.upper_bound(targetFrame);
    if (barrierEnd != runtimeState->independentSurfaceFrames.begin())
      firstFrame = *std::prev(barrierEnd);
    scenes.clear();
    scenes.reserve(static_cast<std::size_t>(std::max<long>(0, targetFrame - firstFrame + 1)));
    for (long frame = firstFrame; frame <= targetFrame; ++frame) {
      if (cancelled()) {
        if (errorMessage) {
          *errorMessage = "render-cancelled";
        }
        return false;
      }
      const auto frameScene = cache.history.Read(frame, errorMessage);
      if (!frameScene) return false;
      scenes.emplace_back(frame, *frameScene);
    }
    if (!BuildBitmapFramePlanWithPlanCache(
          &planSurface,
          cacheKey,
          targetFrame,
          scenes,
          outPlan,
          errorMessage
        )) {
      return false;
    }
  }

  outPlan->logicalWidth = output->width;
  outPlan->logicalHeight = output->height;
  outPlan->checkpointInterval = cache.checkpointInterval;
  outPlan->fallbackSurfaceStart = bitmap::BITMAP_SURFACE_CLEAR;
  outPlan->fallbackSurfaceColor = PF_Pixel{0, 0, 0, 0};

  std::ostringstream planningDetail;
  planningDetail
    << "stage=planner backend=cpu mode=" << planMode
    << " target=" << targetFrame
    << " ops=" << outPlan->operations.size()
    << " renderCache=" << renderCacheKey;
  runtime_internal::AppendEffectRuntimeDiagnostic(
    in_data,
    "render-timing",
    0,
    static_cast<PF_ParamIndex>(-1),
    targetFrame,
    planningDetail.str()
  );
  return true;
}

}  // namespace momentum
