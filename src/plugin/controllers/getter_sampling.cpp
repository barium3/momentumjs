#include "controllers/getter_binding.h"
#include "controllers/getter_native.h"
#include "controllers/getter_pixels.h"
#include "host/effect/code_editor.h"
#include "scene/types.h"
#include "scripting/runtime/internal.h"
#include <algorithm>
#include <chrono>
#include <JavaScriptCore/JavaScript.h>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <mutex>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace momentum {
namespace {
void Check(A_Err error) {
  if (error == PF_Interrupt_CANCEL) throw std::runtime_error("render-cancelled");
  if (error) throw std::runtime_error("AE source read failed (" + std::to_string(error) + ").");
}
struct Host {
  PF_InData* input;
  AEGP_PluginID id = 0;
  AEFX_SuiteScoper<AEGP_ProjSuite6> project;
  AEFX_SuiteScoper<AEGP_ItemSuite9> item;
  AEFX_SuiteScoper<AEGP_CompSuite11> comp;
  AEFX_SuiteScoper<AEGP_LayerSuite8> layer;
  AEFX_SuiteScoper<AEGP_StreamSuite6> stream;
  AEFX_SuiteScoper<AEGP_DynamicStreamSuite4> dynamic;
  AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> interface;
  Host(PF_InData* in) : input(in),
    project(in,kAEGPProjSuite,kAEGPProjSuiteVersion6,nullptr),
    item(in,kAEGPItemSuite,kAEGPItemSuiteVersion9,nullptr),
    comp(in,kAEGPCompSuite,kAEGPCompSuiteVersion11,nullptr),
    layer(in,kAEGPLayerSuite,kAEGPLayerSuiteVersion8,nullptr),
    stream(in,kAEGPStreamSuite,kAEGPStreamSuiteVersion6,nullptr),
    dynamic(in,kAEGPDynamicStreamSuite,kAEGPDynamicStreamSuiteVersion4,nullptr),
    interface(in,kAEGPPFInterfaceSuite,kAEGPPFInterfaceSuiteVersion1,nullptr) {
    Check(AcquireAegpPluginId(in,&id));
  }
  AEGP_ItemH FindItem(long wanted) {
    AEGP_ProjectH p = nullptr; Check(project->AEGP_GetProjectByIndex(0,&p));
    AEGP_ItemH current = nullptr; Check(item->AEGP_GetFirstProjItem(p,&current));
    while (current) {
      A_long idValue = 0; Check(item->AEGP_GetItemID(current,&idValue));
      if (idValue == wanted) return current;
      AEGP_ItemH next = nullptr; Check(item->AEGP_GetNextProjItem(p,current,&next)); current = next;
    }
    return nullptr;
  }
};
// Active cross-comp read edges are shared by render threads. Detect cycles
// without holding any mutex across an AE callback or a nested render.
struct PixelNode { long comp; long layer; double seconds; };
struct PixelEdge { PixelNode from; PixelNode to; };
bool ResolveOwner(Host&, AEGP_LayerH*, AEGP_CompH*);
std::mutex pixelEdgesMutex;
std::vector<const PixelEdge*> pixelEdges;
bool Covers(const PixelNode& source, const PixelNode& consumer) {
  return source.comp == consumer.comp && (!source.layer || source.layer == consumer.layer) &&
    std::fabs(source.seconds - consumer.seconds) < 1e-9;
}
bool Reaches(const PixelNode& node, const PixelNode& target, std::set<const PixelEdge*>& visited) {
  if (Covers(node,target)) return true;
  for (const auto* edge : pixelEdges) {
    if (Covers(node,edge->from) && visited.insert(edge).second && Reaches(edge->to,target,visited)) return true;
  }
  return false;
}
struct PixelReadGuard {
  PixelEdge edge;
  PixelReadGuard(Host& host, const GetterBinding& binding, const GetterSample& sample) {
    AEGP_LayerH owner = nullptr; AEGP_CompH comp = nullptr; AEGP_ItemH item = nullptr;
    A_long compId = 0; AEGP_LayerIDVal layerId = 0;
    if (!ResolveOwner(host,&owner,&comp)) throw std::runtime_error("After Effects could not identify the layer containing this Momentum effect.");
    Check(host.comp->AEGP_GetItemFromComp(comp,&item));
    Check(host.item->AEGP_GetItemID(item,&compId));
    Check(host.layer->AEGP_GetLayerID(owner,&layerId));
    const double seconds = static_cast<double>(sample.timeValue) / sample.timeScale;
    edge = {{compId,layerId,seconds},{binding.compId,binding.layerId,seconds}};
    std::lock_guard<std::mutex> lock(pixelEdgesMutex);
    std::set<const PixelEdge*> visited;
    if (Reaches(edge.to,edge.from,visited)) throw std::runtime_error("Circular pixel getter dependency.");
    pixelEdges.push_back(&edge);
  }
  ~PixelReadGuard() {
    std::lock_guard<std::mutex> lock(pixelEdgesMutex);
    pixelEdges.erase(std::remove(pixelEdges.begin(),pixelEdges.end(),&edge),pixelEdges.end());
  }
};

struct StreamOwner {
  Host& host; AEGP_StreamRefH value = nullptr;
  ~StreamOwner() { if (value) host.stream->AEGP_DisposeStream(value); }
};
struct ValueOwner {
  Host& host; AEGP_StreamValue2 value{}; bool valid = false;
  ~ValueOwner() { if (valid) host.stream->AEGP_DisposeStreamValue(&value); }
};
bool UsesCompCoordinates(Host& host, AEGP_LayerH source) {
  AEGP_ObjectType type = AEGP_ObjectType_NONE;
  AEGP_LayerFlags flags = 0;
  Check(host.layer->AEGP_GetLayerObjectType(source, &type));
  Check(host.layer->AEGP_GetLayerFlags(source, &flags));
  return type == AEGP_ObjectType_VECTOR || type == AEGP_ObjectType_TEXT ||
    (flags & AEGP_LayerFlag_COLLAPSE);
}

bool RequiresRenderedComp(Host& host, AEGP_LayerH source, AEGP_LayerFlags layerFlags) {
  AEFX_SuiteScoper<AEGP_MaskSuite6> masks(host.input,kAEGPMaskSuite,kAEGPMaskSuiteVersion6,nullptr);
  A_long count = 0;
  Check(masks->AEGP_GetLayerNumMasks(source, &count));
  for (A_long i = 0; i < count; ++i) {
    AEGP_MaskRefH mask = nullptr;
    Check(masks->AEGP_GetLayerMaskByIndex(source, i, &mask));
    PF_MaskMode mode = PF_MaskMode_NONE;
    const A_Err error = masks->AEGP_GetMaskMode(mask, &mode);
    masks->AEGP_DisposeMask(mask);
    Check(error);
    if (mode != PF_MaskMode_NONE) return true;
  }
  if (!(layerFlags & AEGP_LayerFlag_EFFECTS_ACTIVE)) return false;
  AEFX_SuiteScoper<AEGP_EffectSuite4> effects(host.input,kAEGPEffectSuite,kAEGPEffectSuiteVersion4,nullptr);
  Check(effects->AEGP_GetLayerNumEffects(source, &count));
  for (A_long i = 0; i < count; ++i) {
    AEGP_EffectRefH effect = nullptr;
    Check(effects->AEGP_GetLayerEffectByIndex(host.id, source, i, &effect));
    AEGP_EffectFlags flags = 0;
    const A_Err error = effects->AEGP_GetEffectFlags(effect, &flags);
    effects->AEGP_DisposeEffect(effect);
    Check(error);
    if (flags & AEGP_EffectFlags_ACTIVE) return true;
  }
  return false;
}

AEGP_LayerH ResolvePixelRelay(Host& host, AEGP_CompH comp, AEGP_LayerH source,
    const GetterBinding& binding, const A_Time& time) {
  const char* invalid = "The isolated pixel source needs repair. Select the source layer again in Effect Controls.";
  AEGP_LayerH relay = nullptr;
  if (!binding.relayLayerId || host.layer->AEGP_GetLayerFromLayerID(
      comp, static_cast<AEGP_LayerIDVal>(binding.relayLayerId), &relay) || !relay || relay == source)
    throw std::runtime_error(invalid);
  AEGP_LayerFlags flags = 0;
  Check(host.layer->AEGP_GetLayerFlags(relay, &flags));
  if ((flags & AEGP_LayerFlag_VIDEO_ACTIVE) || !(flags & AEGP_LayerFlag_GUIDE_LAYER))
    throw std::runtime_error(invalid);
  AEFX_SuiteScoper<AEGP_EffectSuite4> effects(host.input,kAEGPEffectSuite,kAEGPEffectSuiteVersion4,nullptr);
  A_long count = 0;
  Check(effects->AEGP_GetLayerNumEffects(relay, &count));
  if (count != 1) throw std::runtime_error(invalid);
  AEGP_EffectRefH effect = nullptr;
  Check(effects->AEGP_GetLayerEffectByIndex(host.id, relay, 0, &effect));
  struct DisposeEffect {
    const AEGP_EffectSuite4* suite;
    AEGP_EffectRefH effect;
    ~DisposeEffect() { suite->AEGP_DisposeEffect(effect); }
  } dispose{effects.get(), effect};
  AEGP_InstalledEffectKey key{};
  char matchName[AEGP_MAX_EFFECT_MATCH_NAME_SIZE]{};
  AEGP_EffectFlags effectFlags = 0;
  Check(effects->AEGP_GetInstalledKeyFromLayerEffect(effect, &key));
  Check(effects->AEGP_GetEffectMatchName(key, matchName));
  Check(effects->AEGP_GetEffectFlags(effect,&effectFlags));
  if (std::string(matchName) != "ADBE Set Channels" || !(effectFlags & AEGP_EffectFlags_ACTIVE))
    throw std::runtime_error(invalid);
  for (int channel = 0; channel < 4; ++channel) {
    for (int output = 0; output < 2; ++output) {
      StreamOwner stream{host};
      Check(host.stream->AEGP_GetNewEffectStreamByIndex(host.id, effect,
        static_cast<PF_ParamIndex>(2 * channel + 1 + output), &stream.value));
      ValueOwner value{host};
      Check(host.stream->AEGP_GetNewStreamValue(host.id, stream.value, AEGP_LTimeMode_CompTime,
        &time, FALSE, &value.value));
      value.valid = true;
      if (output ? value.value.val.one_d != channel + 1 : value.value.val.layer_id != binding.layerId)
        throw std::runtime_error(invalid);
    }
  }
  return relay;
}

std::string Info(const GetterBinding& binding, const char* status, const std::string& type, const std::string& message = {}) {
  return "{\"status\":" + GetterJsonString(status) + ",\"type\":" + GetterJsonString(type) +
    ",\"comp\":" + GetterJsonString(binding.compName) + ",\"layer\":" + GetterJsonString(binding.layerName) +
    ",\"propertyPath\":" + GetterJsonString(binding.propertyPath) + ",\"message\":" + GetterJsonString(message) + "}";
}
std::string Hash(const void* bytes, std::size_t size) {
  std::uint64_t hash = 14695981039346656037ULL;
  const auto* p = static_cast<const unsigned char*>(bytes);
  for (std::size_t i = 0; i < size; ++i) { hash ^= p[i]; hash *= 1099511628211ULL; }
  std::ostringstream out; out << std::hex << hash; return out.str();
}
bool Resolve(Host& host, const GetterBinding& binding, AEGP_ItemH* item, AEGP_CompH* comp, AEGP_LayerH* layer) {
  *item = host.FindItem(binding.compId);
  if (!*item) return false;
  AEGP_ItemType kind = AEGP_ItemType_NONE; Check(host.item->AEGP_GetItemType(*item,&kind));
  if (kind != AEGP_ItemType_COMP) return false;
  Check(host.comp->AEGP_GetCompFromItem(*item,comp));
  if (binding.layerId) {
    // Deleted layers may return an AE error rather than a null layer.
    if (host.layer->AEGP_GetLayerFromLayerID(*comp,static_cast<AEGP_LayerIDVal>(binding.layerId),layer) || !*layer) return false;
  }
  return true;
}
bool ResolveOwner(Host& host, AEGP_LayerH* owner, AEGP_CompH* ownerComp) {
  *owner = nullptr;
  *ownerComp = nullptr;
  // Adobe's SmartyPants SmartFX sample uses this pair in SMART_PRE_RENDER.
  // Bindings follow their source when copied. Their original owner cannot
  // determine time or feedback dependencies for a second effect instance.
  Check(host.interface->AEGP_GetEffectLayer(host.input->effect_ref, owner));
  if (!*owner) return false;
  Check(host.layer->AEGP_GetLayerParentComp(*owner, ownerComp));
  return *ownerComp != nullptr;
}
bool ContainsComp(Host& host, AEGP_ItemH item, AEGP_CompH wanted, std::set<AEGP_CompH>& visited) {
  if (!item) return false;
  AEGP_ItemType type = AEGP_ItemType_NONE; Check(host.item->AEGP_GetItemType(item,&type));
  if (type != AEGP_ItemType_COMP) return false;
  AEGP_CompH comp = nullptr; Check(host.comp->AEGP_GetCompFromItem(item,&comp));
  if (comp == wanted) return true;
  if (!visited.insert(comp).second) return false;
  A_long count = 0; Check(host.layer->AEGP_GetCompNumLayers(comp,&count));
  for (A_long i = 0; i < count; ++i) {
    AEGP_LayerH layer = nullptr; AEGP_ItemH source = nullptr;
    Check(host.layer->AEGP_GetCompLayerByIndex(comp,i,&layer));
    Check(host.layer->AEGP_GetLayerSourceItem(layer,&source));
    if (ContainsComp(host,source,wanted,visited)) return true;
  }
  return false;
}
bool SourceContainsComp(Host& host, AEGP_ItemH item, AEGP_LayerH layer, AEGP_CompH wanted) {
  if (layer) { item = nullptr; Check(host.layer->AEGP_GetLayerSourceItem(layer,&item)); }
  std::set<AEGP_CompH> visited;
  return ContainsComp(host,item,wanted,visited);
}
std::string TakeStreamName(PF_InData* input, AEGP_MemHandle handle) {
  if (!handle) return {};
  AEFX_SuiteScoper<AEGP_MemorySuite1> memory(input, kAEGPMemorySuite, kAEGPMemorySuiteVersion1, nullptr);
  void* data = nullptr;
  std::string name;
  if (!memory->AEGP_LockMemHandle(handle, &data)) {
    if (data) {
      const auto* chars = static_cast<const A_UTF16Char*>(data);
      auto str = JSStringCreateWithCharacters(reinterpret_cast<const JSChar*>(chars),
        std::char_traits<A_UTF16Char>::length(chars));
      name.resize(JSStringGetMaximumUTF8CStringSize(str));
      auto bytes = JSStringGetUTF8CString(str, name.data(), name.size());
      name.resize(bytes ? bytes - 1 : 0);
      JSStringRelease(str);
    }
    memory->AEGP_UnlockMemHandle(handle);
  }
  memory->AEGP_FreeMemHandle(handle);
  return name;
}

// Fixed leaves such as ADBE Vector Shape can all report stream ID zero.
// Find the indexed group in its own parent before following the named leaf.
AEGP_StreamRefH ResolveIndexedChild(Host& host, AEGP_StreamRefH parent, const GetterPathPart& part) {
  A_long count = 0;
  Check(host.dynamic->AEGP_GetNumStreamsInGroup(parent, &count));
  StreamOwner match{host};
  for (A_long i = 0; i < count; ++i) {
    StreamOwner child{host};
    Check(host.dynamic->AEGP_GetNewStreamRefByIndex(host.id, parent, i, &child.value));
    char matchName[AEGP_MAX_STREAM_MATCH_NAME_SIZE]{};
    Check(host.dynamic->AEGP_GetMatchName(child.value, matchName));
    if (part.matchName != matchName) continue;
    if (part.streamId) {
      int32_t id = 0;
      Check(host.stream->AEGP_GetUniqueStreamID(child.value, &id));
      if (id != part.streamId) continue;
    } else {
      AEGP_MemHandle name = nullptr;
      Check(host.stream->AEGP_GetStreamName(host.id, child.value, FALSE, &name));
      if (part.name != TakeStreamName(host.input, name)) continue;
    }
    if (match.value) return nullptr;
    std::swap(match.value, child.value);
  }
  auto result = match.value;
  match.value = nullptr;
  return result;
}
AEGP_StreamRefH FindPropertyId(Host& host, AEGP_StreamRefH parent, long wanted, int depth = 0) {
  if (depth > 64) return nullptr;
  int32_t id = 0;
  if (!host.stream->AEGP_GetUniqueStreamID(parent, &id) && id == wanted) {
    AEGP_StreamRefH copy = nullptr;
    Check(host.stream->AEGP_DuplicateStreamRef(host.id, parent, &copy));
    return copy;
  }
  AEGP_StreamGroupingType kind; Check(host.dynamic->AEGP_GetStreamGroupingType(parent, &kind));
  if (kind == AEGP_StreamGroupingType_LEAF) return nullptr;
  A_long count = 0; Check(host.dynamic->AEGP_GetNumStreamsInGroup(parent, &count));
  for (A_long i = 0; i < count; ++i) {
    StreamOwner child{host}; Check(host.dynamic->AEGP_GetNewStreamRefByIndex(host.id, parent, i, &child.value));
    if (auto found = FindPropertyId(host, child.value, wanted, depth + 1)) return found;
  }
  return nullptr;
}
AEGP_StreamRefH ResolveProperty(Host& host, AEGP_LayerH layer, const GetterBinding& binding,
    std::vector<int32_t>* capturePathIds = nullptr) {
  if (!layer || binding.path.empty()) return nullptr;
  StreamOwner current{host}; Check(host.dynamic->AEGP_GetNewStreamRefForLayer(host.id,layer,&current.value));
  auto findById = [&]() -> AEGP_StreamRefH {
    if (!binding.streamId) return nullptr;
    StreamOwner root{host};
    Check(host.dynamic->AEGP_GetNewStreamRefForLayer(host.id,layer,&root.value));
    return FindPropertyId(host,root.value,binding.streamId);
  };
  for (const auto& part : binding.path) {
    AEGP_StreamRefH next = nullptr;
    A_Err error = A_Err_NONE;
    if (!part.indexed)
      error = host.dynamic->AEGP_GetNewStreamRefByMatchname(host.id,current.value,part.matchName.c_str(),&next);
    else if (capturePathIds || binding.streamId)
      error = host.dynamic->AEGP_GetNewStreamRefByIndex(host.id,current.value,part.index - 1,&next);
    else
      next = ResolveIndexedChild(host, current.value, part);
    if (error || !next) return findById();
    host.stream->AEGP_DisposeStream(current.value); current.value = next;
    char matchName[AEGP_MAX_STREAM_MATCH_NAME_SIZE] = {};
    Check(host.dynamic->AEGP_GetMatchName(current.value,matchName));
    if (part.matchName != matchName) return findById();
    if (capturePathIds) {
      int32_t id = 0;
      if (part.indexed) Check(host.stream->AEGP_GetUniqueStreamID(current.value, &id));
      capturePathIds->push_back(id);
    }
  }
  if (binding.streamId) {
    int32_t id = 0; Check(host.stream->AEGP_GetUniqueStreamID(current.value,&id));
    if (id != binding.streamId) return findById();
  }
  auto result = current.value; current.value = nullptr; return result;
}
std::string ReadProperty(Host& host, AEGP_StreamRefH stream, const A_Time& time, std::string* type) {
  AEGP_StreamType kind = AEGP_StreamType_NO_DATA; Check(host.stream->AEGP_GetStreamType(stream,&kind));
  ValueOwner value{host}; Check(host.stream->AEGP_GetNewStreamValue(host.id,stream,AEGP_LTimeMode_CompTime,&time,FALSE,&value.value)); value.valid = true;
  const auto& v = value.value.val;
  std::ostringstream out; out.imbue(std::locale::classic()); out << std::setprecision(17);
  switch (kind) {
    case AEGP_StreamType_OneD: *type = "number"; out << v.one_d; break;
    case AEGP_StreamType_TwoD: case AEGP_StreamType_TwoD_SPATIAL:
      *type = "vector2"; out << '[' << v.two_d.x << ',' << v.two_d.y << ']'; break;
    case AEGP_StreamType_ThreeD: case AEGP_StreamType_ThreeD_SPATIAL:
      *type = "vector3"; out << '[' << v.three_d.x << ',' << v.three_d.y << ',' << v.three_d.z << ']'; break;
    case AEGP_StreamType_COLOR:
      *type = "color"; out << '[' << v.color.redF * 255.0 << ',' << v.color.greenF * 255.0 << ',' << v.color.blueF * 255.0 << ',' << v.color.alphaF * 255.0 << ']'; break;
    case AEGP_StreamType_LAYER_ID: *type = "layer"; out << "{\"layerId\":" << v.layer_id << '}'; break;
    case AEGP_StreamType_MASK_ID: *type = "mask"; out << "{\"maskId\":" << v.mask_id << '}'; break;
    case AEGP_StreamType_MASK: {
      *type = "path";
      AEFX_SuiteScoper<AEGP_MaskOutlineSuite3> mask(host.input,kAEGPMaskOutlineSuite,kAEGPMaskOutlineSuiteVersion3,nullptr);
      A_long segments = 0; A_Boolean open = FALSE;
      Check(mask->AEGP_IsMaskOutlineOpen(v.mask,&open)); Check(mask->AEGP_GetMaskOutlineNumSegments(v.mask,&segments));
      const A_long count = segments + (open ? 1 : 0);
      if (count < 0 || count > 1000000) throw std::runtime_error("Invalid path vertex count.");
      std::vector<AEGP_MaskVertex> points(static_cast<std::size_t>(count));
      for (A_long i = 0; i < count; ++i) Check(mask->AEGP_GetMaskOutlineVertexInfo(v.mask,i,&points[static_cast<std::size_t>(i)]));
      out << "{\"closed\":" << (open ? "false" : "true");
      const char* names[] = {"vertices","inTangents","outTangents"};
      for (int field = 0; field < 3; ++field) {
        out << ",\"" << names[field] << "\":[";
        for (std::size_t i = 0; i < points.size(); ++i) {
          if (i) out << ',';
          auto& p = points[i];
          out << '[' << (field == 0 ? p.x : field == 1 ? p.tan_in_x : p.tan_out_x) << ','
              << (field == 0 ? p.y : field == 1 ? p.tan_in_y : p.tan_out_y) << ']';
        }
        out << ']';
      }
      out << '}'; break;
    }
    case AEGP_StreamType_TEXT_DOCUMENT: {
      *type = "text";
      AEFX_SuiteScoper<AEGP_TextDocumentSuite1> text(host.input,kAEGPTextDocumentSuite,kAEGPTextDocumentSuiteVersion1,nullptr);
      AEFX_SuiteScoper<AEGP_MemorySuite1> memory(host.input,kAEGPMemorySuite,kAEGPMemorySuiteVersion1,nullptr);
      AEGP_MemHandle handle = nullptr; Check(text->AEGP_GetNewText(host.id,v.text_documentH,&handle));
      void* data = nullptr; A_Err error = memory->AEGP_LockMemHandle(handle,&data);
      std::string utf8;
      if (!error && data) {
        auto* chars = static_cast<const A_u_short*>(data); std::size_t count = 0; while (chars[count]) ++count;
        JSStringRef string = JSStringCreateWithCharacters(reinterpret_cast<const JSChar*>(chars),count);
        utf8.resize(JSStringGetMaximumUTF8CStringSize(string));
        std::size_t n = JSStringGetUTF8CString(string,utf8.data(),utf8.size()); utf8.resize(n ? n - 1 : 0); JSStringRelease(string);
        memory->AEGP_UnlockMemHandle(handle);
      }
      memory->AEGP_FreeMemHandle(handle); Check(error);
      out << "{\"text\":" << GetterJsonString(utf8) << '}'; break;
    }
    default: *type = "unsupported"; return "null";
  }
  return out.str();
}
}

