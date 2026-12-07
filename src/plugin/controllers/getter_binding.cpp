#include "controllers/getter_binding.h"
#include "controllers/schema.h"
#include "host/code/snapshot.h"
#include "host/effect/code_editor.h"
#include "host/effect/render.h"
#include "host/parameter_layout.h"
#include "scripting/runtime/core.h"
#include "scripting/runtime/internal.h"
#include <cstdio>
#include <charconv>
#include <set>
#include <map>
#include <atomic>
#include <chrono>
#include <optional>
#include <JavaScriptCore/JavaScript.h>
#include "host/effect/native_menu.h"
#include "host/effect/getter_preview_wheel.h"

namespace momentum {
namespace {
char refconTag;
std::atomic<bool> relayCleanupPending{false};
std::atomic<bool> hasSeenPixelRelay{false};
std::atomic<bool> legacyMigrationPending{false};
std::atomic<bool> inspectingGetterStreams{false};
// Idle-thread state. A project may deserialize the old ARB again during Undo;
// honor that edit until its project is closed or the user picks a source.
struct LegacyMigrationState {
  AEGP_ProjectH project = nullptr;
  AEGP_ItemH root = nullptr;
  std::basic_string<A_UTF16Char> projectPath;
  std::set<std::pair<int32_t,A_long>> migratedKeys;
};
LegacyMigrationState legacyState;

struct RelayCensus {
  AEGP_ProjectH project = nullptr;
  AEGP_ItemH root = nullptr;
  std::set<long> referenced;
  std::set<std::pair<long,long>> legacy;
};
RelayCensus previousCensus;

std::string ConsumeScriptText(const AEGP_MemorySuite1& memory, AEGP_MemHandle handle) {
  if (!handle) return {};
  std::string text;
  void* data = nullptr;
  const A_Err error = memory.AEGP_LockMemHandle(handle, &data);
  if (!error) {
    if (data) text = static_cast<const char*>(data);
    memory.AEGP_UnlockMemHandle(handle);
  }
  memory.AEGP_FreeMemHandle(handle);
  return text;
}
}
void* GetterArbitraryRefcon() { return &refconTag; }
PF_Err HandleGetterArbitraryCallbacks(PF_InData* input, PF_OutData* output, PF_ArbParamsExtra* extra) {
  if (!extra) return PF_Err_BAD_CALLBACK_PARAM;
  // Reuse the existing versioned UTF-8 container and hold interpolation. It
  // already handles flatten/unflatten, copy, comparison and handle ownership.
  PF_ArbParamsExtra copy = *extra;
  switch (copy.which_function) {
    case PF_Arbitrary_NEW_FUNC: copy.u.new_func_params.refconPV = CodeSnapshotArbitraryRefcon(); break;
    case PF_Arbitrary_COPY_FUNC: copy.u.copy_func_params.refconPV = CodeSnapshotArbitraryRefcon(); break;
    case PF_Arbitrary_DISPOSE_FUNC: copy.u.dispose_func_params.refconPV = CodeSnapshotArbitraryRefcon(); break;
    case PF_Arbitrary_PRINT_SIZE_FUNC: *copy.u.print_size_func_params.print_sizePLu = 1024; return PF_Err_NONE;
    case PF_Arbitrary_PRINT_FUNC: {
      const std::string label = GetterBindingLabel(input, copy.u.print_func_params.arbH);
      if (!copy.u.print_func_params.print_bufferPC || !copy.u.print_func_params.print_sizeLu) return PF_Err_BAD_CALLBACK_PARAM;
      std::snprintf(copy.u.print_func_params.print_bufferPC, copy.u.print_func_params.print_sizeLu, "%s", label.c_str());
      return PF_Err_NONE;
    }
    default: break;
  }
  const PF_Err err = HandleCodeSnapshotArbitraryCallbacks(input, output, &copy);
  if (!err && copy.which_function == PF_Arbitrary_UNFLATTEN_FUNC &&
      !inspectingGetterStreams.load(std::memory_order_acquire)) {
    CodeSnapshotValue stored;
    GetterBinding binding;
    if (ReadCodeSnapshotHandle(input, *copy.u.unflatten_func_params.arbPH, &stored) &&
        ParseGetterBinding(stored.sourceText, &binding)) {
      if (binding.relayLayerId) hasSeenPixelRelay.store(true, std::memory_order_release);
      if (binding.NeedsPixelRelay()) legacyMigrationPending.store(true, std::memory_order_release);
    }
  }
  return err;
}
std::string GetterBindingLabel(PF_InData* input, PF_ArbitraryH handle) {
  CodeSnapshotValue stored;
  GetterBinding binding;
  if (!ReadCodeSnapshotHandle(input, handle, &stored) || !ParseGetterBinding(stored.sourceText, &binding)) return "Invalid source";
  if (!binding.compId) return "Choose source...";
  std::string label = binding.compName + " / " + (binding.layerId ? binding.layerName : "Entire composition");
  if (!binding.propertyPath.empty()) label += " / " + binding.propertyPath;
  return label;
}

namespace {
PF_Err EnsurePixelRelay(SPBasicSuite* basic, AEGP_PluginID id,
    const GetterBinding& binding, long* relayId, std::string* message);

class GetterRelayReferences {
 public:
  GetterRelayReferences(SPBasicSuite* basic, AEGP_PluginID pluginId, bool findLegacy = false)
    : basic(basic), id(pluginId), findLegacy(findLegacy), projects(basic,kAEGPProjSuite,kAEGPProjSuiteVersion6),
      items(basic,kAEGPItemSuite,kAEGPItemSuiteVersion9), comps(basic,kAEGPCompSuite,kAEGPCompSuiteVersion11),
      layers(basic,kAEGPLayerSuite,kAEGPLayerSuiteVersion8), effects(basic,kAEGPEffectSuite,kAEGPEffectSuiteVersion4),
      streams(basic,kAEGPStreamSuite,kAEGPStreamSuiteVersion6), keys(basic,kAEGPKeyframeSuite,kAEGPKeyframeSuiteVersion5),
      handles(basic,kPFHandleSuite,kPFHandleSuiteVersion1) {}

