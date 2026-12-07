#pragma once

#include <cstdio>
#include <iterator>
#include <map>
#include <stdexcept>
#include <type_traits>

#include "scene/types.h"
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace momentum::frame_cache_detail {

// These native-format records are private to the current installation and
// process. tmpfile (or a Windows delete-on-close handle) owns their lifetime.
inline FILE* OpenSessionFile() {
#if defined(_WIN32)
  wchar_t directory[MAX_PATH + 1]{};
  const DWORD length = GetTempPathW(MAX_PATH + 1, directory);
  if (!length || length > MAX_PATH) return nullptr;
  static std::atomic<std::uint64_t> sequence{0};
  HANDLE handle = INVALID_HANDLE_VALUE;
  do {
    const auto id = sequence.fetch_add(1, std::memory_order_relaxed);
    const std::wstring name = std::wstring(directory) + L"Momentum-bitmap-" +
                              std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(id) + L".tmp";
    // Create and set delete-on-close in one operation. A process termination
    // between two separate create/open calls must never leave a named file.
    handle = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle == INVALID_HANDLE_VALUE && GetLastError() != ERROR_FILE_EXISTS) return nullptr;
  } while (handle == INVALID_HANDLE_VALUE);
  const int descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_BINARY | _O_RDWR);
  if (descriptor < 0) {
    CloseHandle(handle);
    return nullptr;
  }
  FILE* file = _fdopen(descriptor, "w+b");
  if (!file) _close(descriptor);
  return file;
#else
  return std::tmpfile();
#endif
}

using Offset = std::int64_t;
inline Offset Tell(FILE* file) {
#if defined(_WIN32)
  const auto pos = _ftelli64(file);
#else
  const auto pos = ftello(file);
#endif
  if (pos < 0) throw std::runtime_error("Cannot locate the temporary Bitmap history.");
  return pos;
}
inline void Seek(FILE* file, Offset offset, int origin = SEEK_SET) {
#if defined(_WIN32)
  const auto status = _fseeki64(file, offset, origin);
#else
  const auto status = fseeko(file, offset, origin);
#endif
  if (status) throw std::runtime_error("Cannot seek in the temporary Bitmap history.");
}

template <class T>
struct SharedRecords {
  using Weak = std::weak_ptr<T>;
  std::map<Weak, Offset, std::owner_less<Weak>> written;
  struct Restored {
    Weak object;
    Offset end = -1;
  };
  std::map<Offset, Restored> restored;
  void DiscardFrom(Offset end) {
    for (auto it = written.begin(); it != written.end();) {
      if (it->second >= end)
        it = written.erase(it);
      else
        ++it;
    }
    restored.erase(restored.lower_bound(end), restored.end());
  }

  void Prune() {
    for (auto it = written.begin(); it != written.end();)
      it = it->first.expired() ? written.erase(it) : std::next(it);
    for (auto it = restored.begin(); it != restored.end();)
      it = it->second.object.expired() ? restored.erase(it) : std::next(it);
  }
};

struct SceneFile {
  std::unique_ptr<FILE, decltype(&std::fclose)> stream{OpenSessionFile(), &std::fclose};
  SharedRecords<RuntimeImagePixelBuffer> pixels;
  SharedRecords<ScenePayload> scenes;
  Offset size = 0;
  void DiscardTail(Offset end) {
    if (end >= size) return;
    auto* file = stream.get();
    // Records can only refer to earlier data. Keeping the entire byte prefix
    // preserves every shared dependency of its remaining frame records.
#if defined(_WIN32)
    if (_fseeki64(file, end, SEEK_SET) || _chsize_s(_fileno(file), end)) return;
#else
    if (fseeko(file, end, SEEK_SET) || ftruncate(fileno(file), end)) return;
#endif
    size = end;
    pixels.DiscardFrom(end);
    scenes.DiscardFrom(end);
  }

  unsigned operations = 0;
  void Maintain() {
    if (++operations % 64 == 0) {
      pixels.Prune();
      scenes.Prune();
    }
  }
};

template <typename T>
struct IsVector : std::false_type {};
template <typename T>
struct IsVector<std::vector<T>> : std::true_type {};

template <bool reading>
class SceneArchive {
 public:
  explicit SceneArchive(SceneFile& spool) : spool_(spool), file_(spool.stream.get()) {
    if (!file_) throw std::runtime_error("Cannot create the temporary Bitmap history.");
    spool_.Maintain();
  }
  template <typename... T>
  void operator()(T&... values) {
    (Field(values), ...);
  }

 private:
  template <class T>
  void Bytes(T* data, size_t size) {
    if (!size) return;
    if constexpr (reading) {
      if (std::fread(data, 1, size, file_) != size)
        throw std::runtime_error("Cannot read the temporary Bitmap history.");
    } else {
      if (std::fwrite(data, 1, size, file_) != size)
        throw std::runtime_error("Cannot write the temporary Bitmap history.");
    }
  }

