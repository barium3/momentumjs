#include "scripting/runtime/frame_cache.h"

#include <algorithm>
#include <list>
#include <unordered_map>

#include "scripting/runtime/scene_archive.h"

namespace momentum {
namespace {
using frame_cache_detail::Offset;
using frame_cache_detail::SceneArchive;
using frame_cache_detail::SceneFile;

size_t StringBytes(const std::string& s) {
  // Short strings keep their bytes inside the already counted std::string.
  const auto bytes = reinterpret_cast<std::uintptr_t>(s.data());
  const auto object = reinterpret_cast<std::uintptr_t>(&s);
  return bytes >= object && bytes - object < sizeof(s) ? 0 : s.capacity() + 1;
}
template <class T>
size_t VectorBytes(const std::vector<T>& v) {
  return v.capacity() * sizeof(T);
}
size_t VertexBytes(const VertexSpec& v) { return StringBytes(v.x.mode) + StringBytes(v.y.mode); }
size_t CommandBytes(const SceneCommand& c) {
  size_t bytes = StringBytes(c.type) + StringBytes(c.filterKind) + StringBytes(c.text) +
                 StringBytes(c.fontName) + StringBytes(c.fontPath) + StringBytes(c.fontSourceKind) +
                 StringBytes(c.textStyle) + StringBytes(c.textWrap);
  for (const auto* scalar : {&c.x, &c.y, &c.width, &c.height, &c.x1, &c.y1, &c.x2, &c.y2})
    bytes += StringBytes(scalar->mode);
  bytes += VectorBytes(c.vertices) + VectorBytes(c.contours) + VectorBytes(c.path.subpaths);
  for (const auto& v : c.vertices) bytes += VertexBytes(v);
  for (const auto& contour : c.contours) {
    bytes += VectorBytes(contour);
    for (const auto& v : contour) bytes += VertexBytes(v);
  }
  for (const auto& path : c.path.subpaths) {
    bytes += VectorBytes(path.segments);
    for (const auto& s : path.segments)
      bytes += VertexBytes(s.point) + VertexBytes(s.control1) + VertexBytes(s.control2);
  }
  return bytes;
}
size_t ControllerBytes(const ControllerPoolState& state) {
  size_t bytes = sizeof(state) + StringBytes(state.stateHash);
  for (const auto* samples : {&state.pixelGetters, &state.propertyGetters}) {
    for (const auto& s : *samples)
      bytes += StringBytes(s.infoJson) + StringBytes(s.valueJson) + StringBytes(s.fingerprint) +
               StringBytes(s.dependencyStamp) + StringBytes(s.bindingJson);
  }
  return bytes;
}

// Different frames, snapshots, and draw plans may all hold the same source or
// pixel buffer. Charge the allocation when the first cache owner retains it.
struct ResidentUsage {
  size_t bytes = 0;
  std::unordered_map<const void*, size_t> owners;
  void Charge(size_t size, bool add) {
    if (add)
      bytes += size;
    else
      bytes -= size;
  }
  bool Visit(const void* identity, bool add) {
    if (add) return ++owners[identity] == 1;
    auto it = owners.find(identity);
    if (--it->second != 0) return false;
    owners.erase(it);
    return true;
  }
  void Scene(const ScenePayload& scene, bool add) {
    size_t size = VectorBytes(scene.commands) + scene.imageAssets.bucket_count() * sizeof(void*);
    for (const auto& c : scene.commands) size += CommandBytes(c);
    for (const auto& entry : scene.imageAssets) {
      const auto& a = entry.second;
      size += sizeof(entry) + sizeof(void*) + StringBytes(a.path) + StringBytes(a.source) +
              StringBytes(a.loadError);
      if (a.pixelBuffer && Visit(a.pixelBuffer.get(), add))
        Charge(sizeof(RuntimeImagePixelBuffer) + VectorBytes(a.pixelBuffer->values), add);
      if (a.sceneSource && Visit(a.sceneSource.get(), add)) {
        Charge(sizeof(ScenePayload), add);
        Scene(*a.sceneSource, add);
      }
    }
    Charge(size, add);
  }
  void Plan(const bitmap::BitmapDrawPlan& p, bool add) {
    Scene(p.scene, add);
    Charge(sizeof(p) + VectorBytes(p.fillTriangles) + VectorBytes(p.boundaryEdges) +
               VectorBytes(p.strokeTriangles) + VectorBytes(p.strokeBoundaryEdges) +
               VectorBytes(p.pathFills) + VectorBytes(p.pathFillContours) +
               VectorBytes(p.pathFillVertices) + VectorBytes(p.imageDraws) + VectorBytes(p.filterPasses) +
               VectorBytes(p.maskPasses) + VectorBytes(p.drawBatches),
           add);
  }
};
}  // namespace

struct FrameHistory::Storage {
  struct Entry {
    std::shared_ptr<const ScenePayload> scene;
    std::unique_ptr<ControllerPoolState> controllers;
    std::unique_ptr<bitmap::BitmapDrawPlan> plan;
    Offset offset = -1;
    Offset end = 0;
    std::list<long>::iterator order;
  };
  std::unordered_map<long, Entry> entries;
  std::list<long> resident;
  ResidentUsage usage;
  std::unique_ptr<SceneFile> spool;