  const std::set<std::pair<long,long>>& LegacySources() const { return legacySources; }

  AEGP_ProjectH Project() const { return currentProject; }
  AEGP_ItemH Root() const { return currentRoot; }

  bool Migrate() {
    if (candidates.empty()) return true;
    AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(basic,kAEGPUtilitySuite,kAEGPUtilitySuiteVersion6);
    if (utility->AEGP_StartUndoGroup("Update Momentum pixel sources")) return false;
    struct EndUndo {
      const AEGP_UtilitySuite6* utility;
      ~EndUndo() { utility->AEGP_EndUndoGroup(); }
    } undo{utility.get()};
    // Extending a composition can invalidate AEGP stream/effect references.
    // Between passes we retain only source IDs, stream IDs and the old values.
    for (const auto& candidate : candidates) {
      const auto& binding = candidate.second.binding;
      const auto source = std::make_pair(binding.compId, binding.layerId);
      if (relayIds.count(source)) continue;
      long relayId = 0;
      std::string detail;
      // A deleted source must not prevent unrelated keys from upgrading.
      if (EnsurePixelRelay(basic, id, binding, &relayId, &detail)) relayId = 0;
      relayIds.emplace(source, relayId);
    }
    writing = true;
    std::set<long> observed;
    const bool read = Read(observed);
    legacyState.migratedKeys.insert(updatedKeys.begin(), updatedKeys.end());
    return read && verified == candidates.size();
  }

  bool Read(std::set<long>& referenced) {
    AEGP_ProjectH project = nullptr;
    AEGP_ItemH item = nullptr;
    if (projects->AEGP_GetProjectByIndex(0,&project) || !project || items->AEGP_GetFirstProjItem(project,&item)) return false;
    AEGP_ItemH root = nullptr;
    if (projects->AEGP_GetProjectRootFolder(project, &root)) return false;
    currentProject = project;
    currentRoot = root;
    if (findLegacy && !writing) {
      AEGP_MemHandle name = nullptr;
      if (projects->AEGP_GetProjectPath(project, &name) || !name) return false;
      AEFX_SuiteScoper<AEGP_MemorySuite1> memory(basic,kAEGPMemorySuite,kAEGPMemorySuiteVersion1);
      void* data = nullptr;
      const auto lockError = memory->AEGP_LockMemHandle(name, &data);
      std::basic_string<A_UTF16Char> path;
      if (!lockError) {
        if (data) path = static_cast<const A_UTF16Char*>(data);
        memory->AEGP_UnlockMemHandle(name);
      }
      memory->AEGP_FreeMemHandle(name);
      if (lockError) return false;
      if (project != legacyState.project || root != legacyState.root || path != legacyState.projectPath)
        legacyState = {project, root, std::move(path), {}};
    }
    while (item) {
      AEGP_ItemType kind{};
      if (items->AEGP_GetItemType(item,&kind)) return false;
      if (kind == AEGP_ItemType_COMP) {
        AEGP_CompH comp = nullptr;
        A_long count = 0;
        if (comps->AEGP_GetCompFromItem(item,&comp) || layers->AEGP_GetCompNumLayers(comp,&count)) return false;
        for (A_long i = 0; i < count; ++i) {
          AEGP_LayerH layer = nullptr;
          A_long n = 0;
          if (layers->AEGP_GetCompLayerByIndex(comp,i,&layer) || effects->AEGP_GetLayerNumEffects(layer,&n)) return false;
          for (A_long j = 0; j < n; ++j) {
            AEGP_EffectRefH effect = nullptr;
            if (effects->AEGP_GetLayerEffectByIndex(id,layer,j,&effect)) return false;
            const bool ok = ReadEffect(effect,referenced);
            effects->AEGP_DisposeEffect(effect);
            if (!ok) return false; // An unreadable binding must protect its relay.
          }
        }
      }
      AEGP_ItemH next = nullptr;
      if (items->AEGP_GetNextProjItem(project,item,&next)) return false;
      item = next;
    }
    return true;
  }

 private:
  bool ReadEffect(AEGP_EffectRefH effect, std::set<long>& referenced) {
    AEGP_InstalledEffectKey key{};
    char name[AEGP_MAX_EFFECT_MATCH_NAME_SIZE]{};
    if (effects->AEGP_GetInstalledKeyFromLayerEffect(effect,&key) || effects->AEGP_GetEffectMatchName(key,name)) return false;
    if (std::string(name) != "Momentum") return true;
    for (int slot = 0; slot < kGetterSlotCount; ++slot) {
      AEGP_StreamRefH stream = nullptr;
      if (streams->AEGP_GetNewEffectStreamByIndex(id,effect,GetterParamIndex(slot),&stream)) return false;
      const bool ok = ReadStream(stream,referenced);
      streams->AEGP_DisposeStream(stream);
      if (!ok) return false;
    }
    return true;
  }

