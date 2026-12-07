// Each run owns a hidden WebView2 and a dedicated profile. A separate watchdog
// owns the process job, so hard cancellation by CEP also reaps renderer children.
#include <windows.h>
#include <roapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wrl.h>
#include <WebView2.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <climits>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>

namespace {
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
constexpr wchar_t kOrigin[] = L"momentum-analysis.invalid";
constexpr wchar_t kPage[] = L"https://momentum-analysis.invalid/js/analysis-host/index.html";
// WebResourceRequested does not fire for a hostname mapped to a folder.
constexpr wchar_t kExternalAssets[] = L"https://momentum-assets.invalid/__momentum_assets__/";
constexpr wchar_t kAssetHeaders[] =
  L"Access-Control-Allow-Origin: https://momentum-analysis.invalid\r\n"
  L"Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n";

struct ExternalAsset {
  fs::path path;
  std::wstring headers;
};

std::map<std::wstring, ExternalAsset> ReadExternalAssets(const std::wstring& request) {
  using winrt::Windows::Data::Json::JsonObject;
  std::map<std::wstring, ExternalAsset> assets;
  const auto job = JsonObject::Parse(request);
  const auto files = job.GetNamedObject(L"files", nullptr);
  if (!files) return assets;
  const auto entries = files.GetNamedArray(L"external", nullptr);
  if (!entries) return assets;
  for (const auto& value : entries) {
    const auto entry = value.GetObject();
    const std::wstring name(entry.GetNamedString(L"name"));
    const std::wstring type(entry.GetNamedString(L"type"));
    const std::wstring path(entry.GetNamedString(L"path"));
    const auto dot = name.find_first_not_of(L"0123456789");
    const bool validName = !name.empty() && (dot == std::wstring::npos ||
      (dot > 0 && name[dot] == L'.' && dot + 1 < name.size() &&
       name.find_first_not_of(L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", dot + 1) == std::wstring::npos));
    if (!validName || type.empty() || type.find_first_not_of(
        L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ/.-+") != std::wstring::npos ||
        path.find(L'\0') != std::wstring::npos || !fs::path(path).is_absolute()) {
      throw std::invalid_argument("Invalid external analysis asset");
    }
    if (!assets.emplace(kExternalAssets + name,
        ExternalAsset{fs::path(path), kAssetHeaders + std::wstring(L"Content-Type: ") + type}).second) {
      throw std::invalid_argument("Duplicate external analysis asset");
    }
  }
  return assets;
}

HRESULT Respond(ICoreWebView2Environment* env, ICoreWebView2WebResourceRequestedEventArgs* args,
    IStream* stream, int status, const wchar_t* reason, const wchar_t* headers) {
  ComPtr<ICoreWebView2WebResourceResponse> response;
  HRESULT hr = env->CreateWebResourceResponse(stream, status, reason, headers, &response);
  return FAILED(hr) ? hr : args->put_Response(response.Get());
}

bool WriteResult(const fs::path& result, const std::string& json) {
  const fs::path temp = result.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
  std::ofstream out(temp, std::ios::binary | std::ios::trunc);
  out.write(json.data(), static_cast<std::streamsize>(json.size()));
  out.close();
  if (out && MoveFileExW(temp.c_str(), result.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
  DeleteFileW(temp.c_str());
  return false;
}

std::wstring FromUtf8(const std::string& text) {
  if (text.empty() || text.size() > INT_MAX) return {};
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(count, L'\0');
  if (count) MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), result.data(), count);
  if (!result.empty() && result.front() == 0xfeff) result.erase(0, 1);
  return result;
}

std::string ToUtf8(const std::wstring& text) {
  if (text.empty() || text.size() > INT_MAX) return {};
  const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  std::string result(count, '\0');
  if (count) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
    static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
  return result;
}

std::wstring Quote(const std::wstring& argument) {
  // These arguments are filenames (no trailing separator) or a generated GUID.
  return L"\"" + argument + L"\"";
}

int Watch(HANDLE target, const fs::path& request, const std::wstring& guid) {
  GUID parsed{};
  if (guid.size() != 38 || FAILED(CLSIDFromString(guid.c_str(), &parsed))) return 2;
  const auto profile = fs::temp_directory_path() / (L"MomentumAnalysis-" + guid);
  const auto readyName = L"Local\\MomentumAnalysis-" + guid;
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  const bool armed = target && job && ready &&
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) &&
    AssignProcessToJobObject(job, target) && SetEvent(ready);
  if (armed) {
    DWORD hostPid = GetProcessId(target);
    if (WaitForSingleObject(target, 15000) == WAIT_TIMEOUT) {
      WriteResult(request.wstring() + L".result", R"({"error":"Sketch analysis timed out."})");
    }
    TerminateJobObject(job, 1);
    WaitForSingleObject(target, 2000);
    DeleteFileW((request.wstring() + L".result." + std::to_wstring(hostPid) + L".tmp").c_str());
    // The OS may still be releasing Chromium file handles after process exit.
    for (int i = 0; i < 50; ++i) {
      std::error_code error;
      fs::remove_all(profile, error);
      if (!error) break;
      Sleep(100);
    }
  }
  if (ready) CloseHandle(ready);
  if (job) CloseHandle(job);
  if (target) CloseHandle(target);
  return armed ? 0 : 1;
}

bool StartWatchdog(const fs::path& exe, const fs::path& request, const std::wstring& guid) {
  const auto readyName = L"Local\\MomentumAnalysis-" + guid;
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());
  if (!ready) return false;
  HANDLE target = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, TRUE, GetCurrentProcessId());
  if (!target) { CloseHandle(ready); return false; }
  const auto handleValue = reinterpret_cast<ULONG_PTR>(target);
  std::wstring command = Quote(exe.wstring()) + L" --watch " + std::to_wstring(handleValue) +
    L" " + Quote(request.wstring()) + L" " + Quote(guid);
  STARTUPINFOW startup{}; startup.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  const bool started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
    CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info) != FALSE;
  CloseHandle(target);
  bool armed = false;
  if (started) {
    const HANDLE signals[] = {ready, info.hProcess};
    armed = WaitForMultipleObjects(2, signals, FALSE, 5000) == WAIT_OBJECT_0;
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
  }
  CloseHandle(ready);
  return armed;
}

class AnalysisWindow {
 public:
  fs::path extension, profile, result;
  std::wstring request;
  HWND window{};
  int status = 1;
  bool finished = false;

