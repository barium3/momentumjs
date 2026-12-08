#pragma once

#include <string>
#include <memory>
#include <vector>
#include "host/ae_sdk.h"
#include "controllers/types.h"

namespace momentum {
struct RuntimeImageAsset;
struct GetterPathPart {
  int index = 0;
  std::string matchName;
  std::string name;
  bool indexed = false;
  int32_t streamId = 0; // Optional ID of this indexed ancestor in its parent.
};
struct GetterBinding {
  long compId = 0;
  long streamId = 0; // Opaque signed int32 from AE, including zero.
  bool hasStreamId = false;
  long layerId = 0; // zero selects the entire comp
  long ownerCompId = 0;
  long ownerLayerId = 0;
  long relayLayerId = 0; // Stable, comp-local link to the full-frame pixel source.
  std::string compName;
  std::string layerName;
  std::string propertyPath;
  std::string type;
  std::vector<GetterPathPart> path;
  bool NeedsPixelRelay() const { return type == "pixels" && layerId > 0 && relayLayerId == 0; }
};
std::string GetterJsonString(const std::string& value);
bool ParseGetterBinding(const std::string& json, GetterBinding* binding);
bool SetGetterRelayLayerId(std::string* bindingJson, long relayId);
void RequestUnusedGetterRelayCleanup();
void ObserveGetterRelayReference();
void CleanupUnusedGetterRelaysOnIdle(SPBasicSuite*, AEGP_PluginID);
std::string GetterProjectRevision(PF_InData*);
// Resolve display names and the current picker path without evaluating a value.
bool ResolvePropertyGetterDisplay(PF_InData*, GetterBinding&);
bool FinalizeGetterBinding(PF_InData*, bool pixels, std::string* json, std::string* error);
void* GetterArbitraryRefcon();
PF_Err HandleGetterArbitraryCallbacks(PF_InData*, PF_OutData*, PF_ArbParamsExtra*);
PF_Err InitializeGetterBinding(PF_InData*, PF_OutData*, int getterSlot, bool pixels, const std::string& json);
PF_Err OpenGetterDropdown(PF_InData*, PF_OutData*, PF_ParamDef*[], int slot, int field);
PF_Err OpenGetterPicker(PF_InData*, PF_OutData*, PF_ParamDef*[], int slot);
std::shared_ptr<const RuntimeImageAsset> ReadGetterPixels(PF_InData*, const GetterSample&, std::string* fingerprint, std::string* error);
std::string GetterBindingLabel(PF_InData*, PF_ArbitraryH);
bool CheckoutGetterSample(PF_InData*, A_long time, const std::string& binding,
                          bool pixels, GetterSample*, std::string* error, const double* compSeconds = nullptr);
} // namespace momentum