  bool ReadValue(AEGP_StreamRefH stream, A_long n, A_long index,
                 CodeSnapshotValue& stored, GetterBinding& binding) const {
    const A_Time zero{0,1};
    AEGP_StreamValue2 value{};
    const A_Err err = n ? keys->AEGP_GetNewKeyframeValue(id,stream,index,&value)
      : streams->AEGP_GetNewStreamValue(id,stream,AEGP_LTimeMode_LayerTime,&zero,TRUE,&value);
    if (err) return false;
    const bool valid = ReadCodeSnapshotHandleWithSuite(handles.get(),
      reinterpret_cast<PF_ArbitraryH>(value.val.arbH), &stored) && ParseGetterBinding(stored.sourceText, &binding);
    streams->AEGP_DisposeStreamValue(&value);
    return valid;
  }

  struct LegacyValue {
    A_long keyCount;
    A_Time time;
    GetterBinding binding;
    std::string json;
  };

  bool SetMigratedValue(AEGP_StreamRefH stream, A_long keyCount, A_long index,
                        const LegacyValue& original, CodeSnapshotValue& stored) const {
    const auto& binding = original.binding;
    const auto relay = relayIds.find({binding.compId, binding.layerId});
    if (relay == relayIds.end() || !relay->second || !SetGetterRelayLayerId(&stored.sourceText, relay->second)) return false;
    PF_ArbitraryH handle = nullptr;
    if (AllocateCodeSnapshotHandleWithSuite(handles.get(), stored, &handle)) return false;
    AEGP_StreamValue2 value{};
    value.streamH = stream;
    value.val.arbH = handle;
    // Keep the existing key time, interpolation and labels.
    const A_Err err = keyCount ? keys->AEGP_SetKeyframeValue(stream, index, &value)
      : streams->AEGP_SetStreamValue(id, stream, &value);
    handles->host_dispose_handle(handle);
    CodeSnapshotValue check;
    GetterBinding decoded;
    return !err && ReadValue(stream, keyCount, index, check, decoded) && check.sourceText == stored.sourceText;
  }

  bool ReadStream(AEGP_StreamRefH stream, std::set<long>& referenced) {
    A_long n = 0;
    if (keys->AEGP_GetStreamNumKFs(stream,&n) || n < 0) return false;
    for (A_long i = 0; i < std::max<A_long>(n,1); ++i) {
      CodeSnapshotValue stored;
      GetterBinding binding;
      if (!ReadValue(stream, n, i, stored, binding)) return false;
      if (binding.relayLayerId) referenced.insert(binding.relayLayerId);
      if (!binding.NeedsPixelRelay()) continue;
      legacySources.emplace(binding.compId, binding.layerId);
      if (!findLegacy) continue;
      int32_t streamId = 0;
      if (streams->AEGP_GetUniqueStreamID(stream, &streamId)) return false;
      const auto key = std::make_pair(streamId, i);
      if (legacyState.migratedKeys.count(key)) continue;
      A_Time time{0,1};
      if (n && keys->AEGP_GetKeyframeTime(stream,i,AEGP_LTimeMode_LayerTime,&time)) return false;
      if (!writing) {
        candidates.emplace(key, LegacyValue{n,time,std::move(binding),std::move(stored.sourceText)});
        continue;
      }
      const auto old = candidates.find(key);
      if (old == candidates.end() || old->second.keyCount != n || old->second.time.value != time.value ||
          old->second.time.scale != time.scale || old->second.json != stored.sourceText) continue;
      if (!SetMigratedValue(stream, n, i, old->second, stored)) continue;
      updatedKeys.insert(key);
      ++verified;
    }
    return true;
  }