  template <typename T>
  void Field(T& value) {
    using U = std::remove_const_t<T>;
    if constexpr (std::is_trivially_copyable_v<U>) {
      Bytes(&value, sizeof(value));
    } else if constexpr (std::is_same_v<U, std::string> || IsVector<U>::value) {
      std::size_t length = value.size();
      Field(length);
      if constexpr (reading) value.resize(length);
      if constexpr (std::is_trivially_copyable_v<typename U::value_type>)
        Bytes(value.data(), length * sizeof(typename U::value_type));
      else
        for (auto& item : value) Field(item);
    } else if constexpr (std::is_same_v<U, ScalarSpec>) {
      (*this)(value.mode, value.value);
    } else if constexpr (std::is_same_v<U, VertexSpec>) {
      (*this)(value.x, value.y);
    } else if constexpr (std::is_same_v<U, PathSegment>) {
      (*this)(value.type, value.point, value.control1, value.control2);
    } else if constexpr (std::is_same_v<U, PathSubpath>) {
      (*this)(value.segments, value.isContour);
    } else if constexpr (std::is_same_v<U, VectorPath>) {
      Field(value.subpaths);
    } else if constexpr (std::is_same_v<U, SceneCommand>) {
      (*this)(value.type, value.filterKind, value.text, value.fontName, value.fontPath,
              value.fontSourceKind, value.textStyle, value.textWrap, value.x, value.y, value.width,
              value.height, value.x1, value.y1, value.x2, value.y2, value.fill, value.hasFill, value.stroke,
              value.hasStroke, value.strokeWeight, value.strokeCap, value.strokeJoin, value.blendMode,
              value.eraseFill, value.eraseStroke, value.eraseFillStrength, value.eraseStrokeStrength,
              value.clipPath, value.clipInvert, value.textHasWidth, value.textHasHeight, value.textSize,
              value.textLeading, value.textAlignH, value.textAlignV, value.imageId, value.maskImageId,
              value.imageHasSourceRect, value.imageSourceX, value.imageSourceY, value.imageSourceWidth,
              value.imageSourceHeight, value.imageHasTint, value.imageTint, value.filterHasValue,
              value.filterValue, value.transform, value.path, value.vertices, value.contours,
              value.closePath);
    } else if constexpr (std::is_same_v<U, RuntimeImagePixelBuffer>) {
      value.archived.store(true, std::memory_order_relaxed);
      Field(value.values);
    } else if constexpr (std::is_same_v<U, RuntimeImageAsset>) {
      (*this)(value.id, value.logicalImageId, value.source, value.path, value.width, value.height,
              value.pixelDensity, value.version, value.loaded, value.loadError, value.sceneBacked);
      Shared(value.pixelBuffer, spool_.pixels);
      Shared(value.sceneSource, spool_.scenes);
    } else if constexpr (std::is_same_v<U, ScenePayload>) {
      (*this)(value.canvasWidth, value.canvasHeight, value.commands);
      std::size_t count = value.imageAssets.size();
      Field(count);
      if constexpr (reading) {
        for (std::size_t i = 0; i < count; ++i) {
          int key = 0;
          Field(key);
          Field(value.imageAssets[key]);
        }
      } else
        for (const auto& entry : value.imageAssets) (*this)(entry.first, entry.second);
    } else {
      static_assert(!sizeof(T), "Missing temporary Bitmap history field codec");
    }
  }

  // A new shared record is inline. Later references carry a file offset;
  // playback seeks back only when the referenced buffer has left memory.
  template <class Pointer, class T>
  void Shared(Pointer& pointer, SharedRecords<T>& records) {
    constexpr Offset absent = -1, inlineRecord = -2;
    Offset offset = absent;
    if constexpr (!reading) {
      if (pointer) {
        const auto found = records.written.find(pointer);
        offset = found == records.written.end() ? inlineRecord : found->second;
      }
    }
    Field(offset);
    if (offset == absent) return;
    if (offset == inlineRecord) {
      const Offset position = Tell(file_);
      if constexpr (reading) {
        auto& known = records.restored[position];
        pointer = known.object.lock();
        if (pointer) {
          Seek(file_, known.end);
        } else {
          pointer = std::make_shared<T>();
          Field(*pointer);
          known = {pointer, Tell(file_)};
        }
      } else {
        Field(*pointer);
        records.written.emplace(pointer, position);
        records.restored[position] = {pointer, Tell(file_)};
      }
    } else if constexpr (reading) {
      auto& known = records.restored[offset];
      pointer = known.object.lock();
      if (!pointer) {
        const Offset resume = Tell(file_);
        Seek(file_, offset);
        pointer = std::make_shared<T>();
        Field(*pointer);
        known = {pointer, Tell(file_)};
        Seek(file_, resume);
      }
    }
  }

  SceneFile& spool_;
  FILE* file_;
};

}  // namespace momentum::frame_cache_detail
