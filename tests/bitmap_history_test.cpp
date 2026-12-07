#include <algorithm>
#include <future>
#include <iostream>
#include <stdexcept>
#include <unordered_set>

#include "scripting/runtime/frame_cache.h"

namespace {
using namespace momentum;
constexpr size_t budget = 10 * 1024 * 1024;
constexpr int width = 1920, height = 1080;

void Check(bool condition, const std::string& reason) {
  if (!condition) throw std::runtime_error(reason);
}

RuntimeImageAsset FullImage() {
  RuntimeImageAsset image;
  image.id = 1;
  image.width = width;
  image.height = height;
  image.loaded = true;
  ReplaceImagePixels(&image, std::vector<PF_Pixel>(width * height, PF_Pixel{128, 1, 0, 4}));
  return image;
}

void CheckSharedBudget() {
  FrameHistory history;
  ScenePayload scene;
  scene.imageAssets.emplace(1, FullImage());
  bitmap::BitmapDrawPlan plan;
  plan.scene = scene;
  std::string error;
  for (int frame = 1; frame <= 12; ++frame) {
    Check(history.Store(frame, scene, nullptr, budget, &error), error);
    history.CachePlan(frame, plan, budget);
  }
  Check(history.ResidentBytes() >= width * height * sizeof(PF_Pixel), "decoded bytes were omitted");
  Check(history.ResidentBytes() <= budget && history.Plan(1) && history.Plan(12),
        "one shared image was charged repeatedly");
}

void CheckSpilledVersions() {
  FrameHistory history;
  RuntimeImageAsset image = FullImage();
  int nextImageId = 3;
  std::string error;
  std::shared_ptr<const ScenePayload> pinned;
  size_t maxResidentBytes = 0;
  for (int frame = 1; frame <= 12; ++frame) {
    auto& pixels = AcquireWritableImagePixels(image);
    pixels.front().red = static_cast<A_u_char>(frame);
    pixels.back().blue = static_cast<A_u_char>(frame + 10);
    ++image.version;
    ScenePayload nested;
    const int imageKey = CaptureSceneImage(nested, image, nextImageId);
    SceneCommand sample;
    sample.type = "image";
    sample.imageId = imageKey;
    nested.commands.push_back(sample);

    RuntimeImageAsset surface;
    surface.id = 2;
    surface.sceneBacked = true;
    surface.sceneSource = std::make_shared<ScenePayload>(std::move(nested));
    ScenePayload scene;
    scene.canvasWidth = width;
    scene.canvasHeight = height;
    SceneCommand command;
    command.type = "image";
    command.imageId = CaptureSceneImage(scene, surface, nextImageId);
    command.maskImageId = CaptureSceneImage(scene, image, nextImageId);
    command.imageHasTint = true;
    command.imageTint = PF_Pixel{64, 0, 7, 0};
    command.transform.tx = frame;
    scene.commands.push_back(command);
    bitmap::BitmapDrawPlan plan;
    plan.scene = scene;
    Check(history.Store(frame, scene, nullptr, budget, &error), error);
    history.CachePlan(frame, plan, budget);
    maxResidentBytes = std::max(maxResidentBytes, history.ResidentBytes());
    Check(maxResidentBytes <= budget, "resident pixel history exceeded 10 MiB");
    if (frame == 1) pinned = history.Read(1, &error);
  }

  Check(pinned && !history.Plan(1) && history.Plan(12), "expected oldest plan to be evicted");
  for (int frame = 12; frame >= 1; --frame) {
    const auto scene = history.Read(frame, &error);
    Check(scene && scene->canvasWidth == width && scene->canvasHeight == height, error);
    const auto& command = scene->commands.at(0);
    const auto& surface = scene->imageAssets.at(command.imageId);
    const auto& nested = *surface.sceneSource;
    const auto& image = nested.imageAssets.at(nested.commands.at(0).imageId);
    const auto& mask = scene->imageAssets.at(command.maskImageId);
    Check(command.imageHasTint && command.imageTint.alpha == 64 && command.transform.tx == frame,
          "restored drawing command differs");
    Check(image.pixelBuffer == mask.pixelBuffer, "nested surface and mask lost shared pixels");
    Check(ReadImagePixels(image).front().red == frame && ReadImagePixels(image).front().alpha == 128 &&
              ReadImagePixels(image).back().blue == frame + 10,
          "restored frame pixels differ");
    Check(history.ResidentBytes() <= budget, "a reverse read exceeded the retained budget");
  }

  // A self-contained plan can hold twelve exact versions at once even when
  // its evaluator retains only the last frame. Measure distinct allocations.
  std::vector<std::shared_ptr<const ScenePayload>> replay;
  std::unordered_set<const RuntimeImagePixelBuffer*> buffers;
  size_t inFlightPixelBytes = 0;
  for (int frame = 1; frame <= 12; ++frame) {
    replay.push_back(history.Read(frame, &error));
    Check(bool(replay.back()), error);
    const auto& buffer = replay.back()->imageAssets.at(1).pixelBuffer;
    if (buffers.insert(buffer.get()).second)
      inFlightPixelBytes += buffer->values.capacity() * sizeof(PF_Pixel);
  }
  Check(buffers.size() == 12 && inFlightPixelBytes >= 12ULL * width * height * sizeof(PF_Pixel),
        "in-flight replay lost image versions");
  std::cout << "Retained history peak " << maxResidentBytes << " bytes; retained after reverse replay "
            << history.ResidentBytes() << " bytes; twelve pinned pixel buffers " << inFlightPixelBytes
            << " bytes.\n";

  auto render = std::async(std::launch::async,
                           [pinned] { return ReadImagePixels(pinned->imageAssets.at(1)).front().red; });
  history.EraseFrom(1);
  Check(!history.Contains(1) && history.ResidentBytes() == 0 && render.get() == 1,
        "invalidating history freed an in-flight render's input");
}

void CheckEvictedSoleOwner() {
  FrameHistory history;
  RuntimeImageAsset image = FullImage();
  std::string error;
  for (int frame = 1; frame <= 3; ++frame) {
    AcquireWritableImagePixels(image).front().blue = static_cast<A_u_char>(frame);
    ScenePayload scene;
    scene.imageAssets.emplace(1, image);
    Check(history.Store(frame, scene, nullptr, 1, &error), error);
  }
  for (int frame = 3; frame >= 1; --frame) {
    const auto scene = history.Read(frame, &error);
    Check(scene && ReadImagePixels(scene->imageAssets.at(1)).front().blue == frame,
          "editing the sole live JS image invalidated an archived version");
  }
}

void CheckArchiveInvalidation() {
  RuntimeImageAsset image = FullImage();
  FrameHistory history;
  std::string error;
  auto store = [&](int frame) {
    ScenePayload scene;
    scene.imageAssets.emplace(1, image);
    Check(history.Store(frame, scene, nullptr, 1, &error), error);
  };
  for (int frame = 1; frame <= 12; ++frame) store(frame);
  const auto pixelBytes = ReadImagePixels(image).size() * sizeof(PF_Pixel);
  Check(history.ArchiveBytes() >= pixelBytes && history.ArchiveBytes() < pixelBytes + 8192,
        "a shared image was serialized more than once");
  const auto first = history.Read(1, &error);
  for (int edit = 1; edit <= 3; ++edit) {
    history.EraseFrom(2);
    Check(history.ArchiveBytes() < pixelBytes + 8192, "obsolete bytes accumulated after a timeline edit");
    AcquireWritableImagePixels(image).front().green = static_cast<A_u_char>(edit);
    ++image.version;
    for (int frame = 2; frame <= 4; ++frame) store(frame);
    const auto last = history.Read(4, &error);
    Check(last && ReadImagePixels(last->imageAssets.at(1)).front().green == edit,
          "new archive record referenced a truncated image version");
    Check(history.ArchiveBytes() < pixelBytes * 2 + 8192, "repeated edits grew the archive");
  }
  Check(first && ReadImagePixels(first->imageAssets.at(1)).front().green == 0,
        "a timeline edit changed a pinned old frame");
  history.EraseFrom(1);
  Check(history.ArchiveBytes() == 0, "cleared history kept the spool file");
}

void CheckSameFrameVersions() {
  RuntimeImageAsset image = FullImage();
  ScenePayload scene;
  int nextImageId = 2;
  const int first = CaptureSceneImage(scene, image, nextImageId);
  AcquireWritableImagePixels(image).front().red = 254;
  ++image.version;
  const int second = CaptureSceneImage(scene, image, nextImageId);
  Check(first != second && CaptureSceneImage(scene, image, nextImageId) == second,
        "a command lost its frozen image version");
  Check(ReadImagePixels(scene.imageAssets.at(first)).front().red == 1 &&
            ReadImagePixels(scene.imageAssets.at(second)).front().red == 254,
        "version pixels differ");
}
}  // namespace

int main() {
  try {
    CheckSharedBudget();
    CheckSpilledVersions();
    CheckSameFrameVersions();
    CheckEvictedSoleOwner();
    CheckArchiveInvalidation();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