  SPBasicSuite* basic;
  AEGP_PluginID id;
  bool findLegacy;
  AEGP_ProjectH currentProject = nullptr;
  AEGP_ItemH currentRoot = nullptr;
  bool writing = false;
  std::size_t verified = 0;
  std::map<std::pair<int32_t,A_long>, LegacyValue> candidates;
  std::map<std::pair<long,long>, long> relayIds;
  std::set<std::pair<int32_t,A_long>> updatedKeys;
  std::set<std::pair<long,long>> legacySources;
  AEFX_SuiteScoper<AEGP_ProjSuite6> projects;
  AEFX_SuiteScoper<AEGP_ItemSuite9> items;
  AEFX_SuiteScoper<AEGP_CompSuite11> comps;
  AEFX_SuiteScoper<AEGP_LayerSuite8> layers;
  AEFX_SuiteScoper<AEGP_EffectSuite4> effects;
  AEFX_SuiteScoper<AEGP_StreamSuite6> streams;
  AEFX_SuiteScoper<AEGP_KeyframeSuite5> keys;
  AEFX_SuiteScoper<PF_HandleSuite1> handles;
};

void CleanupPixelRelays(SPBasicSuite* basic, AEGP_PluginID pluginId, bool migrate = false, bool revisionCheck = false) {
  try {
    if (inspectingGetterStreams.exchange(true, std::memory_order_acq_rel)) return;
    struct Inspection {
      ~Inspection() { inspectingGetterStreams.store(false, std::memory_order_release); }
    } inspection;
    std::set<long> referenced;
    GetterRelayReferences scan(basic, pluginId, migrate);
    if (!scan.Read(referenced)) return;
    auto legacy = scan.LegacySources();
    if (migrate) {
      if (!scan.Migrate()) return; // A partial scan/write must never authorize removal.
      referenced.clear();
      GetterRelayReferences updated(basic,pluginId);
      if (!updated.Read(referenced)) return;
      legacy = updated.LegacySources();
    }
    // Undoing a cleanup may restore a guide without restoring its former owner.
    // The next project revision alone must not remove that guide again.
    if (revisionCheck && previousCensus.project == scan.Project() &&
        previousCensus.root == scan.Root() && previousCensus.referenced == referenced &&
        previousCensus.legacy == legacy) return;
    static const char* cleanup =
#include "controllers/getter_relay_cleanup.jsx.inc"
      ;
    std::string script = "(" + std::string(cleanup) + ")([";
    for (const auto id : referenced) script += std::to_string(id) + ",";
    if (!referenced.empty()) script.pop_back();
    script += "],[";
    for (const auto& source : legacy) {
      script += "[" + std::to_string(source.first) + "," + std::to_string(source.second) + "],";
    }
    if (!legacy.empty()) script.pop_back();
    script += "])";
    AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(basic,kAEGPUtilitySuite,kAEGPUtilitySuiteVersion6);
    AEFX_SuiteScoper<AEGP_MemorySuite1> memory(basic,kAEGPMemorySuite,kAEGPMemorySuiteVersion1);
    AEGP_MemHandle result=nullptr, failure=nullptr;
    const auto err = utility->AEGP_ExecuteScript(pluginId,script.c_str(),FALSE,&result,&failure);
    const auto removed = ConsumeScriptText(*memory.get(),result);
    const auto message = ConsumeScriptText(*memory.get(),failure);
    if (!err && message.empty() && !removed.empty()) {
      hasSeenPixelRelay.store(!referenced.empty() || !legacy.empty(), std::memory_order_release);
      previousCensus = {scan.Project(),scan.Root(),std::move(referenced),std::move(legacy)};
    }
  } catch (...) {
    // Cleanup is conservative on host teardown or unsupported project streams.
  }
}

PF_Err EnsurePixelRelay(SPBasicSuite* basic, AEGP_PluginID id,
    const GetterBinding& binding, long* relayId, std::string* message) {
  static const char* scriptSource =
#include "controllers/getter_relay.jsx.inc"
    ;
  const std::string script = "(" + std::string(scriptSource) + ")(" +
    std::to_string(binding.compId) + "," + std::to_string(binding.layerId) + ")";
  AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(basic,kAEGPUtilitySuite,kAEGPUtilitySuiteVersion6);
  AEFX_SuiteScoper<AEGP_MemorySuite1> memory(basic,kAEGPMemorySuite,kAEGPMemorySuiteVersion1);
  AEGP_MemHandle result = nullptr, failure = nullptr;
  const auto err = utility->AEGP_ExecuteScript(id,script.c_str(),FALSE,&result,&failure);
  const auto value = ConsumeScriptText(*memory.get(),result);
  *message = ConsumeScriptText(*memory.get(),failure);
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), *relayId);
  if (err || parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || *relayId <= 0) {
    if (message->empty()) *message = "After Effects could not prepare the selected pixel source.";
    return err ? static_cast<PF_Err>(err) : PF_Err_INTERNAL_STRUCT_DAMAGED;
  }
  hasSeenPixelRelay.store(true, std::memory_order_release);
  return PF_Err_NONE;
}