  void Finish(const std::string& response) {
    if (finished) return;
    finished = true;
    status = WriteResult(result, response) ? 0 : 1;
    PostQuitMessage(status);
  }

  void Fail() { Finish(R"({"error":"Could not run the local Momentum analysis page in WebView2."})"); }

  HRESULT Configure(ICoreWebView2Controller* ctl, const ComPtr<ICoreWebView2Environment>& env) {
    controller = ctl;
    ComPtr<ICoreWebView2> view;
    ComPtr<ICoreWebView2_3> mapping;
    ComPtr<ICoreWebView2Settings> settings;
    RECT bounds{0, 0, 100, 100};
    if (FAILED(controller->put_Bounds(bounds)) || FAILED(controller->put_IsVisible(FALSE)) ||
        FAILED(controller->get_CoreWebView2(&view)) || FAILED(view.As(&mapping)) ||
        FAILED(view->get_Settings(&settings))) return E_FAIL;
    if (FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
        FAILED(settings->put_AreDefaultScriptDialogsEnabled(FALSE)) ||
        FAILED(settings->put_AreDevToolsEnabled(FALSE)) ||
        FAILED(mapping->SetVirtualHostNameToFolderMapping(kOrigin, extension.c_str(),
          COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS))) return E_FAIL;

    EventRegistrationToken token{};
    HRESULT hr = view->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
      [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
        LPWSTR uri = nullptr;
        args->get_Uri(&uri);
        const bool allowed = uri && std::wstring(uri) == kPage;
        CoTaskMemFree(uri);
        return args->put_Cancel(!allowed);
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->add_FrameNavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
      [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
        return args->put_Cancel(TRUE);
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    if (FAILED(hr)) return hr;
    hr = view->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>(
      [this, env](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
        ComPtr<ICoreWebView2WebResourceRequest> request;
        LPWSTR raw = nullptr;
        if (SUCCEEDED(args->get_Request(&request))) request->get_Uri(&raw);
        const std::wstring uri = raw ? raw : L"";
        CoTaskMemFree(raw);
        if (uri.rfind(kExternalAssets, 0) == 0) {
          const auto asset = externalAssets.find(uri);
          if (asset == externalAssets.end()) return Respond(env.Get(), args, nullptr, 404, L"Not Found", kAssetHeaders);
          LPWSTR method = nullptr;
          const HRESULT methodResult = request->get_Method(&method);
          const bool isGet = SUCCEEDED(methodResult) && method && std::wcscmp(method, L"GET") == 0;
          CoTaskMemFree(method);
          if (!isGet) return Respond(env.Get(), args, nullptr, 405, L"Method Not Allowed", kAssetHeaders);
          ComPtr<IStream> stream;
          const HRESULT opened = SHCreateStreamOnFileEx(asset->second.path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
            FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
          if (FAILED(opened)) return Respond(env.Get(), args, nullptr, 404, L"Cannot open asset", kAssetHeaders);
          return Respond(env.Get(), args, stream.Get(), 200, L"OK", asset->second.headers.c_str());
        }
        if (uri.rfind(L"https://momentum-analysis.invalid/", 0) == 0 ||
            uri.rfind(L"data:", 0) == 0 || uri.rfind(L"blob:https://momentum-analysis.invalid/", 0) == 0) return S_OK;
        return Respond(env.Get(), args, nullptr, 403, L"Local analysis assets only", L"");
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
      [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
        return args->put_Handled(TRUE);
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
      [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT {
        Fail(); return S_OK;
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
      [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
        LPWSTR uri = nullptr, message = nullptr;
        args->get_Source(&uri);
        if (uri && std::wstring(uri) == kPage && SUCCEEDED(args->TryGetWebMessageAsString(&message)) && message) {
          const std::string json = ToUtf8(message);
          if (json.empty()) Fail(); else Finish(json);
        }
        CoTaskMemFree(message);
        CoTaskMemFree(uri);
        return S_OK;
      }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
      [this](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
        BOOL success = FALSE;
        if (FAILED(args->get_IsSuccess(&success)) || !success ||
            FAILED(sender->PostWebMessageAsJson(request.c_str()))) Fail();
        return S_OK;
      }).Get(), &token);
    return FAILED(hr) ? hr : view->Navigate(kPage);
  }

  int Run() {
    externalAssets = ReadExternalAssets(request);
    window = CreateWindowExW(0, L"STATIC", L"MomentumAnalysis", WS_OVERLAPPED,
      0, 0, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) { Fail(); return status; }
    const HRESULT started = CreateCoreWebView2EnvironmentWithOptions(nullptr, profile.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [this](HRESULT error, ICoreWebView2Environment* env) -> HRESULT {
          ComPtr<ICoreWebView2Environment> environment = env;
          if (FAILED(error) || !env || FAILED(env->CreateCoreWebView2Controller(window,
            Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
              [this, environment](HRESULT hr, ICoreWebView2Controller* ctl) -> HRESULT {
                if (FAILED(hr) || !ctl || FAILED(Configure(ctl, environment))) Fail();
                return S_OK;
              }).Get()))) Fail();
          return S_OK;
        }).Get());
    if (FAILED(started)) Fail();
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    if (controller) { controller->Close(); controller.Reset(); }
    DestroyWindow(window);
    return status;
  }

 private:
  ComPtr<ICoreWebView2Controller> controller;
  std::map<std::wstring, ExternalAsset> externalAssets;
};

int Execute(int argc, wchar_t** argv) {
  if (argc == 5 && std::wstring(argv[1]) == L"--watch") {
    return Watch(reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(_wcstoui64(argv[2], nullptr, 10))), argv[3], argv[4]);
  }
  if (argc != 3) return 2;
  const fs::path request = fs::absolute(argv[2]);
  AnalysisWindow app;
  app.result = request.wstring() + L".result";
  app.extension = fs::absolute(argv[1]);
  std::ifstream file(request, std::ios::binary);
  app.request = FromUtf8(std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()));
  file.close();
  GUID id{};
  wchar_t guid[40]{};
  if (app.request.empty() || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, guid, 40)) {
    app.Fail(); return app.status;
  }
  app.profile = fs::temp_directory_path() / (std::wstring(L"MomentumAnalysis-") + guid);
  if (!StartWatchdog(fs::absolute(argv[0]), request, guid)) {
    app.Fail(); return app.status;
  }
  return app.Run();
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv) return 2;
  if (FAILED(RoInitialize(RO_INIT_SINGLETHREADED))) { LocalFree(argv); return 2; }
  int status = 1;
  try { status = Execute(argc, argv); }
  catch (...) {
    if (argc == 3) WriteResult(std::wstring(argv[2]) + L".result", R"({"error":"Could not initialize sketch analysis."})");
  }
  LocalFree(argv);
  RoUninitialize();
  return status;
}
