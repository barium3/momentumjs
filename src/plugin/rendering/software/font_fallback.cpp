#include "rendering/software/font_fallback.h"
#include <vector>

#if defined(__APPLE__)
#include <CoreText/CoreText.h>
#elif defined(_WIN32)
#include <windows.h>
#include <dwrite_2.h>
#include <wrl/client.h>
#endif

namespace momentum {
#if defined(__APPLE__)
namespace {
CFStringRef String(const std::string& text) {
  return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()),
    text.size(), kCFStringEncodingUTF8, false);
}
std::string Utf8(CFStringRef text) {
  if (!text) return {};
  std::vector<char> bytes(CFStringGetMaximumSizeForEncoding(CFStringGetLength(text), kCFStringEncodingUTF8) + 1);
  return CFStringGetCString(text, bytes.data(), bytes.size(), kCFStringEncodingUTF8) ? bytes.data() : std::string();
}
}
std::vector<SystemFallbackFont> ResolveSystemFallbackFonts(const std::string& family,
  const std::string& postscript, const std::string& text, bool bold, bool italic) {
  std::vector<SystemFallbackFont> result;
  CFStringRef name = String(postscript.empty() ? family : postscript), content = String(text);
  if (!name || !content) { if(name) CFRelease(name); if(content) CFRelease(content); return result; }
  CTFontRef base = CTFontCreateWithName(name, 12, nullptr);
  CFRelease(name);
  if (base) {
    const CTFontSymbolicTraits traits = (bold ? kCTFontBoldTrait : 0) | (italic ? kCTFontItalicTrait : 0);
    CTFontRef styled = CTFontCreateCopyWithSymbolicTraits(base, 0, nullptr, traits, kCTFontBoldTrait | kCTFontItalicTrait);
    if (styled) { CFRelease(base); base = styled; }
    CTFontRef mapped = CTFontCreateForString(base, content, CFRangeMake(0, CFStringGetLength(content)));
    auto append = [&](CTFontRef candidate) {
      if (!candidate) return;
      std::vector<UniChar> chars(CFStringGetLength(content));
      std::vector<CGGlyph> glyphs(chars.size());
      CFStringGetCharacters(content, CFRangeMake(0, chars.size()), chars.data());
      if (!CTFontGetGlyphsForCharacters(candidate, chars.data(), glyphs.data(), chars.size())) return;
      SystemFallbackFont descriptor;
      CFTypeRef url = CTFontCopyAttribute(candidate, kCTFontURLAttribute);
      if (url && CFGetTypeID(url) == CFURLGetTypeID()) {
        CFStringRef path = CFURLCopyFileSystemPath(static_cast<CFURLRef>(url), kCFURLPOSIXPathStyle);
        descriptor.path = Utf8(path);
        if (path) CFRelease(path);
        CFStringRef ps = CTFontCopyPostScriptName(candidate);
        descriptor.postscript = Utf8(ps);
        if (ps) CFRelease(ps);
        bool duplicate = false;
        for (const auto& prior : result) if (prior.path == descriptor.path && prior.postscript == descriptor.postscript) duplicate = true;
        if (!duplicate && !descriptor.path.empty() && descriptor.postscript != "LastResort") result.push_back(descriptor);
      }
      if (url) CFRelease(url);
    };
    append(mapped);
    if (mapped) CFRelease(mapped);
    // Some macOS system faces have private outlines FreeType cannot load.
    // Keep the system cascade, rather than substituting a hardcoded language font.
    CFArrayRef cascade = CTFontCopyDefaultCascadeListForLanguages(base, nullptr);
    if (cascade) {
      for (CFIndex i = 0; i < CFArrayGetCount(cascade); ++i) {
        auto descriptor = static_cast<CTFontDescriptorRef>(CFArrayGetValueAtIndex(cascade, i));
        CTFontRef candidate = CTFontCreateWithFontDescriptor(descriptor, 12, nullptr);
        append(candidate);
        if (candidate) CFRelease(candidate);
      }
      CFRelease(cascade);
    }
    CFRelease(base);
  }
  CFRelease(content);
  return result;
}
#elif defined(_WIN32)
using Microsoft::WRL::ComPtr;
namespace {
std::wstring Wide(const std::string& text) {
  int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(size, 0);
  if (size) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size);
  return result;
}
std::string Utf8(const wchar_t* text) {
  int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (!size) return {};
  std::string result(size, 0);
  WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
  result.pop_back(); return result;
}
// Stack-owned synchronous text source. MapCharacters does not retain it.
class TextSource final : public IDWriteTextAnalysisSource {
 public:
  std::wstring text;
  wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
  explicit TextSource(const std::string& value): text(Wide(value)) { GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** value) override {
    if (!value) return E_POINTER;
    *value = nullptr;
    if (id != __uuidof(IUnknown) && id != __uuidof(IDWriteTextAnalysisSource)) return E_NOINTERFACE;
    *value = static_cast<IDWriteTextAnalysisSource*>(this); AddRef(); return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 pos, const WCHAR** value, UINT32* length) override {
    *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0;
    *value = *length ? text.data() + pos : nullptr; return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 pos, const WCHAR** value, UINT32* length) override {
    *length = pos <= text.size() ? pos : 0; *value = *length ? text.data() : nullptr; return S_OK;
  }
  DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override { return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT; }
  HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 pos, UINT32* length, const WCHAR** value) override {
    *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0; *value = locale; return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 pos, UINT32* length, IDWriteNumberSubstitution** value) override {
    *length = pos < text.size() ? static_cast<UINT32>(text.size()) - pos : 0; *value = nullptr; return S_OK;
  }
};
}
std::vector<SystemFallbackFont> ResolveSystemFallbackFonts(const std::string& family,
  const std::string&, const std::string& text, bool bold, bool italic) {
  SystemFallbackFont result;
  ComPtr<IDWriteFactory2> factory;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2), reinterpret_cast<IUnknown**>(factory.GetAddressOf())))) return {};
  ComPtr<IDWriteFontFallback> fallback;
  if (FAILED(factory->GetSystemFontFallback(&fallback))) return {};
  TextSource source(text);
  const std::wstring base = Wide(family);
  ComPtr<IDWriteFont> font; UINT32 length = 0; FLOAT scale = 1;
  if (FAILED(fallback->MapCharacters(&source, 0, static_cast<UINT32>(source.text.size()), nullptr,
      base.c_str(), bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
      italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
      &length, &font, &scale)) || !font) return {};
  ComPtr<IDWriteFontFace> face;
  if (FAILED(font->CreateFontFace(&face))) return {};
  UINT32 count = 0;
  if (FAILED(face->GetFiles(&count, nullptr)) || count != 1) return {};
  ComPtr<IDWriteFontFile> file;
  if (FAILED(face->GetFiles(&count, file.GetAddressOf()))) return {};
  ComPtr<IDWriteFontFileLoader> loader;
  ComPtr<IDWriteLocalFontFileLoader> local;
  if (FAILED(file->GetLoader(&loader)) || FAILED(loader.As(&local))) return {};
  const void* key = nullptr; UINT32 keySize = 0, pathSize = 0;
  if (FAILED(file->GetReferenceKey(&key, &keySize)) || FAILED(local->GetFilePathLengthFromKey(key, keySize, &pathSize))) return {};
  std::vector<wchar_t> path(pathSize + 1);
  if (FAILED(local->GetFilePathFromKey(key, keySize, path.data(), pathSize + 1))) return {};
  result.path = Utf8(path.data()); result.faceIndex = face->GetIndex(); result.scale = scale;
  return {result};
}
#else
std::vector<SystemFallbackFont> ResolveSystemFallbackFonts(const std::string&, const std::string&, const std::string&, bool, bool) { return {}; }
#endif
}