PF_Err PersistGetterBinding(
  PF_InData* input,
  AEGP_PluginID pluginId,
  PF_ParamIndex paramIndex,
  const std::string& json,
  PF_ParamDef* editedProperty
) {
  CodeSnapshotValue snapshot;
  snapshot.sourceText = json;
  PF_ArbitraryH handle = nullptr;
  PF_Err allocationError = AllocateCodeSnapshotHandle(input, snapshot, &handle);
  if (allocationError != PF_Err_NONE || !handle) {
    return allocationError != PF_Err_NONE ? allocationError : PF_Err_OUT_OF_MEMORY;
  }

  AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> interfaceSuite(
    input, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
  AEFX_SuiteScoper<AEGP_EffectSuite4> effectSuite(
    input, kAEGPEffectSuite, kAEGPEffectSuiteVersion4, nullptr);
  AEFX_SuiteScoper<AEGP_StreamSuite6> streamSuite(
    input, kAEGPStreamSuite, kAEGPStreamSuiteVersion6, nullptr);
  AEFX_SuiteScoper<AEGP_KeyframeSuite5> keyframeSuite(
    input, kAEGPKeyframeSuite, kAEGPKeyframeSuiteVersion5, nullptr);
  AEGP_EffectRefH effect = nullptr;
  AEGP_StreamRefH stream = nullptr;
  A_long keyframes = 0;
  A_Err error = interfaceSuite->AEGP_GetNewEffectForEffect(
    pluginId, input->effect_ref, &effect);
  if (!error && effect) {
    error = streamSuite->AEGP_GetNewEffectStreamByIndex(
      pluginId, effect, paramIndex, &stream);
  }
  if (!error && stream) {
    error = keyframeSuite->AEGP_GetStreamNumKFs(stream, &keyframes);
  }
  if (!error && editedProperty) {
    // Return the new ARB through the actual ECW event. AE commits this edit
    // at the current keyframe and updates the panel when the event returns.
    error = SetEventParamFromSnapshot(input, editedProperty, handle);
  } else if (!error) {
    AEGP_StreamValue2 value{};
    value.streamH = stream;
    value.val.arbH = handle;
    if (keyframes > 0) {
      const A_Time time{input->current_time, input->time_scale};
      AEGP_KeyframeIndex keyIndex = 0;
      error = keyframeSuite->AEGP_InsertKeyframe(
        stream, AEGP_LTimeMode_LayerTime, &time, &keyIndex);
      if (!error) error = keyframeSuite->AEGP_SetKeyframeValue(stream, keyIndex, &value);
    } else {
      error = streamSuite->AEGP_SetStreamValue(pluginId, stream, &value);
    }
  }
  if (!error && IsGetterParamIndex(paramIndex)) {
    GetterBinding binding;
    AEGP_StreamRefH nativeStream = nullptr;
    A_Err nativeError = streamSuite->AEGP_GetNewEffectStreamByIndex(
      pluginId, effect, NativeGetterParamIndex(GetterSlotFromParamIndex(paramIndex)), &nativeStream);
    if (!nativeError && nativeStream) {
      AEGP_StreamValue2 nativeValue{};
      nativeValue.streamH = nativeStream;
      if (!keyframes && ParseGetterBinding(json,&binding) && binding.type == "pixels" &&
          binding.compId == binding.ownerCompId && binding.layerId != binding.ownerLayerId)
        nativeValue.val.layer_id = static_cast<AEGP_LayerIDVal>(binding.layerId);
      // A normal property edit has no native pixel layer. Avoid creating
      // a second, unrelated host edit while returning the changed ARB.
      bool writeNativeLayer = true;
      if (editedProperty) {
        const A_Time time{input->current_time, input->time_scale};
        AEGP_StreamValue2 previous{};
        if (!streamSuite->AEGP_GetNewStreamValue(pluginId, nativeStream,
              AEGP_LTimeMode_LayerTime, &time, TRUE, &previous)) {
          writeNativeLayer = previous.val.layer_id != nativeValue.val.layer_id;
          streamSuite->AEGP_DisposeStreamValue(&previous);
        }
      }
      if (writeNativeLayer)
        nativeError = streamSuite->AEGP_SetStreamValue(pluginId,nativeStream,&nativeValue);
      streamSuite->AEGP_DisposeStream(nativeStream);
    }
    // If the optional dependency cannot be bound, the original route remains
    // available. At render time we verify identity before using this stream.
    if (nativeError) runtime_internal::AppendEffectUiDiagnostic(input,"getter-native-bind-failed",
      "err=" + std::to_string(nativeError));
  }
  if (!error && !editedProperty) {
    const A_Time time{input->current_time, input->time_scale};
    AEGP_StreamValue2 readback{};
    error = streamSuite->AEGP_GetNewStreamValue(
      pluginId, stream, AEGP_LTimeMode_LayerTime, &time, FALSE, &readback);
    if (!error) {
      CodeSnapshotValue stored;
      const bool matched = ReadCodeSnapshotHandle(
        input, reinterpret_cast<PF_ArbitraryH>(readback.val.arbH), &stored) &&
        stored.sourceText == json;
      const A_Err disposeError = streamSuite->AEGP_DisposeStreamValue(&readback);
      error = !matched ? A_Err_GENERIC : disposeError;
    }
  }
  runtime_internal::AppendEffectUiDiagnostic(
    input,
    error ? "getter-bind-failed" : editedProperty ? "getter-bind-event-edit" : "getter-bind-verified",
    "param=" + std::to_string(static_cast<long>(paramIndex)) +
      " bytes=" + std::to_string(json.size()) +
      " keyframes=" + std::to_string(static_cast<long>(keyframes)) +
      " err=" + std::to_string(static_cast<long>(error))
  );
  if (stream) (void)streamSuite->AEGP_DisposeStream(stream);
  if (effect) (void)effectSuite->AEGP_DisposeEffect(effect);
  { PF_InData* in_data = input; PF_DISPOSE_HANDLE(handle); }
  return static_cast<PF_Err>(error);
}
}  // namespace

void RequestUnusedGetterRelayCleanup() {
  if (hasSeenPixelRelay.load(std::memory_order_acquire))
    relayCleanupPending.store(true, std::memory_order_release);
}

void ObserveGetterRelayReference() {
  if (!hasSeenPixelRelay.load(std::memory_order_relaxed))
    hasSeenPixelRelay.store(true, std::memory_order_release);
}

namespace {
bool GetterHostIsRendering(SPBasicSuite* basic) {
  AEFX_SuiteScoper<AEGP_RenderQueueSuite1> queue(basic,kAEGPRenderQueueSuite,kAEGPRenderQueueSuiteVersion1);
  AEGP_RenderQueueState state{};
  if (queue->AEGP_GetRenderQueueState(&state) || state != AEGP_RenderQueueState_STOPPED) return true;
  AEFX_SuiteScoper<AEGP_ItemSuite9> items(basic,kAEGPItemSuite,kAEGPItemSuiteVersion9);
  AEGP_ItemH active = nullptr;
  AEGP_ItemViewP view = nullptr;
  if (items->AEGP_GetActiveItem(&active) || !active || items->AEGP_GetItemMRUView(active,&view) || !view) return false;
  AEFX_SuiteScoper<AEGP_ItemViewSuite1> views(basic,kAEGPItemViewSuite,kAEGPItemViewSuiteVersion1);
  A_Boolean playing = FALSE;
  A_Time time{};
  return !views->AEGP_GetItemViewPlaybackTime(view, &playing, &time) && playing;
}

std::optional<long> ReadGetterProjectEditRevision(SPBasicSuite* basic, AEGP_PluginID id) {
  AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(basic,kAEGPUtilitySuite,kAEGPUtilitySuiteVersion6);
  AEFX_SuiteScoper<AEGP_MemorySuite1> memory(basic,kAEGPMemorySuite,kAEGPMemorySuiteVersion1);
  AEGP_MemHandle result = nullptr, failure = nullptr;
  const auto err = utility->AEGP_ExecuteScript(id,
    "app.project && !app.isRenderEngine ? String(app.project.revision) : ''",FALSE,&result,&failure);
  const auto text = ConsumeScriptText(*memory.get(),result);
  const auto message = ConsumeScriptText(*memory.get(),failure);
  long revision = 0;
  const auto parsed = std::from_chars(text.data(), text.data()+text.size(), revision);
  if (err || !message.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data()+text.size()) return std::nullopt;
  return revision;
}
}

