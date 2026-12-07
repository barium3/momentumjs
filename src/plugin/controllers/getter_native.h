#pragma once
#include "controllers/getter_binding.h"
#include <unordered_map>
#include <vector>
namespace momentum {
struct RuntimeSketchBundle;
struct NativeGetterPixels;
namespace frame_cache_detail { struct SceneFile; }
struct NativeGetterRequest {
  std::string cacheKey;
  std::string projectRevision;
  std::shared_ptr<const NativeGetterPixels> cachedPixels;
  std::shared_ptr<const GetterSample> sample;
  A_long checkoutId = 0;
  PF_CheckoutResult bounds{};
  double opacity = 1.0;
};
PF_Err PrepareNativeGetterRequests(PF_InData*, PF_PreRenderExtra*,
  const RuntimeSketchBundle&, std::uintptr_t invocationKey, std::vector<NativeGetterRequest>*);
class NativeGetterScope {
 public:
  NativeGetterScope(PF_InData*, PF_SmartRenderExtra*, const std::vector<NativeGetterRequest>&);
  ~NativeGetterScope();
  PF_Err error() const { return error_; }
  NativeGetterScope(const NativeGetterScope&) = delete;
 private:
  PF_InData* input_ = nullptr;
  PF_SmartRenderExtra* extra_ = nullptr;
  std::shared_ptr<const RuntimeImageAsset> ReadFrame(std::size_t index);
  void* previous_ = nullptr;
  PF_Err error_ = PF_Err_NONE;
  struct Frame {
    NativeGetterRequest request;
    std::weak_ptr<const RuntimeImageAsset> image;
    std::string fingerprint;
    std::int64_t fileOffset = -1;
  };
  std::size_t retainedBytes_ = 0;
  std::unique_ptr<frame_cache_detail::SceneFile> history_;
  std::unordered_map<std::string, std::unordered_map<std::string, std::size_t>> byBinding_;
  std::vector<Frame> frames_;
  friend bool HasNativeGetterBinding(const GetterSample&);
  friend std::shared_ptr<const RuntimeImageAsset> ReadNativeGetterFrame(const GetterSample&, std::string*);
};
std::shared_ptr<const RuntimeImageAsset> ReadNativeGetterFrame(const GetterSample&, std::string*);
std::string NativeGetterCacheSuffix(const GetterSample&);
bool HasNativeGetterBinding(const GetterSample&);
void ClearNativeGetterFrames();
} // namespace momentum