std::string GetterProjectRevision(PF_InData* input) {
  AEFX_SuiteScoper<AEGP_RenderSuite5> render(input,kAEGPRenderSuite,kAEGPRenderSuiteVersion5,nullptr);
  AEGP_TimeStamp stamp{};
  if (render->AEGP_GetCurrentTimestamp(&stamp)) return {};
  return Hash(&stamp,sizeof stamp);
}
bool ResolvePropertyGetterDisplay(PF_InData* input, GetterBinding& binding) {
  try {
    Host host(input);
    AEGP_ItemH item = nullptr;
    AEGP_CompH comp = nullptr;
    AEGP_LayerH layer = nullptr;
    if (!Resolve(host, binding, &item, &comp, &layer)) return false;
    StreamOwner current{host, ResolveProperty(host, layer, binding)};
    if (!current.value) return false;
    AEGP_MemHandle name = nullptr;
    if (!host.item->AEGP_GetItemName(host.id, item, &name)) binding.compName = TakeStreamName(input, name);
    AEGP_MemHandle layerName = nullptr, sourceName = nullptr;
    if (!host.layer->AEGP_GetLayerName(host.id, layer, &layerName, &sourceName)) {
      auto label = TakeStreamName(input, layerName);
      auto source = TakeStreamName(input, sourceName);
      binding.layerName = label.empty() ? source : label;
    }
    A_long depth = 0;
    Check(host.dynamic->AEGP_GetStreamDepth(current.value, &depth));
    std::vector<GetterPathPart> path;
    for (; depth > 0; --depth) {
      GetterPathPart part;
      char match[AEGP_MAX_STREAM_MATCH_NAME_SIZE]{};
      Check(host.dynamic->AEGP_GetMatchName(current.value, match));
      part.matchName = match;
      name = nullptr;
      Check(host.stream->AEGP_GetStreamName(host.id, current.value, FALSE, &name));
      part.name = TakeStreamName(input, name);
      StreamOwner parent{host};
      Check(host.dynamic->AEGP_GetNewParentStreamRef(host.id, current.value, &parent.value));
      AEGP_StreamGroupingType group{};
      Check(host.dynamic->AEGP_GetStreamGroupingType(parent.value, &group));
      part.indexed = group == AEGP_StreamGroupingType_INDEXED_GROUP;
      if (part.indexed) {
        A_long index = 0;
        Check(host.dynamic->AEGP_GetStreamIndexInParent(current.value, &index));
        part.index = index + 1;
      }
      path.push_back(std::move(part));
      std::swap(current.value, parent.value);
    }
    if (!path.empty()) binding.path.assign(path.rbegin(), path.rend());
    return true;
  } catch (const std::exception&) {
    return false;
  }
}
bool FinalizeGetterBinding(PF_InData* input, bool pixels, std::string* json, std::string* error) {
  try {
    GetterBinding binding;
    if (!ParseGetterBinding(*json,&binding)) throw std::runtime_error("Invalid source selection.");
    Host host(input); AEGP_ItemH item = nullptr; AEGP_CompH comp = nullptr; AEGP_LayerH layer = nullptr;
    if (!Resolve(host,binding,&item,&comp,&layer)) throw std::runtime_error("The selected source no longer exists.");
    AEGP_LayerH owner = nullptr; AEGP_CompH ownerComp = nullptr;
    Check(host.interface->AEGP_GetEffectLayer(input->effect_ref,&owner)); Check(host.layer->AEGP_GetLayerParentComp(owner,&ownerComp));
    AEGP_ItemH ownerItem = nullptr;
    A_long ownerCompId = 0;
    AEGP_LayerIDVal ownerLayerId = 0;
    Check(host.comp->AEGP_GetItemFromComp(ownerComp,&ownerItem));
    Check(host.item->AEGP_GetItemID(ownerItem,&ownerCompId));
    Check(host.layer->AEGP_GetLayerID(owner,&ownerLayerId));
    if (pixels && binding.type != "pending-pixels" && (layer == owner || SourceContainsComp(host,item,layer,ownerComp))) throw std::runtime_error("Choose a source that does not contain this Momentum effect.");
    if (!pixels && layer == owner) {
      for (const auto& part : binding.path)
        if (part.matchName == "Momentum") throw std::runtime_error("A property getter cannot reference Momentum effects on its own layer.");
    }
    if (!pixels && !binding.path.empty()) {
      std::vector<int32_t> pathIds;
      StreamOwner property{host, ResolveProperty(host,layer,binding,&pathIds)};
      if (!property.value) throw std::runtime_error("The selected property no longer exists.");
      int32_t id = 0; Check(host.stream->AEGP_GetUniqueStreamID(property.value,&id));
      if (id == 0) {
        std::string ids;
        for (std::size_t i = 0; i < pathIds.size(); ++i) {
          if (i) ids += ',';
          ids += std::to_string(pathIds[i]);
          binding.path[i].streamId = pathIds[i];
        }
        StreamOwner check{host, ResolveProperty(host,layer,binding)};
        if (!check.value) throw std::runtime_error(
          "Cannot distinguish this property from a sibling. Give its group a unique name and select it again.");
        json->pop_back();
        *json += ",\"pathStreamIds\":[" + ids + "]}";
      }
      runtime_internal::AppendEffectUiDiagnostic(input,"getter-property-id",
        "id="+std::to_string(id));
      json->pop_back(); *json += ",\"streamId\":" + std::to_string(id) + '}';
    }
    json->pop_back();
    *json += ",\"ownerCompId\":" + std::to_string(ownerCompId) +
      ",\"ownerLayerId\":" + std::to_string(ownerLayerId) + '}';
    return true;
  } catch (const std::exception& e) { if(error) *error=e.what(); return false; }
}