void CleanupUnusedGetterRelaysOnIdle(SPBasicSuite* basic, AEGP_PluginID pluginId) {
  if (!basic || !pluginId) return;
  static std::chrono::steady_clock::time_point nextPoll;
  static std::optional<long> observedRevision, checkedRevision;
  const bool pendingMigration = legacyMigrationPending.load(std::memory_order_acquire);
  if (!pendingMigration && !hasSeenPixelRelay.load(std::memory_order_acquire)) {
    observedRevision.reset();
    checkedRevision.reset();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now < nextPoll) return;
  nextPoll = now + std::chrono::seconds(1);
  if (GetterHostIsRendering(basic)) return;
  const bool migrate = legacyMigrationPending.exchange(false, std::memory_order_acq_rel);
  const auto revision = ReadGetterProjectEditRevision(basic,pluginId);
  if (!migrate && revision) {
    // Wait for two equal samples so a continuous edit does not repeatedly
    // traverse project streams. Moving the playhead does not change revision.
    if (revision != observedRevision) { observedRevision = revision; return; }
    if (revision == checkedRevision) return;
  }
  const bool pending = relayCleanupPending.exchange(false, std::memory_order_acq_rel);
  if (migrate || pending || revision) {
    checkedRevision = revision;
    CleanupPixelRelays(basic, pluginId, migrate, !migrate);
  }
}

namespace {
// Embed only parsed selection fields. ExtendScript may run before a CEP panel
// has loaded its JSON library.
std::string PickerSelection(const GetterBinding& binding) {
  if (!binding.compId) return "null";
  return "{compId:" + std::to_string(binding.compId) +
    ",layerId:" + std::to_string(binding.layerId) +
    ",type:" + GetterJsonString(binding.type) + "}";
}

PF_Err CommitGetterSelection(PF_InData* input, PF_OutData* output,
  AEGP_PluginID pluginId, int getterSlot, bool pixels,
  std::string json, PF_ParamDef* editedProperty = nullptr) {
  GetterBinding parsed;
  if (!ParseGetterBinding(json, &parsed)) return PF_Err_BAD_CALLBACK_PARAM;
  std::string failureMessage;
  if (!json.empty() && !FinalizeGetterBinding(input, pixels, &json, &failureMessage)) {
    std::snprintf(output->return_msg, sizeof(output->return_msg), "%s", failureMessage.c_str());
    output->out_flags |= PF_OutFlag_DISPLAY_ERROR_MESSAGE;
    return PF_Err_BAD_CALLBACK_PARAM;
  }
  AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(input,kAEGPUtilitySuite,kAEGPUtilitySuiteVersion6,nullptr);
  PF_Err error = static_cast<PF_Err>(utility->AEGP_StartUndoGroup("Bind Momentum source"));
  if (error) return error;
  if (pixels && parsed.type == "pixels" && parsed.layerId) {
    long relayId = 0;
    error = EnsurePixelRelay(input->pica_basicP, pluginId, parsed, &relayId, &failureMessage);
    if (!error && !SetGetterRelayLayerId(&json, relayId)) error = PF_Err_BAD_CALLBACK_PARAM;
  }
  if (!error) error = PersistGetterBinding(input, pluginId, GetterParamIndex(getterSlot), json, editedProperty);
  if (pixels) CleanupPixelRelays(input->pica_basicP, pluginId);
  else if (!error) RequestUnusedGetterRelayCleanup(); // A previous pixel getter can become a property getter.
  const auto endError = utility->AEGP_EndUndoGroup();
  if (!error) error = static_cast<PF_Err>(endError);
  if (error != PF_Err_NONE) {
    std::snprintf(output->return_msg, sizeof(output->return_msg),
      "After Effects could not bind the source (%ld). %s", static_cast<long>(error), failureMessage.c_str());
    output->out_flags |= PF_OutFlag_DISPLAY_ERROR_MESSAGE;
    return error;
  }
  // A custom ECW change does not reliably emit PF_Cmd_USER_CHANGED_PARAM.
  // Invalidate here so the persistent sketch/controller timeline cannot reuse
  // the unbound getter sample after the source has changed.
  const std::uint64_t liveEffectSessionId =
    runtime_internal::ResolveLiveEffectSessionId(input);
  const std::uint64_t interactionGeneration =
    RegisterControllerInteractionChange(liveEffectSessionId);
  InvalidateEffectPersistentRenderCaches(
    liveEffectSessionId,
    "getter-source-changed"
  );
  runtime_internal::AppendEffectRuntimeDiagnostic(
    input,
    "getter-source-changed",
    0,
    GetterParamIndex(getterSlot),
    -1,
    "interactionGeneration=" + std::to_string(interactionGeneration)
  );
  output->out_flags |= PF_OutFlag_REFRESH_UI | PF_OutFlag_FORCE_RERENDER;
  return PF_Err_NONE;
}
} // namespace

