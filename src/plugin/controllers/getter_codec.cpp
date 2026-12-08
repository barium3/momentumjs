#include "controllers/getter_binding.h"
#include <JavaScriptCore/JavaScript.h>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace momentum {
namespace {
JSValueRef Field(JSContextRef ctx, JSObjectRef object, const char* key) {
  JSStringRef name = JSStringCreateWithUTF8CString(key);
  JSValueRef value = JSObjectGetProperty(ctx, object, name, nullptr);
  JSStringRelease(name);
  return value;
}
std::string String(JSContextRef ctx, JSValueRef value) {
  if (!value || !JSValueIsString(ctx, value)) return {};
  JSStringRef text = JSValueToStringCopy(ctx, value, nullptr);
  std::string result(JSStringGetMaximumUTF8CStringSize(text), '\0');
  const size_t count = JSStringGetUTF8CString(text, result.data(), result.size());
  JSStringRelease(text);
  result.resize(count ? count - 1 : 0);
  return result;
}
long Number(JSContextRef ctx, JSValueRef value) {
  if (!value || !JSValueIsNumber(ctx, value)) return 0;
  double number = JSValueToNumber(ctx, value, nullptr);
  return std::isfinite(number) && number >= 0 && number <= 2147483647.0 && std::floor(number) == number ? static_cast<long>(number) : 0;
}
}
std::string GetterJsonString(const std::string& value) {
  std::string result = "\"";
  for (size_t i = 0; i < value.size(); ++i) {
    const auto c = static_cast<unsigned char>(value[i]);
    // ExtendScript string literals also treat these Unicode separators as newlines.
    if (c == 0xe2 && i + 2 < value.size() && static_cast<unsigned char>(value[i+1]) == 0x80 &&
        (static_cast<unsigned char>(value[i+2]) == 0xa8 || static_cast<unsigned char>(value[i+2]) == 0xa9)) {
      result += static_cast<unsigned char>(value[i+2]) == 0xa8 ? "\\u2028" : "\\u2029";
      i += 2;
      continue;
    }
    if (c == '"' || c == '\\') { result += '\\'; result += static_cast<char>(c); }
    else if (c < 32) { char escaped[7]; std::snprintf(escaped, sizeof escaped, "\\u%04x", c); result += escaped; }
    else result += static_cast<char>(c);
  }
  return result + '"';
}
bool SetGetterRelayLayerId(std::string* json, long id) {
  if (!json || id <= 0) return false;
  JSGlobalContextRef ctx = JSGlobalContextCreate(nullptr);
  JSStringRef text = JSStringCreateWithUTF8CString(json->c_str());
  JSValueRef parsed = JSValueMakeFromJSONString(ctx, text);
  JSStringRelease(text);
  JSValueRef exception = nullptr;
  std::string updated;
  if (parsed && JSValueIsObject(ctx, parsed)) {
    JSObjectRef object = JSValueToObject(ctx, parsed, nullptr);
    JSStringRef key = JSStringCreateWithUTF8CString("relayLayerId");
    JSObjectSetProperty(ctx, object, key, JSValueMakeNumber(ctx, id), kJSPropertyAttributeNone, &exception);
    JSStringRelease(key);
    JSObjectRef serializer = JSValueToObject(ctx, Field(ctx, JSContextGetGlobalObject(ctx), "JSON"), nullptr);
    JSObjectRef stringify = JSValueToObject(ctx, Field(ctx, serializer, "stringify"), nullptr);
    if (!exception && stringify)
      updated = String(ctx, JSObjectCallAsFunction(ctx, stringify, serializer, 1, &parsed, &exception));
  }
  JSGlobalContextRelease(ctx);
  if (exception || updated.empty() || updated.size() > 65536) return false;
  *json = std::move(updated);
  return true;
}