bool CheckoutGetterSample(PF_InData* input, A_long timeValue, const std::string& json, bool pixels, GetterSample* sample, std::string* error, const double* compSeconds) {
  *sample = GetterSample();
  GetterBinding binding;
  if (!ParseGetterBinding(json,&binding)) { if (error) *error = "Invalid getter binding."; return false; }
  if (!binding.compId) return true;
  if (pixels && binding.relayLayerId) ObserveGetterRelayReference();
  if ((pixels && binding.type == "pending-pixels") ||
      (!pixels && binding.path.empty() && binding.type.empty())) {
    sample->infoJson = Info(binding,"unbound",binding.type);
    sample->fingerprint = json + ":incomplete";
    return true;
  }
  if ((pixels && binding.type != "pixels") || (!pixels && binding.type == "pixels")) {
    sample->infoJson = Info(binding,"unsupported",binding.type,"The saved source belongs to a different getter type. Choose a new source.");
    sample->fingerprint = json + ":type-mismatch";
    return true;
  }
  try {
    Host host(input);
    AEGP_ItemH item = nullptr; AEGP_CompH comp = nullptr; AEGP_LayerH layer = nullptr;
    if (!Resolve(host,binding,&item,&comp,&layer)) { sample->infoJson = Info(binding,"missing",binding.type); sample->fingerprint = json + "missing"; return true; }
    // Getter checkout runs during SMART_PRE_RENDER. The PF Interface time
    // converter is only valid in FRAME_SETUP, RENDER and EVENT::DRAW. Use the
    // layer suite's conversion for the effect layer instead.
    AEGP_LayerH owner = nullptr;
    AEGP_CompH ownerComp = nullptr;
    if (!ResolveOwner(host,&owner,&ownerComp)) throw std::runtime_error("After Effects could not identify the layer containing this Momentum effect.");
    if (!pixels && layer == owner) {
      for (const auto& part : binding.path)
        if (part.matchName == "Momentum") throw std::runtime_error("A property getter cannot reference Momentum effects on its own layer.");
    }
    const A_Time layerTime{timeValue, input->time_scale};
    A_Time time{};
    Check(host.layer->AEGP_ConvertLayerToCompTime(owner,&layerTime,&time));
    if (compSeconds) {
      // Converted A_Time may be reduced to scale 1 at whole seconds. Keep
      // the host tick resolution when sampling fractional seconds.
      time.scale = input->time_scale > 0 ? input->time_scale : 60000;
      const double ticks = *compSeconds * time.scale;
      if (!std::isfinite(ticks) || ticks < -2147483648.0 || ticks > 2147483647.0)
        throw std::runtime_error("valueAtTime(): time is outside AE's supported range.");
      time.value = static_cast<A_long>(std::llround(ticks));
    }
    sample->bindingJson = json; sample->timeValue = time.value; sample->timeScale = time.scale;
    if (pixels) {
      if (layer == owner || SourceContainsComp(host,item,layer,ownerComp)) throw std::runtime_error("Pixel source would include this Momentum effect. Choose another layer or composition.");
      A_long width = 0, height = 0; Check(host.item->AEGP_GetItemDimensions(item,&width,&height));
      sample->width = static_cast<int>(width); sample->height = static_cast<int>(height);
      if (layer) {
        AEGP_LayerFlags flags = 0; Check(host.layer->AEGP_GetLayerFlags(layer, &flags));
        // RenderAndCheckoutLayerFrame returns the isolated layer image. A 2D
        // shape layer is valid even when its composition transfer mode, matte
        // or motion-blur switch would affect the final composite. Those are
        // not reasons to reject its pixels before attempting the read.
        bool needsComp = (flags & AEGP_LayerFlag_LAYER_IS_3D) != 0;
        AEGP_LayerH parent = nullptr;
        Check(host.layer->AEGP_GetLayerParent(layer,&parent));
        while (parent && !needsComp) {
          AEGP_LayerFlags parentFlags = 0;
          Check(host.layer->AEGP_GetLayerFlags(parent,&parentFlags));
          needsComp = (parentFlags & AEGP_LayerFlag_LAYER_IS_3D) != 0;
          AEGP_LayerH next = nullptr;
          Check(host.layer->AEGP_GetLayerParent(parent,&next)); parent = next;
        }
        if (needsComp) {
          sample->infoJson = Info(binding,"unsupported","pixels",
            "A 3D layer needs composition-level rendering. Select a rendered composition as the source.");
          sample->fingerprint = json + ":requires-comp";
          return true;
        }
        if (RequiresRenderedComp(host, layer, flags)) {
          sample->infoJson = Info(binding, "unsupported", "pixels",
            "This layer has active masks or effects. Select an isolated rendered composition to include their pixels.");
          sample->bindingJson.clear();
          sample->fingerprint = json + ":requires-rendered-effects";
          return true;
        }
      }
      A_Time start{0,1}, duration{};
      if (layer) {
        Check(host.layer->AEGP_GetLayerInPoint(layer, AEGP_LTimeMode_CompTime, &start));
        Check(host.layer->AEGP_GetLayerDuration(layer, AEGP_LTimeMode_CompTime, &duration));
      } else Check(host.item->AEGP_GetItemDuration(item, &duration));
      const double now = static_cast<double>(time.value) / time.scale;
      const double begin = static_cast<double>(start.value) / start.scale;
      const double end = begin + static_cast<double>(duration.value) / duration.scale;
      if (now < begin || now >= end) {
        sample->bindingJson.clear();
        sample->infoJson = Info(binding,"inactive","pixels");
        sample->fingerprint = json + ":inactive";
        return true;
      }
      sample->infoJson = Info(binding,"ready","pixels");
      AEFX_SuiteScoper<AEGP_RenderSuite5> render(input,kAEGPRenderSuite,kAEGPRenderSuiteVersion5,nullptr);
      AEGP_TimeStamp stamp{}; Check(render->AEGP_GetCurrentTimestamp(&stamp));
      sample->fingerprint = json + ':' + std::to_string(time.value) + '/' + std::to_string(time.scale) + ':' + Hash(&stamp,sizeof stamp);
    } else {
      StreamOwner property{host}; property.value = ResolveProperty(host,layer,binding);
      if (!property.value) { sample->infoJson = Info(binding,"missing",binding.type); sample->fingerprint = json + "missing"; return true; }
      std::string type; sample->valueJson = ReadProperty(host,property.value,time,&type);
      sample->infoJson = Info(binding,type == "unsupported" ? "unsupported" : "ready",type,
        type == "unsupported" ? "AE does not expose this property's data type to the getter." : "");
      sample->fingerprint = json + sample->infoJson + sample->valueJson;
      if (!compSeconds) {
        AEFX_SuiteScoper<AEGP_RenderSuite5> render(input,kAEGPRenderSuite,kAEGPRenderSuiteVersion5,nullptr);
        AEGP_TimeStamp stamp{}; Check(render->AEGP_GetCurrentTimestamp(&stamp));
        sample->dependencyStamp = Hash(&stamp,sizeof stamp);
      }
    }
    return true;
  } catch (const std::exception& e) { if (error) *error = e.what(); return false; }
}