PF_Err InitializeGetterBinding(PF_InData* input, PF_OutData* output,
  int getterSlot, bool pixels, const std::string& json) {
  if (json.empty()) return PF_Err_NONE;
  AEGP_PluginID pluginId = 0;
  if (AcquireAegpPluginId(input, &pluginId)) return PF_Err_INTERNAL_STRUCT_DAMAGED;
  return CommitGetterSelection(input, output, pluginId, getterSlot, pixels, json);
}

PF_Err OpenGetterPicker(PF_InData* input, PF_OutData* output, PF_ParamDef* params[], int slot) {
  // Host UI refreshes during a modal must not open a second source window.
  static thread_local bool pickerOpen = false;
  if (pickerOpen) return PF_Err_NONE;
  struct PickerGuard { bool& open; explicit PickerGuard(bool& value):open(value){open=true;} ~PickerGuard(){open=false;} } guard(pickerOpen);
  if (!input || !output || !params || slot < 0 || slot >= kControllerSlotCount) return PF_Err_BAD_CALLBACK_PARAM;
  AEGP_PluginID pluginId = 0;
  if (AcquireAegpPluginId(input, &pluginId)) return PF_Err_INTERNAL_STRUCT_DAMAGED;
  AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(input, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6, nullptr);
  AEFX_SuiteScoper<AEGP_MemorySuite1> memory(input, kAEGPMemorySuite, kAEGPMemorySuiteVersion1, nullptr);
  CodeSnapshotValue previous;
  const RuntimeSketchBundle bundle = ReadEffectRuntimeSketchBundle(input, params);
  const int getterSlot = GetterStreamSlotForControllerSlot(bundle, slot);
  if (getterSlot < 0) return PF_Err_BAD_CALLBACK_PARAM;
  PF_ParamDef* param = params[GetterParamIndex(getterSlot)];
  if (!param || !ReadCodeSnapshotHandle(input, param->u.arb_d.value, &previous)) return PF_Err_BAD_CALLBACK_PARAM;
  GetterBinding display;
  std::string selectors = "[]";
  if (ParseGetterBinding(previous.sourceText, &display) && !display.path.empty() &&
      ResolvePropertyGetterDisplay(input, display)) {
    selectors = "[";
    for (const auto& part : display.path) {
      if (selectors.size() > 1) selectors += ",";
      selectors += part.indexed ? std::to_string(part.index) : GetterJsonString(part.matchName);
    }
    selectors += "]";
  }
  const char* picker =
#include "getter_picker.jsx.inc"
  ;
  const std::string wheelPath =
    runtime_internal::GetRuntimeDirectoryPath() + "/getter_preview_wheel.txt";
  std::string script = "(" + std::string(picker) + ")(" +
    PickerSelection(display) +
    "," + GetterJsonString(wheelPath) + "," + selectors + ")";
  AEGP_MemHandle result = nullptr, failure = nullptr;
  StartGetterPreviewWheelBridge(wheelPath);
  A_Err err = utility->AEGP_ExecuteScript(pluginId, script.c_str(), FALSE, &result, &failure);
  {
    const GetterPreviewWheelStats wheelStats = StopGetterPreviewWheelBridge();
    runtime_internal::AppendEffectUiDiagnostic(input, "getter-preview-wheel",
      "seen=" + std::to_string(wheelStats.seen) +
      " applied=" + std::to_string(wheelStats.applied) +
      " last=" + std::to_string(wheelStats.lastX) + "," +
        std::to_string(wheelStats.lastY) +
      " size=" + std::to_string(wheelStats.width) + "x" +
        std::to_string(wheelStats.height));
  }
  std::string json = ConsumeScriptText(*memory.get(), result);
  const std::string failureMessage = ConsumeScriptText(*memory.get(), failure);
  if (!failureMessage.empty())
    runtime_internal::AppendEffectUiDiagnostic(input, "getter-picker-script-failed", failureMessage);
  if (err) return static_cast<PF_Err>(err);
  if (json == "cancel" || json.empty()) return PF_Err_NONE;
  if (json == "clear") json.clear();
  return CommitGetterSelection(input, output, pluginId, getterSlot, false, json, param);
}