bool ParseGetterBinding(const std::string& json, GetterBinding* binding) {
  if (!binding) return false;
  *binding = GetterBinding();
  if (json.size() > 65536 || json.find('\0') != std::string::npos) return false;
  if (json.empty()) return true;
  static thread_local std::unordered_map<std::string, GetterBinding> cache;
  const auto cached = cache.find(json);
  if (cached != cache.end()) { *binding = cached->second; return true; }
  JSGlobalContextRef ctx = JSGlobalContextCreate(nullptr);
  JSStringRef text = JSStringCreateWithUTF8CString(json.c_str());
  JSValueRef value = JSValueMakeFromJSONString(ctx, text);
  JSStringRelease(text);
  bool ok = value && JSValueIsObject(ctx, value);
  if (ok) {
    auto object = JSValueToObject(ctx, value, nullptr);
    ok = Number(ctx, Field(ctx, object, "version")) == 1;
    binding->compId = Number(ctx, Field(ctx, object, "compId"));
    const auto streamId = Field(ctx, object, "streamId");
    binding->hasStreamId = !JSValueIsUndefined(ctx, streamId);
    if (binding->hasStreamId) {
      const double id = JSValueIsNumber(ctx, streamId)
        ? JSValueToNumber(ctx, streamId, nullptr) : NAN;
      const bool validId = std::isfinite(id) && std::floor(id) == id &&
        id >= -2147483648.0 && id <= 2147483647.0;
      ok = ok && validId;
      if (validId) binding->streamId = static_cast<long>(id);
    }
    binding->layerId = Number(ctx, Field(ctx, object, "layerId"));
    binding->ownerCompId = Number(ctx, Field(ctx, object, "ownerCompId"));
    binding->ownerLayerId = Number(ctx, Field(ctx, object, "ownerLayerId"));
    binding->relayLayerId = Number(ctx, Field(ctx, object, "relayLayerId"));
    binding->compName = String(ctx, Field(ctx, object, "comp"));
    binding->layerName = String(ctx, Field(ctx, object, "layer"));
    binding->propertyPath = String(ctx, Field(ctx, object, "propertyPath"));
    binding->type = String(ctx, Field(ctx, object, "type"));
    auto pathValue = Field(ctx, object, "path");
    if (JSValueIsArray(ctx, pathValue)) {
      auto path = JSValueToObject(ctx, pathValue, nullptr);
      long count = Number(ctx, Field(ctx, path, "length"));
      auto idsValue = Field(ctx, object, "pathStreamIds");
      JSObjectRef ids = nullptr;
      if (!JSValueIsUndefined(ctx, idsValue)) {
        if (JSValueIsArray(ctx, idsValue)) ids = JSValueToObject(ctx, idsValue, nullptr);
        ok = ok && ids && Number(ctx, Field(ctx, ids, "length")) == count;
      }
      if (count > 64) ok = false;
      for (long i = 0; ok && i < count; ++i) {
        auto partValue = JSObjectGetPropertyAtIndex(ctx, path, static_cast<unsigned>(i), nullptr);
        if (!JSValueIsObject(ctx, partValue)) { ok = false; break; }
        auto part = JSValueToObject(ctx, partValue, nullptr);
        GetterPathPart entry;
        entry.index = static_cast<int>(Number(ctx, Field(ctx, part, "index")));
        entry.matchName = String(ctx, Field(ctx, part, "matchName"));
        entry.name = String(ctx, Field(ctx, part, "name"));
        entry.indexed = JSValueToBoolean(ctx, Field(ctx, part, "indexed"));
        ok = entry.index > 0 && !entry.matchName.empty();
        if (ids) {
          auto value = JSObjectGetPropertyAtIndex(ctx, ids, static_cast<unsigned>(i), nullptr);
          double id = JSValueToNumber(ctx, value, nullptr);
          ok = ok && JSValueIsNumber(ctx, value) && std::isfinite(id) &&
            std::floor(id) == id && id >= INT32_MIN && id <= INT32_MAX;
          if (ok) entry.streamId = static_cast<int32_t>(id);
        }
        binding->path.push_back(entry);
      }
    }
    ok = ok && binding->compId > 0;
  }
  JSGlobalContextRelease(ctx);
  if (!ok) *binding = GetterBinding();
  else { if (cache.size() >= 128) cache.clear(); cache.emplace(json, *binding); }
  return ok;
}
} // namespace momentum