  void DropPlan(Entry& entry) {
    if (!entry.plan) return;
    usage.Plan(*entry.plan, false);
    entry.plan.reset();
  }
  void DropResident(Entry& entry) {
    if (!entry.scene) return;
    DropPlan(entry);
    if (entry.controllers) {
      usage.Charge(ControllerBytes(*entry.controllers), false);
      entry.controllers.reset();
    }
    usage.Scene(*entry.scene, false);
    usage.Charge(sizeof(ScenePayload), false);
    entry.scene.reset();
    resident.erase(entry.order);
  }
  void Spill(Entry& entry) {
    if (entry.offset < 0) {
      if (!spool) spool = std::make_unique<SceneFile>();
      SceneArchive<false> write(*spool);
      FILE* file = spool->stream.get();
      frame_cache_detail::Seek(file, 0, SEEK_END);
      const auto start = frame_cache_detail::Tell(file);
      write(*entry.scene);
      if (std::fflush(file)) throw std::runtime_error("Cannot flush the temporary Bitmap history.");
      entry.end = frame_cache_detail::Tell(file);
      spool->size = entry.end;
      entry.offset = start;
    }
    DropResident(entry);
  }
};

FrameHistory::FrameHistory() = default;
FrameHistory::~FrameHistory() = default;
FrameHistory::FrameHistory(FrameHistory&&) noexcept = default;
FrameHistory& FrameHistory::operator=(FrameHistory&&) noexcept = default;

bool FrameHistory::Store(long frame, const ScenePayload& scene, const ControllerPoolState* controllers,
                         size_t budget, std::string* error) {
  if (!storage_) storage_ = std::make_unique<Storage>();
  auto& s = *storage_;
  auto& entry = s.entries[frame];
  s.DropResident(entry);
  entry.offset = -1;
  entry.end = 0;
  entry.scene = std::make_shared<ScenePayload>(scene);
  s.resident.push_back(frame);
  entry.order = std::prev(s.resident.end());
  s.usage.Charge(sizeof(ScenePayload), true);
  s.usage.Scene(*entry.scene, true);
  if (controllers) {
    entry.controllers = std::make_unique<ControllerPoolState>(*controllers);
    s.usage.Charge(ControllerBytes(*entry.controllers), true);
  }
  try {
    while (s.usage.bytes > budget && !s.resident.empty()) s.Spill(s.entries.at(s.resident.front()));
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return false;
  }
  return true;
}

std::shared_ptr<const ScenePayload> FrameHistory::Read(long frame, std::string* error) const {
  if (!Contains(frame)) {
    if (error) *error = "Missing Bitmap frame history.";
    return {};
  }
  auto& entry = storage_->entries.at(frame);
  if (entry.scene) return entry.scene;
  try {
    SceneArchive<true> read(*storage_->spool);
    frame_cache_detail::Seek(storage_->spool->stream.get(), entry.offset);
    auto scene = std::make_shared<ScenePayload>();
    read(*scene);
    return scene;
  } catch (const std::exception& exception) {
    if (error) *error = exception.what();
    return {};
  }
}
const ControllerPoolState* FrameHistory::Controllers(long frame) const {
  return Contains(frame) ? storage_->entries.at(frame).controllers.get() : nullptr;
}
const bitmap::BitmapDrawPlan* FrameHistory::Plan(long frame) const {
  return Contains(frame) ? storage_->entries.at(frame).plan.get() : nullptr;
}
void FrameHistory::CachePlan(long frame, const bitmap::BitmapDrawPlan& plan, size_t budget) {
  if (!Contains(frame)) return;
  auto& s = *storage_;
  auto& entry = s.entries.at(frame);
  if (!entry.scene || entry.plan) return;
  auto retained = std::make_unique<bitmap::BitmapDrawPlan>(plan);
  s.usage.Plan(*retained, true);
  if (s.usage.bytes <= budget)
    entry.plan = std::move(retained);
  else
    s.usage.Plan(*retained, false);
}
void FrameHistory::ClearPlans() {
  if (storage_)
    for (long frame : storage_->resident) storage_->DropPlan(storage_->entries.at(frame));
}
void FrameHistory::EraseFrom(long firstFrame) {
  if (!storage_) return;
  if (firstFrame <= 1) {
    storage_.reset();
    return;
  }
  Offset retainedEnd = 0;
  for (auto it = storage_->entries.begin(); it != storage_->entries.end();) {
    if (it->first < firstFrame) {
      retainedEnd = std::max(retainedEnd, it->second.end);
      ++it;
      continue;
    }
    storage_->DropResident(it->second);
    it = storage_->entries.erase(it);
  }
  if (storage_->spool) {
    if (retainedEnd)
      storage_->spool->DiscardTail(retainedEnd);
    else
      storage_->spool.reset();
  }
}
bool FrameHistory::Contains(long frame) const { return storage_ && storage_->entries.count(frame); }
size_t FrameHistory::ResidentBytes() const { return storage_ ? storage_->usage.bytes : 0; }

std::uint64_t FrameHistory::ArchiveBytes() const {
  return storage_ && storage_->spool ? static_cast<std::uint64_t>(storage_->spool->size) : 0;
}

}  // namespace momentum