PF_Err OpenGetterDropdown(PF_InData* input, PF_OutData* output,
  PF_ParamDef* params[], int slot, int field) {
  if (!input || !output || !params || field < 0 || field > 1) return PF_Err_BAD_CALLBACK_PARAM;
  const auto bundle = ReadEffectRuntimeSketchBundle(input, params);
  const int sourceSlot = GetterStreamSlotForControllerSlot(bundle, slot);
  if (sourceSlot < 0 || !params[GetterParamIndex(sourceSlot)]) return PF_Err_BAD_CALLBACK_PARAM;
  CodeSnapshotValue previous;
  if (!ReadCodeSnapshotHandle(input, params[GetterParamIndex(sourceSlot)]->u.arb_d.value, &previous))
    return PF_Err_BAD_CALLBACK_PARAM;
  AEGP_PluginID pluginId = 0;
  if (AcquireAegpPluginId(input, &pluginId)) return PF_Err_INTERNAL_STRUCT_DAMAGED;
  AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> interface(input, kAEGPPFInterfaceSuite, kAEGPPFInterfaceSuiteVersion1, nullptr);
  AEFX_SuiteScoper<AEGP_LayerSuite8> layers(input, kAEGPLayerSuite, kAEGPLayerSuiteVersion8, nullptr);
  AEFX_SuiteScoper<AEGP_CompSuite11> comps(input, kAEGPCompSuite, kAEGPCompSuiteVersion11, nullptr);
  AEFX_SuiteScoper<AEGP_ItemSuite9> items(input, kAEGPItemSuite, kAEGPItemSuiteVersion9, nullptr);
  AEFX_SuiteScoper<AEGP_UtilitySuite6> utility(input, kAEGPUtilitySuite, kAEGPUtilitySuiteVersion6, nullptr);
  AEFX_SuiteScoper<AEGP_MemorySuite1> memory(input, kAEGPMemorySuite, kAEGPMemorySuiteVersion1, nullptr);
  AEGP_LayerH owner = nullptr; AEGP_CompH comp = nullptr; AEGP_ItemH item = nullptr;
  A_long compId = 0; AEGP_LayerIDVal layerId = 0;
  A_Err err = interface->AEGP_GetEffectLayer(input->effect_ref, &owner);
  if (!err) err = layers->AEGP_GetLayerParentComp(owner, &comp);
  if (!err) err = comps->AEGP_GetItemFromComp(comp, &item);
  if (!err) err = items->AEGP_GetItemID(item, &compId);
  if (!err) err = layers->AEGP_GetLayerID(owner, &layerId);
  if (err) return static_cast<PF_Err>(err);
  GetterBinding selection;
  ParseGetterBinding(previous.sourceText, &selection);
  const char* menuScript =
#include "getter_menu.jsx.inc"
  ;
  const std::string script = "(" + std::string(menuScript) + ")(" +
    std::to_string(field) + "," +
    PickerSelection(selection) + "," + std::to_string(compId) + "," +
    std::to_string(layerId) + ")";
  AEGP_MemHandle result = nullptr, failure = nullptr;
  err = utility->AEGP_ExecuteScript(pluginId, script.c_str(), FALSE, &result, &failure);
  std::string json = ConsumeScriptText(*memory.get(), result);
  const std::string failureMessage = ConsumeScriptText(*memory.get(), failure);
  if (!failureMessage.empty())
    runtime_internal::AppendEffectUiDiagnostic(input, "getter-dropdown-script-failed", failureMessage);
  if (err) return static_cast<PF_Err>(err);
  JSGlobalContextRef context = JSGlobalContextCreate(nullptr);
  JSStringRef source = JSStringCreateWithUTF8CString(json.c_str());
  JSValueRef root = JSValueMakeFromJSONString(context, source);
  JSStringRelease(source);
  std::vector<NativeMenuItem> choices;
  std::vector<std::string> bindings;
  auto fieldValue = [&](JSObjectRef object, const char* name) {
    JSStringRef key = JSStringCreateWithUTF8CString(name);
    JSValueRef value = JSObjectGetProperty(context, object, key, nullptr);
    JSStringRelease(key); return value;
  };
  auto text = [&](JSValueRef value) {
    JSStringRef str = JSValueToStringCopy(context, value, nullptr);
    std::string valueText(JSStringGetMaximumUTF8CStringSize(str), '\0');
    size_t size = JSStringGetUTF8CString(str, valueText.data(), valueText.size());
    JSStringRelease(str); valueText.resize(size ? size - 1 : 0); return valueText;
  };
  if (root && JSValueIsArray(context, root)) {
    JSObjectRef array = JSValueToObject(context, root, nullptr);
    const int count = static_cast<int>(JSValueToNumber(context, fieldValue(array, "length"), nullptr));
    for (int i = 0; i < count; ++i) {
      JSValueRef value = JSObjectGetPropertyAtIndex(context, array, i, nullptr);
      if (!JSValueIsObject(context, value)) continue;
      JSObjectRef object = JSValueToObject(context, value, nullptr);
      choices.push_back({text(fieldValue(object, "label")),
        JSValueToBoolean(context, fieldValue(object, "enabled")),
        JSValueToBoolean(context, fieldValue(object, "selected"))});
      bindings.push_back(text(fieldValue(object, "binding")));
    }
  }
  const bool validResult = root && JSValueIsArray(context, root);
  JSGlobalContextRelease(context);
  if (!validResult) {
    runtime_internal::AppendEffectUiDiagnostic(input, "getter-dropdown-invalid-result", json);
    std::snprintf(output->return_msg, sizeof(output->return_msg),
      "Could not read source choices from After Effects. See the Momentum runtime log.");
    output->out_flags |= PF_OutFlag_DISPLAY_ERROR_MESSAGE;
    return PF_Err_BAD_CALLBACK_PARAM;
  }
  runtime_internal::AppendEffectUiDiagnostic(input, "getter-dropdown-open",
    "slot=" + std::to_string(slot) + " field=" + std::to_string(field) +
      " choices=" + std::to_string(choices.size()));
  if (choices.empty()) return PF_Err_NONE;
  const int chosen = ShowNativeMenu(choices);
  if (chosen < 0 || static_cast<size_t>(chosen) >= bindings.size() || !choices[chosen].enabled)
    return PF_Err_NONE;
  if (choices[chosen].selected) {
    GetterBinding binding;
    if (field != 1 || !ParseGetterBinding(previous.sourceText, &binding) || !binding.NeedsPixelRelay())
      return PF_Err_NONE;
  }
  return CommitGetterSelection(input, output, pluginId, sourceSlot, true, bindings[chosen]);
}

} // namespace momentum
