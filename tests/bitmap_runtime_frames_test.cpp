#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <type_traits>

#include "controllers/getter_native.h"
#include "host/sequence_data.h"
#include "rendering/bitmap/backends/cpu/renderer.h"
#include "scripting/runtime/core.h"

#ifdef __APPLE__
bool CheckMetalPixels(const momentum::bitmap::BitmapFramePlan&, const std::vector<PF_Pixel>&);
#endif

namespace {
using namespace momentum;

void Check(bool condition, const std::string& reason) {
  if (!condition) throw std::runtime_error(reason);
}

void TestNativeGetterReplay() {
  // Each simulated AE checkout can be consumed only once. Incompressible
  // frames also exercise a reread after the in-memory receipt budget fills.
  constexpr int side = 512, count = 36;
  struct Source {
    PF_EffectWorld world{};
    std::vector<PF_Pixel> pixels;
    std::array<bool, count> used{};
    int checkins = 0;
  } source;
  source.pixels.resize(side * side);
  source.world.data = source.pixels.data();
  source.world.width = source.world.height = side;
  source.world.rowbytes = side * sizeof(PF_Pixel);
  PF_SmartRenderCallbacks callbacks{};
  callbacks.checkout_layer_pixels = [](PF_ProgPtr ref, A_long id, PF_EffectWorld** result) -> PF_Err {
    auto& src = *reinterpret_cast<Source*>(ref);
    if (src.used.at(id)) return PF_Err_BAD_CALLBACK_PARAM;
    src.used[id] = true;
    for (size_t i = 0; i < src.pixels.size(); ++i)
      src.pixels[i] = {255, static_cast<A_u_char>(id), static_cast<A_u_char>(i), 0};
    *result = &src.world;
    return PF_Err_NONE;
  };
  callbacks.checkin_layer_pixels = [](PF_ProgPtr ref, A_long) -> PF_Err {
    ++reinterpret_cast<Source*>(ref)->checkins;
    return PF_Err_NONE;
  };
  static PF_WorldSuite2 worlds{};
  worlds.PF_GetPixelFormat = [](const PF_EffectWorld*, PF_PixelFormat* format) -> PF_Err {
    *format = PF_PixelFormat_ARGB32;
    return PF_Err_NONE;
  };
  SPBasicSuite basic{};
  basic.AcquireSuite = [](const char* name, int32 version, const void** suite) -> SPErr {
    if (std::string(name) != kPFWorldSuite || version != kPFWorldSuiteVersion2) return -1;
    *suite = &worlds;
    return 0;
  };
  basic.ReleaseSuite = [](const char*, int32) -> SPErr { return 0; };
  PF_InData input{};
  input.effect_ref = reinterpret_cast<PF_ProgPtr>(&source);
  input.pica_basicP = &basic;
  input.downsample_x.num = input.downsample_x.den = input.downsample_y.num = input.downsample_y.den = 1;
  PF_SmartRenderExtra extra{};
  extra.cb = &callbacks;
  std::vector<NativeGetterRequest> requests(count);
  for (int i = 0; i < count; ++i) {
    auto sample = std::make_shared<GetterSample>();
    sample->width = sample->height = side;
    sample->timeValue = requests[i].checkoutId = i;
    requests[i].sample = sample;
  }
  NativeGetterScope scope(&input, &extra, requests);
  std::weak_ptr<const RuntimeImageAsset> previous;
  std::array<std::string, count> fingerprints;
  for (int i = 0; i < count; ++i) {
    Check(previous.expired(), "getter retained a decoded frame after its consumer released it");
    auto image = ReadNativeGetterFrame(*requests[i].sample, &fingerprints[i]);
    Check(image && ReadImagePixels(*image)[17].red == i, "incorrect native source frame");
    previous = image;
  }
  for (int i = count - 1; i >= 0; --i) {
    auto sample = *requests[i].sample;
    sample.timeValue *= 2;
    sample.timeScale *= 2;
    std::string fingerprint;
    auto image = ReadNativeGetterFrame(sample, &fingerprint);
    Check(image && ReadImagePixels(*image)[17].red == i && ReadImagePixels(*image)[17].green == 17 &&
          fingerprints[i] == fingerprint, "native source did not survive a reverse reread");
  }
  Check(source.checkins == count && scope.error() == PF_Err_NONE, "incorrect native checkout lifetime");
}

// Model the host's relocatable handle for the single fixed-size v7 payload.
struct SequenceHandle {
  std::remove_pointer_t<PF_Handle> data;
  SequenceCacheData value;
  SequenceHandle() : data(reinterpret_cast<decltype(data)>(&value)) {}
};

void TestProjectSequenceSave() {
  PF_UtilCallbacks utils{};
  utils.host_new_handle = [](A_u_longlong size) -> PF_Handle {
    if (size != sizeof(SequenceCacheData)) return nullptr;
    return &(new SequenceHandle)->data;
  };
  utils.host_dispose_handle = [](PF_Handle handle) { delete reinterpret_cast<SequenceHandle*>(handle); };
  utils.host_get_handle_size = [](PF_Handle) -> A_u_longlong { return sizeof(SequenceCacheData); };
  utils.host_resize_handle = [](A_u_longlong size, PF_Handle*) -> PF_Err {
    return size == sizeof(SequenceCacheData) ? PF_Err_NONE : PF_Err_BAD_CALLBACK_PARAM;
  };

  SequenceHandle live;
  live.value = {kSequenceCacheDataMagic, kSequenceCacheDataVersion, 12345};
  for (bool hasLiveHandle : {false, true}) {
    PF_InData input{};
    input.utils = &utils;
    PF_OutData output{};
    PF_Handle original = hasLiveHandle ? &live.data : nullptr;
    input.sequence_data = original;
    Check(CopyFlattenedSequenceData(&input, &output) == PF_Err_NONE, "project save failed");
    PF_Handle saved = output.sequence_data;
    Check(saved && saved != original && input.sequence_data == original,
          "project save replaced the source sequence handle");
    const auto& snapshot = reinterpret_cast<SequenceHandle*>(saved)->value;
    Check(snapshot.magic == kSequenceCacheDataMagic && snapshot.version == 7 &&
              snapshot.liveEffectSessionId == 0,
          "saved project did not contain a session-free v7 sequence");
    Check(live.value.magic == kSequenceCacheDataMagic && live.value.version == 7 &&
              live.value.liveEffectSessionId == 12345,
          "project save modified the live sequence");

    PF_InData reopened{};
    reopened.utils = &utils;
    reopened.sequence_data = saved;
    PF_Handle fresh = nullptr;
    Check(EnsureSequenceDataHandleInitialized(&reopened, nullptr, &fresh,
                                              LiveEffectSessionMode::kCreateFresh) == PF_Err_NONE &&
              fresh == saved && snapshot.liveEffectSessionId != 0 &&
              snapshot.liveEffectSessionId != live.value.liveEffectSessionId,
          "reopening a saved sequence failed to initialize an independent live session");
    utils.host_dispose_handle(fresh);
  }
}

struct Sketch {
  explicit Sketch(std::uintptr_t key, const std::string& source) : key(key) {
    host.time_step = 1;
    host.time_scale = 30;
    output.width = output.height = 8;
    document.sourceText = source;
    document.sourceHash = std::to_string(key);
    document.hasEmbeddedSource = true;
    document.recentFrameBudgetBytes = 10 * 1024 * 1024;
  }
  bitmap::BitmapFramePlan Plan(int hostFrame, bool gpu, const std::function<bool()>& cancel = {}) {
    host.current_time = hostFrame;
    std::string error;
    long frame = 0;
    std::string hash;
    Check(PrepareEffectRuntimeDocument(&host, key, key + 1, &document, &error), error);
    Check(CaptureEffectControllerTimeline(&host, key, key + 1, &frame, &hash, &error), error);
    bitmap::BitmapFramePlan result;
    const bool ok =
        gpu ? BuildBitmapFramePlanAtCurrentTime(&host, key, key + 3, &output, &result, &error)
            : BuildBitmapCpuFramePlanAtCurrentTime(&host, key, key + 2, &output, cancel, &result, &error);
    Check(ok, error);
    return result;
  }
  std::uintptr_t key;
  RuntimeSketchBundle document;
  PF_InData host{};
  PF_LayerDef output{};
};

std::vector<PF_Pixel> Pixels(const bitmap::BitmapFramePlan& plan) {
  std::vector<PF_Pixel> result;
  std::string error;
  Check(bitmap::cpu::Render(plan, &result, {}, &error), error);
  return result;
}

void TestWorkspaceAssets() {
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / ("momentum-sketch-assets-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  Check(fs::create_directory(root), "could not create a test workspace");
  struct RemoveWorkspace {
    fs::path root;
    ~RemoveWorkspace() { std::error_code error; fs::remove_all(root, error); }
  } cleanup{root};
  const auto folder = root / fs::u8path(u8"素材 #1");
  fs::create_directory(folder);
  std::ofstream(folder / "meta.json") << R"({"color":137})";
  const auto example = fs::path(__FILE__).parent_path().parent_path() / "user/examples/img/td_1.jpg";
  fs::copy_file(example, folder / "tile.jpg");
  Sketch sketch(1050, u8R"(
    const folder = "素材 #1/";
    let data, tile;
    function preload(){data=loadJSON(folder+"meta.json");tile=loadImage(folder+"tile.jpg");}
    function setup(){createCanvas(8,8);}
    function draw(){background(data.color,tile.width>0?91:0,tile.height>0?23:0);}
  )");
  sketch.document.assetRoot = root.generic_u8string();
  const auto pixel = Pixels(sketch.Plan(0, false)).front();
  Check(pixel.red == 137 && pixel.green == 91 && pixel.blue == 23,
        "relative image or JSON failed to load from the active sketch workspace");
}

void TestClockAndCues(bool gpu) {
  Sketch clock(100, R"(function setup(){ createCanvas(8,8); }
    function draw(){ background(frameCount, Math.round(time*30), Math.round(millis)); })");
  clock.document.codeStartTime = {12, 30};
  clock.document.softCodeCues.push_back(
      {{14, 30}, "soft", "draw = function(){background(frameCount, Math.round(time*30), 240);};"});
  for (int frame : {14, 12, 15, 13, 14}) {
    const auto pixel = Pixels(clock.Plan(frame, gpu))[0];
    const int offset = frame - 12;
    Check(pixel.red == offset + 1 && pixel.green == offset &&
              pixel.blue == (offset >= 2 ? 240 : static_cast<int>(offset * 1000.0 / 30 + 0.5)),
          "clock or Soft Cue moved at host frame " + std::to_string(frame));
  }
}

void TestFractionalClockAndRestart(bool gpu) {
  Sketch clock(600, R"(function setup(){createCanvas(8,8);}
    function draw(){background(frameCount, Math.round(millis), 0);})");
  clock.host.time_step = 1001;
  clock.host.time_scale = 30000;
  constexpr int start = 12012;
  clock.document.codeStartTime = {start, 30000};
  // Halfway through the second frame, so it takes effect on the third.
  clock.document.softCodeCues.push_back(
      {{2 * start + 3 * 1001, 60000},
       "soft",
       "draw = function(){background(frameCount,Math.round(millis),120);};"});
  for (int offset : {2, 0, 3, 1}) {
    const auto pixel = Pixels(clock.Plan(start + offset * 1001, gpu))[0];
    Check(pixel.red == offset + 1 && pixel.green == std::lround(offset * 1001. / 30) &&
              pixel.blue == (offset >= 2 ? 120 : 0),
          "29.97 fps Soft Cue or segment clock shifted");
  }

  Sketch slow(700,
              "function setup(){createCanvas(8,8);frameRate(15);}"
              "function draw(){background(frameCount,Math.round(millis),0);}");
  slow.host.time_step = 1001;
  slow.host.time_scale = 30000;
  slow.document.codeStartTime = clock.document.codeStartTime;
  slow.document.softCodeCues.push_back(
      {{start + 2 * 1001, 30000},
       "soft",
       "draw = function(){background(frameCount,Math.round(millis),100);};"});
  for (int offset : {2, 0, 1}) {
    const auto pixel = Pixels(slow.Plan(start + offset * 1001, gpu))[0];
    Check(pixel.red == offset + 1 && pixel.green == std::lround(offset * 1000. / 15) &&
              pixel.blue == (offset >= 2 ? 100 : 0),
          "frameRate moved an AE Cue or changed the sketch clock");
  }

  // This is the document the host publishes at the next Restart/Hard key.
  clock.document.codeStartTime = {start + 4 * 1001, 30000};
  clock.document.sourceHash += "-restart";
  clock.document.sourceText =
      "let calls=0;function setup(){createCanvas(8,8);}"
      "function draw(){background(++calls,frameCount,Math.round(millis));}";
  clock.document.softCodeCues.clear();
  for (int offset : {1, 0, 2}) {
    const auto pixel = Pixels(clock.Plan(start + (4 + offset) * 1001, gpu))[0];
    Check(pixel.red == offset + 1 && pixel.green == offset + 1 &&
              pixel.blue == std::lround(offset * 1001. / 30),
          "Restart retained the previous segment state or clock");
  }
}

void TestStatic(bool gpu) {
  Sketch dotted(200, R"(function setup(){createCanvas(8,8);noStroke();
    fill(Math.random()*255,Math.random()*255,Math.random()*255,128);rect(0,0,4,4);})");
  Sketch blank(220, "function setup(){createCanvas(8,8);}");
  PF_Pixel first{};
  for (int frame : {0, 5, 1, 60}) {
    const auto plan = dotted.Plan(frame, gpu);
    const auto pixels = Pixels(plan);
    Check(plan.operations.size() == 1 && plan.operations.front().frame == 1 && pixels[0].alpha == 128 &&
              pixels[7].alpha == 0,
          "setup drew more than once or lost transparency");
    if (frame == 0) first = pixels[0];
    Check(pixels[0].red == first.red && pixels[0].green == first.green && pixels[0].blue == first.blue,
          "setup was reevaluated on a later seek");
    Check(Pixels(blank.Plan(frame, gpu))[0].alpha == 0, "empty setup failed");
  }
}

void TestVersions(bool gpu, bool requireDevice = false) {
  Sketch images(300, R"(function setup(){createCanvas(8,8);}
    function draw(){clear();let img=createImage(1,1);
      img.set(0,0,[255,0,0,255]); image(img,0,0);
      img.set(0,0,[0,0,255,255]); image(img,1,0);
      let pg=createGraphics(1,1);
      pg.background(0,255,0); image(pg,2,0);
      pg.background(255,0,255); image(pg,3,0);
      img.loadPixels();img.pixels[0]=99;img.pixels[1]=45;img.pixels[2]=0;
      img.updatePixels();image(img,4,0);
    })");
  const auto plan = images.Plan(0, gpu);
  const auto p = Pixels(plan);
  Check(p[0].red == 255 && p[0].blue == 0 && p[1].blue == 255 && p[1].red == 0,
        "same-frame image mutation recolored the previous draw");
  Check(p[2].green == 255 && p[2].red == 0 && p[3].red == 255 && p[3].blue == 255,
        "same-frame offscreen mutation recolored the previous draw");
  Check(p[4].red == 99 && p[4].green == 45 && p[4].blue == 0, "updatePixels changed a frozen version");
#ifdef __APPLE__
  if (gpu) {
    const bool ran = CheckMetalPixels(plan, p);
    if (requireDevice) Check(ran, "Metal device unavailable");
    if (ran) std::cout << "Metal image versions matched software pixels.\n";
  }
#endif
}

void TestCancellation() {
  Sketch sketch(500, R"(function setup(){ createCanvas(8,8); }
    function draw(){ background(frameCount, Math.round(time*30), 0); })");
  const auto oldPlan = sketch.Plan(0, false);
  auto rendering = std::async(std::launch::async, [oldPlan] { return Pixels(oldPlan).front(); });
  int checks = 0;
  bool cancelled = false;
  try {
    sketch.Plan(9, false, [&checks] { return ++checks > 3; });
  } catch (const std::runtime_error& error) {
    cancelled = std::string(error.what()) == "render-cancelled";
  }
  Check(cancelled && rendering.get().red == 1, "cancel affected an in-flight render");
  const auto resumed = Pixels(sketch.Plan(9, false))[0];
  Check(resumed.red == 10 && resumed.green == 9, "cancelled evaluator did not resume accurately");
}

void TestArchivedTrails(bool gpu) {
  Sketch trails(400, R"(let img;function setup(){createCanvas(8,8);img=createImage(1920,1080);}
    function draw(){img.set(0,0,[Math.floor(Math.random()*255),frameCount,0,96]);
      image(img,0,0,1,1,0,0,1,1);})");
  // Draws contain host-independent, deliberately unseeded random values.
  // An old frame can only match its original pixels by replaying its exact
  // archived commands (including the image contents used by each alpha blend).
  std::vector<PF_Pixel> expected;
  for (int frame = 0; frame < 12; ++frame) {
    expected.push_back(Pixels(trails.Plan(frame, gpu))[0]);
  }
  Check(expected.front().alpha > 0 && expected.back().alpha > expected.front().alpha,
        "semi-transparent source did not accumulate");
  if (!gpu) {
    int checks = 0;
    bool cancelled = false;
    try {
      trails.Plan(18, false, [&checks] { return ++checks >= 6; });
    } catch (const std::runtime_error& error) {
      cancelled = std::string(error.what()) == "render-cancelled";
    }
    Check(cancelled, "a render cancellation was lost while extending archived history");
  }
  for (int frame = 11; frame >= 0; --frame) {
    const auto actual = Pixels(trails.Plan(frame, gpu))[0];
    const auto& old = expected[frame];
    Check(actual.red == old.red && actual.green == old.green && actual.alpha == old.alpha,
          "reverse read changed random, pixels or blending at " + std::to_string(frame));
  }
}
}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2 && std::string(argv[1]) == "--metal") {
      TestVersions(true, true);
      return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--sequence-save") {
      TestProjectSequenceSave();
      return 0;
    }
    TestNativeGetterReplay();
    TestWorkspaceAssets();
    TestCancellation();
    for (bool gpu : {false, true}) {
      TestClockAndCues(gpu);
      TestFractionalClockAndRestart(gpu);
      TestStatic(gpu);
      TestVersions(gpu);
      TestArchivedTrails(gpu);
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
