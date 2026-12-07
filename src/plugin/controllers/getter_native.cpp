#include "controllers/getter_native.h"
#include "controllers/getter_pixels.h"
#include "controllers/getter_frame_cache.h"
#include "controllers/getter_native_times.h"
#include "scripting/runtime/types.h"
#include "scripting/runtime/scene_archive.h"
#include "scripting/runtime/core.h"
#include <chrono>
#include "host/code/snapshot.h"
#include "host/effect/code_editor.h"
#include "host/parameter_layout.h"
#include "scene/types.h"
#include "scripting/runtime/internal.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <sstream>

namespace momentum {
struct NativeGetterPixels {
  int width=0,height=0,originX=0,originY=0;
  double opacity=1.0;
  GetterPackedPixels pixels;
  template<bool reading>
  void Transfer(frame_cache_detail::SceneFile& file) {
    frame_cache_detail::SceneArchive<reading> archive(file);
    archive(width, height, originX, originY, opacity, pixels.count, pixels.runs, pixels.words);
  }
};
namespace {
GetterFrameCache<NativeGetterPixels> nativeFrames(256ULL*1024*1024);

thread_local NativeGetterScope* activeNativeScope = nullptr;
std::string FrameTimeKey(const GetterSample& sample) {
  return CodeCueTimeIdentity({static_cast<A_long>(sample.timeValue), static_cast<A_u_long>(sample.timeScale)});
}
struct EffectStreams {
  PF_InData* input;
  AEGP_PluginID id=0;
  AEFX_SuiteScoper<AEGP_PFInterfaceSuite1> pf;
  AEFX_SuiteScoper<AEGP_EffectSuite4> effects;
  AEFX_SuiteScoper<AEGP_StreamSuite6> streams;
  AEFX_SuiteScoper<AEGP_KeyframeSuite5> keys;
  AEFX_SuiteScoper<AEGP_LayerSuite8> layers;
  AEFX_SuiteScoper<AEGP_CompSuite11> comps;
  AEFX_SuiteScoper<AEGP_ItemSuite9> items;
  AEGP_EffectRefH effect=nullptr;
  explicit EffectStreams(PF_InData* in):input(in),
    pf(in,kAEGPPFInterfaceSuite,kAEGPPFInterfaceSuiteVersion1,nullptr),
    effects(in,kAEGPEffectSuite,kAEGPEffectSuiteVersion4,nullptr),
    streams(in,kAEGPStreamSuite,kAEGPStreamSuiteVersion6,nullptr),
    keys(in,kAEGPKeyframeSuite,kAEGPKeyframeSuiteVersion5,nullptr),
    layers(in,kAEGPLayerSuite,kAEGPLayerSuiteVersion8,nullptr),
    comps(in,kAEGPCompSuite,kAEGPCompSuiteVersion11,nullptr),
    items(in,kAEGPItemSuite,kAEGPItemSuiteVersion9,nullptr) {}
  ~EffectStreams(){if(effect)effects->AEGP_DisposeEffect(effect);}
};
}

PF_Err PrepareNativeGetterRequests(PF_InData* input,PF_PreRenderExtra* extra,
  const RuntimeSketchBundle& document,std::uintptr_t invocationKey,std::vector<NativeGetterRequest>* requests) {
  const auto started=std::chrono::steady_clock::now();
  double dependencyMs=0;
  std::size_t cacheHits=0,checkouts=0;
  const std::string revision=GetterProjectRevision(input);
  int pixelSlot=0;
  const auto& slots = document.controllerSlots;
  const auto replayTimes = NativeGetterReplayTimes(
    A_Time{input->current_time,input->time_scale},document.codeStartTime,
    input->time_step,input->time_scale);
  EffectStreams host(input);
  if(AcquireAegpPluginId(input,&host.id) ||
      host.pf->AEGP_GetNewEffectForEffect(host.id,input->effect_ref,&host.effect)) return PF_Err_NONE;
  AEGP_LayerH owner=nullptr; AEGP_CompH comp=nullptr;
  if(host.pf->AEGP_GetEffectLayer(input->effect_ref,&owner) || !owner ||
      host.layers->AEGP_GetLayerParentComp(owner,&comp) || !comp) return PF_Err_NONE;
  AEGP_ItemH compItem = nullptr;
  A_long compId = 0;
  AEGP_LayerIDVal ownerId = 0;
  if (host.comps->AEGP_GetItemFromComp(comp, &compItem) ||
      host.items->AEGP_GetItemID(compItem, &compId) ||
      host.layers->AEGP_GetLayerID(owner, &ownerId)) return PF_Err_INTERNAL_STRUCT_DAMAGED;
  for(std::size_t slot=0;slot<slots.size() && slot<kGetterSlotCount;++slot) {
    if(slots[slot].kind!=RuntimeControllerSlotKind::kPixelGetter)continue;
    const int sampleSlot=pixelSlot++;
    PF_ParamDef param{};
    PF_Err err=input->inter.checkout_param(input->effect_ref,GetterParamIndex(slot),
      input->current_time,input->time_step,input->time_scale,&param);
    if(err)return err;
    CodeSnapshotValue saved;
    const bool read=ReadCodeSnapshotHandle(input,param.u.arb_d.value,&saved);
    input->inter.checkin_param(input->effect_ref,&param);
    GetterBinding binding;
    if(!read || !ParseGetterBinding(saved.sourceText,&binding) || binding.type!="pixels" ||
       !binding.layerId || binding.compId!=compId || binding.layerId==ownerId)continue;
    AEGP_StreamRefH ref=nullptr;
    if(host.streams->AEGP_GetNewEffectStreamByIndex(host.id,host.effect,GetterParamIndex(slot),&ref))continue;
    A_long count=0; const A_Err keyError=host.keys->AEGP_GetStreamNumKFs(ref,&count);
    host.streams->AEGP_DisposeStream(ref);
    if(keyError || count>0)continue; // Animated bindings retain their original route.
    ref=nullptr;
    if(host.streams->AEGP_GetNewEffectStreamByIndex(host.id,host.effect,NativeGetterParamIndex(slot),&ref))continue;
    AEGP_StreamValue2 value{}; const A_Time layerTime{input->current_time,input->time_scale};
    A_Err streamError=host.streams->AEGP_GetNewStreamValue(host.id,ref,AEGP_LTimeMode_LayerTime,&layerTime,FALSE,&value);
    bool matches=!streamError && value.val.layer_id==binding.layerId;
    if(!streamError)host.streams->AEGP_DisposeStreamValue(&value);
    host.streams->AEGP_DisposeStream(ref);
    if(!matches)continue;
    AEGP_LayerH source=nullptr;
    if(host.layers->AEGP_GetLayerFromLayerID(comp,binding.layerId,&source) || !source)continue;
    AEGP_ObjectType type=AEGP_ObjectType_NONE;
    if(host.layers->AEGP_GetLayerObjectType(source,&type) ||
       (type!=AEGP_ObjectType_VECTOR && type!=AEGP_ObjectType_TEXT))continue;
    // The runtime may restart or replay from setup for an out-of-order frame.
    // Declare every simulation-time dependency, not only the display time.
    std::vector<std::shared_ptr<const GetterSample>> samples;
    if(!CopyInvocationPixelGetterTimeline(invocationKey,sampleSlot,&samples))
      return PF_Err_INTERNAL_STRUCT_DAMAGED;
    // Frame zero and draw #1 have the same time. replayTimes deduplicates them.
    if(samples.size()!=replayTimes.size()+1)return PF_Err_INTERNAL_STRUCT_DAMAGED;
    for (std::size_t i=0;i<replayTimes.size();++i) {
      const A_long checkoutTime=replayTimes[i];
      NativeGetterRequest request;
      request.projectRevision=revision;
      request.sample=samples[i+1];
      if(!request.sample->bindingJson.empty() && request.sample->bindingJson!=saved.sourceText)
        return PF_Err_INTERNAL_STRUCT_DAMAGED;
      if(request.sample->bindingJson.empty() || request.sample->infoJson.find("\"ready\"")==std::string::npos)continue;
      // The timeline hash (including AE's project timestamp) is mixed into
      // the output GUID. Keep a current-time layer dependency as well. Cached
      // history is safe only with that GUID callback and a stable revision.
      const bool cacheable=!revision.empty() && extra->cb->GuidMixInPtr;
      if(cacheable) {
        const std::string suffix=":"+revision;
        if(request.sample->fingerprint.size()<suffix.size() ||
           request.sample->fingerprint.compare(request.sample->fingerprint.size()-suffix.size(),suffix.size(),suffix)!=0)
          return PF_Interrupt_CANCEL;
        request.cacheKey=std::to_string(runtime_internal::ResolveLiveEffectSessionId(input))+":"+
          request.sample->fingerprint+":"+std::to_string(request.sample->width)+"x"+std::to_string(request.sample->height)+
          ":"+std::to_string(input->downsample_x.num)+"/"+std::to_string(input->downsample_x.den)+
          ":"+std::to_string(input->downsample_y.num)+"/"+std::to_string(input->downsample_y.den)+
          ":"+std::to_string(extra->input->bitdepth)+":"+std::to_string(input->quality);
        if(i+1<replayTimes.size())request.cachedPixels=nativeFrames.Find(request.cacheKey);
        if(request.cachedPixels) {
          ++cacheHits;
          requests->push_back(std::move(request));
          continue;
        }
      }
      const A_Time sampleTime{static_cast<A_long>(request.sample->timeValue),static_cast<A_u_long>(request.sample->timeScale)};
      AEGP_StreamVal2 alpha{};AEGP_StreamType alphaType{};
      if(host.streams->AEGP_GetLayerStreamValue(source,AEGP_LayerStream_OPACITY,AEGP_LTimeMode_CompTime,
          &sampleTime,FALSE,&alpha,&alphaType))return PF_Err_INTERNAL_STRUCT_DAMAGED;
      request.opacity=std::clamp(alpha.one_d/100.0,0.0,1.0);
      request.checkoutId=10000+static_cast<A_long>(requests->size());
      PF_RenderRequest region{};
      // Collapsed shape/text inputs use comp coordinates. Ask for the complete
      // composition at AE's current preview resolution, not a UI-time ROI.
      region.rect.right=static_cast<A_long>(std::ceil(request.sample->width*double(input->downsample_x.num)/input->downsample_x.den));
      region.rect.bottom=static_cast<A_long>(std::ceil(request.sample->height*double(input->downsample_y.num)/input->downsample_y.den));
      region.field=PF_Field_FRAME; region.channel_mask=PF_ChannelMask_ARGB;
      ++checkouts;
      const auto dependencyStarted=std::chrono::steady_clock::now();
      err=extra->cb->checkout_layer(input->effect_ref,NativeGetterParamIndex(slot),request.checkoutId,
        &region,checkoutTime,input->time_step,input->time_scale,&request.bounds);
      dependencyMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-dependencyStarted).count();
      if(err)return err;
      requests->push_back(std::move(request));
    }
  }
  if(!revision.empty() && GetterProjectRevision(input)!=revision)return PF_Interrupt_CANCEL;
  static std::atomic<unsigned> preparations{0};
  const unsigned count=++preparations;
  if(count<=8 || count%60==0) runtime_internal::AppendEffectRuntimeDiagnostic(input,
    "getter-native-prepare",0,-1,-1,"frames="+std::to_string(requests->size())+
    " dependencies="+std::to_string(checkouts)+" cached="+std::to_string(cacheHits)+
    " totalMs="+std::to_string(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count())+
    " checkoutMs="+std::to_string(dependencyMs));
  return PF_Err_NONE;
}

