#include "controllers/getter_binding.h"
#include "controllers/getter_pixels.h"
#include "controllers/getter_frame_cache.h"
#include <thread>
#include "controllers/state_hash.h"
#include "host/parameter_layout.h"
#include "host/effect/getter_ui_layout.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace {
std::uint64_t HashAllPixels(const std::vector<PF_Pixel>& pixels) {
  std::uint64_t hash = 14695981039346656037ULL;
  const auto* bytes = reinterpret_cast<const unsigned char*>(pixels.data());
  for (std::size_t i = 0; i < pixels.size() * sizeof(PF_Pixel); ++i)
    hash = (hash ^ bytes[i]) * 1099511628211ULL;
  return hash;
}

void CheckFastPixelCopy(const A_LRect& region, double opacity) {
  using namespace momentum;
  // A padded source row and transparent pixels expose row-stride and alpha
  // mistakes that a tightly packed opaque image would hide.
  const PF_Pixel source[] = {
    {255, 220, 10, 5}, {0, 130, 60, 255}, {},
    {128, 20, 170, 40}, {255, 0, 50, 200}, {}
  };
  constexpr int outputWidth = 6, outputHeight = 5;
  std::vector<PF_Pixel> actual(outputWidth * outputHeight, PF_Pixel{0, 0, 0, 0});
  std::vector<PF_Pixel> expected = actual;
  const auto stats = CopyGetterPixelsToComp(source, 3 * sizeof(PF_Pixel),
    2, 2, region, actual.data(), outputWidth, outputHeight, opacity);
  std::size_t visible = 0, nonBlack = 0;
  for (int y = 0; y < outputHeight; ++y) {
    for (int x = 0; x < outputWidth; ++x) {
      if (x >= region.left && y >= region.top && x < region.right && y < region.bottom)
        expected[y * outputWidth + x] = SampleGetterPixel(source,
          3 * sizeof(PF_Pixel), 2, 2, x - region.left, y - region.top, opacity);
      const PF_Pixel& pixel = expected[y * outputWidth + x];
      visible += pixel.alpha != 0;
      nonBlack += pixel.red != 0 || pixel.green != 0 || pixel.blue != 0;
    }
  }
  const auto* a = reinterpret_cast<const unsigned char*>(actual.data());
  const auto* b = reinterpret_cast<const unsigned char*>(expected.data());
  for (std::size_t i = 0; i < actual.size() * sizeof(PF_Pixel); ++i) assert(a[i] == b[i]);
  assert(stats.visible == visible && stats.nonBlack == nonBlack);
  assert(HashGetterSparsePixels(actual.data(), outputWidth, outputHeight, stats) == HashAllPixels(expected));
}
} // namespace