std::shared_ptr<const RuntimeImageAsset> ReadGetterPixels(PF_InData* input, const GetterSample& sample, std::string* fingerprint, std::string* error) {
  if (auto native=ReadNativeGetterFrame(sample,fingerprint)) return native;
  if (HasNativeGetterBinding(sample)) {
    runtime_internal::AppendEffectRuntimeDiagnostic(input,"getter-native-frame-unavailable",0,-1,-1,
      "sampleTime="+std::to_string(sample.timeValue)+"/"+std::to_string(sample.timeScale)+
      " displayTime="+std::to_string(input->current_time)+"/"+std::to_string(input->time_scale));
    if(error)*error="Native pixel source frame is unavailable.";
    return {};
  }
  if (sample.bindingJson.empty() || !sample.width || !sample.height) return {};
  try {
    GetterBinding binding; if (!ParseGetterBinding(sample.bindingJson,&binding)) throw std::runtime_error("Invalid pixel binding.");
    Host host(input); AEGP_ItemH item = nullptr; AEGP_CompH comp = nullptr; AEGP_LayerH layer = nullptr;
    if (!Resolve(host,binding,&item,&comp,&layer)) throw std::runtime_error("The pixel source no longer exists.");
    PixelReadGuard guard(host,binding,sample);
    AEFX_SuiteScoper<AEGP_RenderSuite5> render(input,kAEGPRenderSuite,kAEGPRenderSuiteVersion5,nullptr);
    AEFX_SuiteScoper<AEGP_RenderOptionsSuite4> options(input,kAEGPRenderOptionsSuite,kAEGPRenderOptionsSuiteVersion4,nullptr);
    AEFX_SuiteScoper<AEGP_LayerRenderOptionsSuite2> layerOptions(input,kAEGPLayerRenderOptionsSuite,kAEGPLayerRenderOptionsSuiteVersion2,nullptr);
    AEFX_SuiteScoper<AEGP_WorldSuite3> worldSuite(input,kAEGPWorldSuite,kAEGPWorldSuiteVersion3,nullptr);
    AEGP_FrameReceiptH receipt = nullptr;
    struct Receipt { const AEGP_RenderSuite5* suite; AEGP_FrameReceiptH& value; ~Receipt(){ if(value) suite->AEGP_CheckinFrame(value); } } receiptOwner{render.get(),receipt};
    A_Time time{static_cast<A_long>(sample.timeValue),static_cast<A_u_long>(sample.timeScale)};
    const auto checkoutStarted = std::chrono::steady_clock::now();
    double opacity = 1.0;
    GetterAffineTransform layerToComp;
    bool layerSpace = false;
    A_Time sourceLayerTime = time;
    AEGP_ObjectType sourceType = AEGP_ObjectType_NONE;
    A_FloatRect maskedBounds{};
    if (layer) {
      AEGP_LayerFlags flags = 0; Check(host.layer->AEGP_GetLayerFlags(layer,&flags));
      if (flags & AEGP_LayerFlag_LAYER_IS_3D) throw std::runtime_error("For 3D layers, select the rendered composition as the pixel source.");
      AEGP_StreamVal2 alpha{}; AEGP_StreamType alphaType{};
      Check(host.stream->AEGP_GetLayerStreamValue(layer,AEGP_LayerStream_OPACITY,AEGP_LTimeMode_CompTime,&time,FALSE,&alpha,&alphaType));
      opacity = std::clamp(alpha.one_d / 100.0,0.0,1.0);
      AEGP_LayerH relay = ResolvePixelRelay(host, comp, layer, binding, time);
      AEGP_ItemH relayItem = nullptr;
      Check(host.layer->AEGP_GetLayerSourceItem(relay, &relayItem));
      A_long relayWidth = 0, relayHeight = 0;
      Check(host.item->AEGP_GetItemDimensions(relayItem, &relayWidth, &relayHeight));
      AEGP_ItemH dimensionsItem = item;
      layerSpace = !UsesCompCoordinates(host, layer);
      if (layerSpace) {
        Check(host.layer->AEGP_GetLayerSourceItem(layer, &dimensionsItem));
        A_Matrix4 transform{};
        Check(host.layer->AEGP_GetLayerToWorldXform(layer, &time, &transform));
        layerToComp = {transform.mat[0][0], transform.mat[0][1], transform.mat[1][0],
          transform.mat[1][1], transform.mat[3][0], transform.mat[3][1]};
      }
      A_long expectedWidth = 0, expectedHeight = 0;
      Check(host.item->AEGP_GetItemDimensions(dimensionsItem, &expectedWidth, &expectedHeight));
      if (relayWidth != expectedWidth || relayHeight != expectedHeight)
        throw std::runtime_error("Pixel source dimensions changed. Select the source layer again in Effect Controls.");
      AEGP_LayerRenderOptionsH request = nullptr; Check(layerOptions->AEGP_NewFromLayer(host.id,relay,&request));
      A_Err err = layerOptions->AEGP_SetTime(request,time);
      if (!err) err = layerOptions->AEGP_SetWorldType(request,AEGP_WorldType_8);
      if (!err) err = layerOptions->AEGP_SetDownsampleFactor(request,1,1);
      if (!err) err = layerOptions->AEGP_SetMatteMode(request,AEGP_MatteMode_STRAIGHT);
      if (!err) err = render->AEGP_RenderAndCheckoutLayerFrame(request,nullptr,nullptr,&receipt);
      layerOptions->AEGP_Dispose(request);
      if (err == PF_Interrupt_CANCEL) throw std::runtime_error("render-cancelled");
      if (err) throw std::runtime_error("AE layer frame checkout failed (" + std::to_string(err) + ").");
    } else {
      AEGP_RenderOptionsH request = nullptr; Check(options->AEGP_NewFromItem(host.id,item,&request));
      A_Err err = options->AEGP_SetTime(request,time);
      if (!err) err = options->AEGP_SetWorldType(request,AEGP_WorldType_8);
      if (!err) err = options->AEGP_SetDownsampleFactor(request,1,1);
      if (!err) err = options->AEGP_SetMatteMode(request,AEGP_MatteMode_STRAIGHT);
      const A_LRect roi{0, 0, sample.width, sample.height};
      if (!err) err = options->AEGP_SetRegionOfInterest(request, &roi);
      if (!err) err = render->AEGP_RenderAndCheckoutFrame(request,nullptr,nullptr,&receipt);
      options->AEGP_Dispose(request);
      if (err == PF_Interrupt_CANCEL) throw std::runtime_error("render-cancelled");
      if (err) throw std::runtime_error("AE composition frame checkout failed (" + std::to_string(err) + ").");
    }
    const double checkoutMs = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - checkoutStarted).count();
    if (checkoutMs >= 100.0) {
      runtime_internal::AppendEffectRuntimeDiagnostic(
        input, "getter-checkout-slow", 0, -1, -1,
        "source=" + binding.compName + "/" + binding.layerName +
          " durationMs=" + std::to_string(checkoutMs)
      );
    }
    if (!receipt) throw std::runtime_error("AE did not return a frame for the pixel source.");
    AEGP_WorldH world = nullptr; Check(render->AEGP_GetReceiptWorld(receipt,&world));
    A_long width = 0,height = 0; A_u_long rowBytes = 0; PF_Pixel8* data = nullptr;
    A_LRect region{};
    // A successful receipt can have no world when the layer contributes no
    // pixels. Preserve source dimensions and return transparent pixels, just
    // as for AE's alternative representation: a 1x1 transparent world.
    // Checkout errors and missing receipts remain errors above.
    if (world) {
      Check(worldSuite->AEGP_GetSize(world,&width,&height));
      Check(render->AEGP_GetRenderedRegion(receipt,&region));
      if (width > 0 && height > 0 && region.right > region.left && region.bottom > region.top) {
        Check(worldSuite->AEGP_GetRowBytes(world,&rowBytes));
        Check(worldSuite->AEGP_GetBaseAddr8(world,&data));
        if (!data) throw std::runtime_error("AE returned a nonempty pixel frame without image data.");
      }
    }
    const std::size_t size = static_cast<std::size_t>(sample.width) * sample.height;
    if (sample.width < 1 || sample.height < 1 || size > 67108864) throw std::runtime_error("Pixel source exceeds the 64-megapixel limit.");
    const auto copyStarted = std::chrono::steady_clock::now();
    auto result = std::make_shared<RuntimeImageAsset>(); result->width = sample.width; result->height = sample.height; result->loaded = true; result->source = "AE";
    auto& out = AcquireWritableImagePixels(*result); out.resize(size,PF_Pixel{0,0,0,0});
    const GetterPixelCopyStats copy = layerSpace
      ? TransformGetterPixelsToComp(data, rowBytes, width, height, region,
          out.data(), sample.width, sample.height, opacity, layerToComp)
      : CopyGetterPixelsToComp(data, rowBytes, width, height, region,
          out.data(), sample.width, sample.height, opacity);
    const double copyMs = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - copyStarted).count();
    // Capture the first animation frames and subsequent transitions to/from
    // empty output. Periodic samples retain time/transform evidence without
    // logging every frame indefinitely.
    struct ReadLogState { unsigned count = 0; bool visible = false; };
    static std::mutex loggedPixelsMutex;
    static std::map<std::string, ReadLogState> loggedPixels;
    bool shouldLog = false;
    {
      std::lock_guard<std::mutex> lock(loggedPixelsMutex);
      if (loggedPixels.size() > 128) loggedPixels.clear();
      auto& state = loggedPixels[sample.bindingJson];
      shouldLog = state.count < 16 || state.count % 60 == 0 || state.visible != (copy.visible != 0);
      ++state.count;
      state.visible = copy.visible != 0;
    }
    if (shouldLog) {
      // Diagnostics must neither add per-frame stream work nor fail a valid read.
      A_Err transformError = 0, timeError = 0, typeError = 0, boundsError = 0;
      if (layer) {
        A_Matrix4 transform{};
        transformError = host.layer->AEGP_GetLayerToWorldXform(layer,&time,&transform);
        if (!transformError) layerToComp = {transform.mat[0][0], transform.mat[0][1],
          transform.mat[1][0], transform.mat[1][1], transform.mat[3][0], transform.mat[3][1]};
        timeError = host.layer->AEGP_ConvertCompToLayerTime(layer,&time,&sourceLayerTime);
        typeError = host.layer->AEGP_GetLayerObjectType(layer,&sourceType);
        boundsError = host.layer->AEGP_GetLayerMaskedBounds(layer,AEGP_LTimeMode_CompTime,&time,&maskedBounds);
      }
      runtime_internal::AppendEffectRuntimeDiagnostic(
        input, "getter-pixel-read", 0, -1, -1,
        "source=" + binding.compName + "/" + binding.layerName +
          " space=" + (layer ? std::string("layer-receipt") : std::string("comp")) +
          " compTime=" + std::to_string(time.value) + "/" + std::to_string(time.scale) +
          " requestTime=" + std::to_string(time.value) + "/" + std::to_string(time.scale) +
          " sourceLayerTime=" + std::to_string(sourceLayerTime.value) + "/" + std::to_string(sourceLayerTime.scale) +
          " diagnosticErrors=" + std::to_string(transformError) + "," + std::to_string(timeError) +
          "," + std::to_string(typeError) + "," + std::to_string(boundsError) +
          " objectType=" + std::to_string(sourceType) +
          " maskedBounds=" + std::to_string(maskedBounds.left) + "," + std::to_string(maskedBounds.top) +
          "," + std::to_string(maskedBounds.right) + "," + std::to_string(maskedBounds.bottom) +
          " matrix=" + std::to_string(layerToComp.a) + "," + std::to_string(layerToComp.b) +
          "," + std::to_string(layerToComp.c) + "," + std::to_string(layerToComp.d) +
          "," + std::to_string(layerToComp.tx) + "," + std::to_string(layerToComp.ty) +
          " opacity=" + std::to_string(opacity) +
          " output=" + std::to_string(sample.width) + "x" + std::to_string(sample.height) +
          " world=" + std::to_string(width) + "x" + std::to_string(height) +
          " emptyWorld=" + std::to_string(world == nullptr) +
          " region=" + std::to_string(region.left) + "," + std::to_string(region.top) +
          "," + std::to_string(region.right) + "," + std::to_string(region.bottom) +
          " copied=" + std::to_string(copy.copied) +
          " visible=" + std::to_string(copy.visible) +
          " nonBlack=" + std::to_string(copy.nonBlack) +
          " checkoutMs=" + std::to_string(checkoutMs) +
          " copyMs=" + std::to_string(copyMs)
      );
    }
    if (fingerprint) {
      std::ostringstream digest;
      digest << std::hex << HashGetterSparsePixels(out.data(), sample.width, sample.height, copy);
      *fingerprint = sample.bindingJson + ':' + std::to_string(sample.width) + 'x' + std::to_string(sample.height) + ':' + digest.str();
    }
    return result;
  } catch(const std::exception& e) { if(error) *error=e.what(); return {}; }
}
} // namespace momentum