NativeGetterScope::NativeGetterScope(PF_InData* input,PF_SmartRenderExtra* extra,
  const std::vector<NativeGetterRequest>& requests):previous_(activeNativeScope) {
  input_=input; extra_=extra;
  if(!requests.empty() && !requests.front().projectRevision.empty() &&
     GetterProjectRevision(input)!=requests.front().projectRevision)error_=PF_Interrupt_CANCEL;
  frames_.reserve(requests.size());
  for (const auto& request : requests) {
    byBinding_[request.sample->bindingJson].emplace(FrameTimeKey(*request.sample), frames_.size());
    frames_.push_back({request});
  }
  activeNativeScope=this;
}

std::shared_ptr<const RuntimeImageAsset> NativeGetterScope::ReadFrame(std::size_t index) {
  auto& frame=frames_[index];
  if (error_) return {};
  if (auto existing = frame.image.lock()) return existing;
  const auto& request=frame.request;
  auto* input=input_; auto* extra=extra_;
  if(!request.projectRevision.empty() && GetterProjectRevision(input)!=request.projectRevision) {
    error_=PF_Interrupt_CANCEL;return {};
  }
  auto snapshot=request.cachedPixels;
  std::vector<PF_Pixel> rgba;
  const bool reusedSnapshot = snapshot || frame.fileOffset >= 0;
  if (frame.fileOffset >= 0) {
    auto restored = std::make_shared<NativeGetterPixels>();
    try {
      frame_cache_detail::Seek(history_->stream.get(), frame.fileOffset);
      restored->Transfer<true>(*history_);
    } catch (const std::runtime_error&) {
      error_ = PF_Err_INTERNAL_STRUCT_DAMAGED;
      return {};
    }
    snapshot = std::move(restored);
  }
  if(!snapshot) {
    PF_EffectWorld* world=nullptr;
    error_=extra->cb->checkout_layer_pixels(input->effect_ref,request.checkoutId,&world);
    if(error_)return {};
    struct Checkin { PF_InData* in; PF_SmartRenderExtra* extra; A_long id;
      ~Checkin(){extra->cb->checkin_layer_pixels(in->effect_ref,id);} } checkin{input,extra,request.checkoutId};
    auto acquired=std::make_shared<NativeGetterPixels>();
    acquired->opacity=request.opacity;
    if(world && world->data && world->width>0 && world->height>0) {
      acquired->width=world->width; acquired->height=world->height;
      acquired->originX=world->origin_x; acquired->originY=world->origin_y;
      AEFX_SuiteScoper<PF_WorldSuite2> suite(input,kPFWorldSuite,kPFWorldSuiteVersion2,nullptr);
      PF_PixelFormat format=PF_PixelFormat_INVALID;
      error_=suite->PF_GetPixelFormat(world,&format); if(error_)return {};
      if(format!=PF_PixelFormat_ARGB32 && format!=PF_PixelFormat_ARGB64 && format!=PF_PixelFormat_ARGB128){error_=PF_Err_BAD_CALLBACK_PARAM;return {};}
      rgba.resize(static_cast<std::size_t>(world->width)*world->height);
      const auto byte=[](double x){return static_cast<A_u_char>(std::lround(std::clamp(std::isfinite(x)?x:0.0,0.0,255.0)));};
      for(int y=0;y<world->height;++y) {
        const auto* row=reinterpret_cast<const char*>(world->data)+static_cast<std::ptrdiff_t>(y)*world->rowbytes;
        for(int x=0;x<world->width;++x){
          double a=0,r=0,g=0,b=0;
          if(format==PF_PixelFormat_ARGB32){const auto p=reinterpret_cast<const PF_Pixel*>(row)[x];a=p.alpha/255.0;r=p.red;g=p.green;b=p.blue;}
          else if(format==PF_PixelFormat_ARGB64){const auto p=reinterpret_cast<const PF_Pixel16*>(row)[x];a=p.alpha/32768.0;r=p.red*255.0/32768;g=p.green*255.0/32768;b=p.blue*255.0/32768;}
          else {const auto p=reinterpret_cast<const PF_PixelFloat*>(row)[x];a=p.alpha;r=p.red*255.0;g=p.green*255.0;b=p.blue*255.0;}
          rgba[static_cast<std::size_t>(y)*world->width+x]=a>0 ? PF_Pixel{byte(a*255),byte(r/a),byte(g/a),byte(b/a)} : PF_Pixel{0,0,0,0};
        }
      }
    }
    static_assert(sizeof(PF_Pixel)==sizeof(std::uint32_t));
    std::vector<std::uint32_t> words(rgba.size());
    if(!rgba.empty())std::memcpy(words.data(),rgba.data(),rgba.size()*sizeof(PF_Pixel));
    if(!request.projectRevision.empty() && GetterProjectRevision(input)!=request.projectRevision) {
      error_=PF_Interrupt_CANCEL;return {};
    }
    acquired->pixels=GetterPackedPixels::Pack(words);
    snapshot=acquired;
    const auto bytes = sizeof(NativeGetterPixels) + acquired->pixels.words.capacity() * sizeof(std::uint32_t);
    if (!request.cacheKey.empty()) nativeFrames.Put(request.cacheKey, snapshot, bytes + request.cacheKey.size());
    // AE supplies each checkout ID once. Preserve a compact source for rereads,
    // while allowing full-size decoded images to die with their consumers.
    constexpr std::size_t budget = 32ULL * 1024 * 1024;
    if (bytes <= budget - retainedBytes_) {
      frame.request.cachedPixels = snapshot;
      retainedBytes_ += bytes;
    } else {
      try {
        if (!history_) history_ = std::make_unique<frame_cache_detail::SceneFile>();
        if (!history_->stream) throw std::runtime_error("Cannot create getter history");
        frame_cache_detail::Seek(history_->stream.get(), 0, SEEK_END);
        frame.fileOffset = frame_cache_detail::Tell(history_->stream.get());
        acquired->Transfer<false>(*history_);
      } catch (const std::runtime_error&) {
        error_ = PF_Err_OUT_OF_MEMORY;
        return {};
      }
    }
  } else {
    const auto words=snapshot->pixels.Unpack();
    rgba.resize(words.size());
    if(!words.empty())std::memcpy(rgba.data(),words.data(),words.size()*sizeof(std::uint32_t));
  }
  auto image=std::make_shared<RuntimeImageAsset>();
  image->width=request.sample->width; image->height=request.sample->height; image->loaded=true; image->source="AE native";
  auto& out=AcquireWritableImagePixels(*image);
  out.resize(static_cast<std::size_t>(image->width)*image->height,PF_Pixel{0,0,0,0});
  GetterPixelCopyStats stats;
  const int width=snapshot->width,height=snapshot->height;
  const int ox=snapshot->originX,oy=snapshot->originY;
  if(!rgba.empty()) {
    const double sx=double(input->downsample_x.num)/input->downsample_x.den;
    const double sy=double(input->downsample_y.num)/input->downsample_y.den;
    if(sx==1.0 && sy==1.0 && snapshot->opacity==1.0) {
      const A_LRect region{ox,oy,ox+width,oy+height};
      stats=CopyGetterPixelsToComp(rgba.data(),width*sizeof(PF_Pixel),
        width,height,region,out.data(),image->width,image->height,1.0);
    } else {
      stats.left=static_cast<int>(std::clamp(std::floor(ox/sx),0.0,double(image->width)));
      stats.top=static_cast<int>(std::clamp(std::floor(oy/sy),0.0,double(image->height)));
      stats.right=static_cast<int>(std::clamp(std::ceil((ox+width)/sx),0.0,double(image->width)));
      stats.bottom=static_cast<int>(std::clamp(std::ceil((oy+height)/sy),0.0,double(image->height)));
      for(int y=stats.top;y<stats.bottom;++y)for(int x=stats.left;x<stats.right;++x){
        auto pixel=SampleGetterPixel(rgba.data(),width*sizeof(PF_Pixel),width,height,
          (x+0.5)*sx-ox-0.5,(y+0.5)*sy-oy-0.5,snapshot->opacity);
        out[static_cast<std::size_t>(y)*image->width+x]=pixel; ++stats.copied;
        stats.visible+=pixel.alpha!=0; stats.nonBlack+=pixel.red||pixel.green||pixel.blue;
      }
    }
  }
  std::ostringstream digest;digest<<std::hex<<HashGetterSparsePixels(out.data(),image->width,image->height,stats);
  frame.image=image;
  frame.fingerprint=request.sample->bindingJson+":native:"+digest.str();
  static std::atomic<unsigned> reads{0}; const unsigned n=++reads;
  if(n<=16 || n%60==0) runtime_internal::AppendEffectRuntimeDiagnostic(input,"getter-pixel-read",0,-1,-1,
    "backend=native cached="+std::to_string(reusedSnapshot)+
    " time="+std::to_string(request.sample->timeValue)+"/"+std::to_string(request.sample->timeScale)+
    " world="+std::to_string(width)+"x"+std::to_string(height)+
    " origin="+std::to_string(ox)+","+std::to_string(oy)+
    " visible="+std::to_string(stats.visible));
  return image;
}
NativeGetterScope::~NativeGetterScope(){activeNativeScope=static_cast<NativeGetterScope*>(previous_);}
std::shared_ptr<const RuntimeImageAsset> ReadNativeGetterFrame(const GetterSample& sample,std::string* fingerprint) {
  if (!activeNativeScope) return {};
  const auto binding = activeNativeScope->byBinding_.find(sample.bindingJson);
  if (binding == activeNativeScope->byBinding_.end()) return {};
  const auto frame = binding->second.find(FrameTimeKey(sample));
  if (frame == binding->second.end()) return {};
  auto image = activeNativeScope->ReadFrame(frame->second);
  if (fingerprint) *fingerprint = activeNativeScope->frames_[frame->second].fingerprint;
  return image;
}
bool HasNativeGetterBinding(const GetterSample& sample) {
  return activeNativeScope && activeNativeScope->byBinding_.count(sample.bindingJson) != 0;
}
void ClearNativeGetterFrames(){nativeFrames.Clear();}
std::string NativeGetterCacheSuffix(const GetterSample& sample) {
  // Route identity must not fetch pixels: the source-image cache can satisfy it.
  return HasNativeGetterBinding(sample) ? ":native-history-v2" : std::string();
}
} // namespace momentum