int main() {
  using namespace momentum;
  // Pinning must survive LRU eviction and explicit purge between PreRender
  // and SmartRender; neither event may force an undeclared host checkout.
  GetterFrameCache<int> frames(8);
  frames.Put("source-A:revision-1:frame-0",std::make_shared<const int>(17),4);
  auto pinned=frames.Find("source-A:revision-1:frame-0");
  assert(pinned && *pinned==17);
  assert(!frames.Find("source-A:revision-2:frame-0"));
  assert(!frames.Find("source-B:revision-1:frame-0"));
  frames.Put("1",std::make_shared<const int>(18),4);
  frames.Put("2",std::make_shared<const int>(19),4);
  assert(!frames.Find("source-A:revision-1:frame-0") && *pinned==17);
  auto second=frames.Find("1");
  frames.Put("3",std::make_shared<const int>(20),4);
  assert(!frames.Find("2") && frames.Find("1"));
  std::thread purge([&]{frames.Clear();});purge.join();
  assert(*pinned==17 && *second==18 && !frames.Find("1"));
  frames.Put("oversized",std::make_shared<const int>(21),9);
  assert(!frames.Find("oversized"));

  // Cold playback requests one new source frame per step, while pinned
  // history can serve an arbitrary later replay without new dependencies.
  GetterFrameCache<int> playback(4096);
  unsigned dependencies=0;
  for(int target=0;target<300;++target) {
    for(int t=0;t<target;++t)assert(playback.Find(std::to_string(t)));
    ++dependencies;
    playback.Put(std::to_string(target),std::make_shared<const int>(target),4);
  }
  assert(dependencies==300);
  for(int t=299;t>=0;--t)assert(*playback.Find(std::to_string(t))==t);

  // Compression must be lossless for transparent, antialiased and noisy data.
  std::vector<std::uint32_t> solid(392*584,0xff102030);
  auto packed=GetterPackedPixels::Pack(solid);
  assert(packed.runs && packed.words.size()==2 && packed.Unpack()==solid);
  for(auto pixels : std::vector<std::vector<std::uint32_t>>{
      {},{0},{0,0,0,0},{0,0,0x80123456,0x80123456,0xffffffff,0},
      {1,2,3,4,5,6,7,8}}) {
    const auto encoded=GetterPackedPixels::Pack(pixels);
    assert(encoded.Unpack()==pixels && encoded.words.size()<=pixels.size());
  }
  assert(!GetterPackedPixels::Pack({1,2,3,4,5,6}).runs);

  ControllerPoolState previous, next;
  next.pixelGetters[0].fingerprint = "new-source-frame";
  next.propertyGetters[0].fingerprint = "new-property-value";
  assert(BuildControllerStateHash(previous) != BuildControllerStateHash(next));
  assert(BuildControllerStateHash(previous, false) == BuildControllerStateHash(next, false));
  next.sliders[0].value += 1;
  assert(BuildControllerStateHash(previous, false) != BuildControllerStateHash(next, false));
  // AE remaps reordered streams by disk ID; existing disk IDs stay stable.
  static_assert(PARAM_CODE_COMMIT == 132 && PARAM_DEFAULT_CODE == 133);
  static_assert(kCodeSnapshotParamDiskId == 116 && kDefaultCodeParamDiskId == 118);
  static_assert(GetterParamIndex(0) == 11 && GetterParamDiskId(0) == 121);
  static_assert(GetterParamIndex(1) == 19 && GetterParamDiskId(1) == 122);
  static_assert(ControllerSliderParamDiskId(1) == 11);
  static_assert(GetterSlotFromParamIndex(GetterParamIndex(5)) == 5);
  static_assert(PARAM_RETIRED_CONTROLLER_PANEL == 134 && PARAM_NATIVE_GETTER_BASE == 135 && PARAM_COUNT == 151);
  static_assert(kRetiredControllerPanelParamDiskId > GetterParamDiskId(kGetterSlotCount - 1));
  // Topic-only sources must not paint or intercept AE's native title,
  // stopwatch, keyframe controls, or neighbouring rows.
  PF_EffectWindowInfo area{};
  PF_Point point{};
  // The separate getter control row uses the same host frame and margin as
  // Edit Code, while leaving the native title/stopwatch row untouched.
  area.current_frame.left = 100; area.current_frame.top = 40;
  area.current_frame.right = 500; area.current_frame.bottom = 68;
  auto pixelControl = LayoutGetterControl(area, true);
  auto propertyControl = LayoutGetterControl(area, false);
  assert(pixelControl.count == 2 && propertyControl.count == 1);
  assert(pixelControl.fields[0].left == 102 && pixelControl.fields[0].top == 42);
  assert(pixelControl.fields[1].left + pixelControl.fields[1].width == 498);
  assert(propertyControl.fields[0].left == 102 && propertyControl.fields[0].width == 396);
  point.h = 300; point.v = 35;
  assert(pixelControl.Hit(point) == -1 && propertyControl.Hit(point) == -1);
  point.h = 150; point.v = 50;
  assert(pixelControl.Hit(point) == 0 && propertyControl.Hit(point) == 0);
  point.h = 400;
  assert(pixelControl.Hit(point) == 1 && propertyControl.Hit(point) == 0);
  assert(propertyControl.propertyName.height == 0);
  area.current_frame.bottom = area.current_frame.top + kBoundPropertyGetterHeight;
  propertyControl = LayoutGetterControl(area, false);
  assert(propertyControl.propertyName.top - (propertyControl.fields[0].top + propertyControl.fields[0].height) == kGetterSummaryGap);
  assert(propertyControl.location.top > propertyControl.propertyName.top);
  assert(propertyControl.location.top + propertyControl.location.height <= area.current_frame.bottom);
  point.h = 150; point.v = static_cast<A_short>(propertyControl.propertyName.top + 2);
  assert(propertyControl.Hit(point) == -1);
  area.current_frame.right = area.current_frame.left + 94;
  propertyControl = LayoutGetterControl(area, false);
  assert(propertyControl.fields[0].width == 90 && propertyControl.location.width == 90);
  GetterBinding binding;
  assert(ParseGetterBinding("", &binding) && binding.compId == 0);
  const std::string json = R"({"version":1,"compId":12,"layerId":34,"streamId":56,"ownerCompId":78,"ownerLayerId":90,"comp":"合成","layer":"Layer","type":"path","propertyPath":"Path","path":[{"index":1,"matchName":"ADBE Root Vectors Group","name":"Contents","indexed":false}]})";
  assert(ParseGetterBinding(json, &binding));
  assert(binding.compId == 12 && binding.layerId == 34 && binding.streamId == 56 && binding.hasStreamId);
  for (const auto id : {"-2147483648", "-1", "0", "2147483647"}) {
    GetterBinding signedBinding;
    assert(ParseGetterBinding(std::string("{\"version\":1,\"compId\":12,\"streamId\":")+id+"}",&signedBinding));
    assert(signedBinding.hasStreamId && signedBinding.streamId == std::stol(id));
    GetterBinding cached;
    assert(ParseGetterBinding(std::string("{\"version\":1,\"compId\":12,\"streamId\":")+id+"}",&cached));
    assert(cached.hasStreamId && cached.streamId == signedBinding.streamId);
  }
  for (const auto id : {"-2147483649", "2147483648", "0.5", "null", "\"12\""}) {
    GetterBinding invalid;
    assert(!ParseGetterBinding(std::string("{\"version\":1,\"compId\":12,\"streamId\":")+id+"}",&invalid));
  }
  const std::string indexed = R"({"version":1,"compId":12,"streamId":0,"path":[{"index":1,"matchName":"ADBE Vector Shape - Group","name":"Target","indexed":true}])";
  GetterBinding scoped;
  assert(ParseGetterBinding(indexed + R"(,"pathStreamIds":[-9]})", &scoped));
  assert(scoped.path.size() == 1 && scoped.path.front().streamId == -9);
  assert(ParseGetterBinding(indexed + "}", &scoped) && scoped.path.front().streamId == 0);
  assert(!ParseGetterBinding(indexed + R"(,"pathStreamIds":[]})", &scoped));
  assert(!ParseGetterBinding(indexed + R"(,"pathStreamIds":[2147483648]})", &scoped));
  GetterBinding legacy;
  assert(ParseGetterBinding("{\"version\":1,\"compId\":12}",&legacy) && !legacy.hasStreamId);
  assert(legacy.relayLayerId == 0 && !legacy.NeedsPixelRelay());
  std::string old = R"( {"version":1,"type":"pixels","compId":12,"layerId":23,"layer":"图层","ownerLayerId":7,"future":{"k":true}} )";
  assert(ParseGetterBinding(old, &legacy) && legacy.NeedsPixelRelay());
  assert(SetGetterRelayLayerId(&old, 42));
  assert(ParseGetterBinding(old, &legacy) && !legacy.NeedsPixelRelay());
  assert(legacy.relayLayerId == 42 && legacy.layerId == 23 && legacy.compId == 12);
  assert(legacy.ownerLayerId == 7 && legacy.layerName == "图层" && old.find("\"future\":{\"k\":true}") != std::string::npos);
  assert(SetGetterRelayLayerId(&old, 60) && old.find("42") == std::string::npos);
  assert(!SetGetterRelayLayerId(&old, 0));
  assert(ParseGetterBinding(R"({"version":1,"type":"pixels","compId":12})", &legacy) && !legacy.NeedsPixelRelay());
  assert(ParseGetterBinding(R"({"version":1,"type":"scalar","compId":12,"layerId":23})", &legacy) && !legacy.NeedsPixelRelay());
  GetterBinding relayBinding;
  assert(ParseGetterBinding(R"({"version":1,"compId":12,"layerId":23,"relayLayerId":42})",&relayBinding));
  assert(relayBinding.layerId == 23 && relayBinding.relayLayerId == 42);
  assert(binding.ownerCompId == 78 && binding.ownerLayerId == 90);
  assert(binding.compName == "合成" && binding.path.size() == 1);
  binding.path[0].name = "user mutation";
  assert(ParseGetterBinding(json, &binding) && binding.path[0].name == "Contents");
  assert(GetterJsonString(u8"a\u2028b\u2029") == "\"a\\u2028b\\u2029\"");
  assert(!ParseGetterBinding(json + std::string(1, '\0') + "trailing", &binding));
  assert(!binding.compId);
  assert(!ParseGetterBinding("{broken", &binding));
  assert(!ParseGetterBinding(R"({"version":2,"compId":1})", &binding));
  assert(!ParseGetterBinding(R"({"version":1,"compId":-1})", &binding));
  assert(!ParseGetterBinding(R"({"version":1,"compId":1,"path":[{}]})", &binding));
  assert(!ParseGetterBinding(std::string(65537, 'x'), &binding));
  assert(GetterJsonString("\"\\\n") == "\"\\\"\\\\\\u000a\"");
  // A transparent blue neighbor must not tint the red edge.
  const PF_Pixel image[] = {{255,255,0,0}, {0,0,0,255}, {255,0,255,0}, {255,0,0,255}};
  auto pixel = SampleGetterPixel(image, 2 * sizeof(PF_Pixel), 2, 2, 0.5, 0, 1);
  assert(pixel.alpha == 128 && pixel.red == 255 && pixel.blue == 0);
  pixel = SampleGetterPixel(image, 2 * sizeof(PF_Pixel), 2, 2, 0, 1, 0.5);
  assert(pixel.alpha == 128 && pixel.green == 255);
  pixel = SampleGetterPixel(image, 2 * sizeof(PF_Pixel), 2, 2, 0, 1, 0.0);
  assert(pixel.alpha == 0 && pixel.green == 0);
  pixel = SampleGetterPixel(image, 2 * sizeof(PF_Pixel), 2, 2, -0.5, 0, 1);
  assert(pixel.alpha == 128 && pixel.red == 255);
  assert(SampleGetterPixel(image, 8, 2, 2, 1e100, 0, 1).alpha == 0);
  assert(SampleGetterPixel(image, 8, 2, 2, std::numeric_limits<double>::quiet_NaN(), 0, 1).alpha == 0);
  const PF_Pixel padded[] = {{255,255,0,0}, {}, {}, {255,0,255,0}, {}, {}};
  assert(SampleGetterPixel(padded, 3 * sizeof(PF_Pixel), 1, 2, 0, 1, 1).green == 255);
  {
    // A cropped layer world starts at (3,2) in layer space. The live
    // transform maps it to (1,4) in comp space, preserving padded rows.
    std::vector<PF_Pixel> dest(7 * 7);
    const A_LRect region{3,2,4,4};
    const auto coverage = TransformGetterPixelsToComp(padded, 3 * sizeof(PF_Pixel),
      1, 2, region, dest.data(), 7, 7, .5, {1,0,0,1,-2,2});
    assert(coverage.visible == 2 && dest[4 * 7 + 1].alpha == 128 && dest[5 * 7 + 1].green == 255);
    assert(TransformGetterPixelsToComp(padded, 3 * sizeof(PF_Pixel),
      1, 2, region, dest.data(), 7, 7, 1, {0,0,0,1,0,0}).copied == 0);
  }
  {
    // A 90-degree rotation of an 8x4 solid puts every covered sample
    // exactly on a pixel center, including the edges at 50% opacity.
    const double cosine = std::cos(std::acos(-1.0) / 2.0);
    std::vector<PF_Pixel> solid(8 * 4, PF_Pixel{255, 0, 255, 0});
    std::vector<PF_Pixel> dest(64 * 64);
    TransformGetterPixelsToComp(solid.data(), 8 * sizeof(PF_Pixel), 8, 4, {0,0,8,4},
      dest.data(), 64, 64, .5, {cosine,1,-1,cosine,30,16});
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
      const bool covered = 26 <= x && x < 30 && 16 <= y && y < 24;
      const auto& pixel = dest[y * 64 + x];
      assert(pixel.alpha == (covered ? 128 : 0));
      assert(pixel.green == (covered ? 255 : 0));
    }
    // These are AE's actual translated positions at 0.5 s and 0.8 s.
    // The host rounds the rasterized edge before applying layer opacity.
    for (double tx : {29.998392428399459, 35.99919398638545}) {
      std::fill(dest.begin(),dest.end(),PF_Pixel{});
      TransformGetterPixelsToComp(solid.data(), 8 * sizeof(PF_Pixel), 8, 4, {0,0,8,4},
        dest.data(), 64, 64, .5, {cosine,1,-1,cosine,tx,16});
      const int right = static_cast<int>(std::lround(tx));
      for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) {
        const bool covered = right - 4 <= x && x < right && 16 <= y && y < 24;
        assert(dest[y * 64 + x].alpha == (covered ? 128 : 0));
      }
    }
  }
  A_LRect region{};
  region.left = 2; region.top = 1; region.right = 4; region.bottom = 3;
  CheckFastPixelCopy(region, 1.0);
  CheckFastPixelCopy(region, 0.5);
  CheckFastPixelCopy(region, 0.0);
  region.left = -1; region.top = -1; region.right = 1; region.bottom = 1;
  CheckFastPixelCopy(region, 0.5);
  region.left = 8; region.top = 6; region.right = 10; region.bottom = 8;
  CheckFastPixelCopy(region, 1.0);
  // AE can represent a fully transparent source as no world or a 1x1 world.
  // Both must yield identical full-size pixels and change fingerprints.
  std::vector<PF_Pixel> emptyWorld(12, PF_Pixel{0,0,0,0});
  std::vector<PF_Pixel> transparentWorld = emptyWorld;
  A_LRect emptyRegion{};
  auto emptyStats = CopyGetterPixelsToComp(nullptr, 0, 0, 0, emptyRegion,
    emptyWorld.data(), 4, 3, 1.0);
  const PF_Pixel transparent{0,120,80,50};
  A_LRect onePixelRegion{}; onePixelRegion.right = onePixelRegion.bottom = 1;
  auto transparentStats = CopyGetterPixelsToComp(&transparent, sizeof(PF_Pixel), 1, 1,
    onePixelRegion, transparentWorld.data(), 4, 3, 1.0);
  assert(emptyStats.visible == 0 && transparentStats.visible == 0);
  assert(HashGetterSparsePixels(emptyWorld.data(),4,3,emptyStats) == HashAllPixels(transparentWorld));
  assert(HashGetterSparsePixels(transparentWorld.data(),4,3,transparentStats) == HashAllPixels(emptyWorld));
  std::cout << "Getter binding, saved parameter IDs and pixel copy checks passed.\n";
}
