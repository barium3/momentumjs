#pragma once

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string>

namespace momentum::runtime_internal {

inline bool IsAbsoluteAssetPath(const std::string& value) {
  return !value.empty() && (value.front() == '/' ||
    (value.size() >= 3 && std::isalpha(static_cast<unsigned char>(value[0])) &&
     value[1] == ':' && value[2] == '/'));
}

// Inputs are normalized to forward slashes. Keep a working absolute reference,
// including external assets. Rebase only paths inside the old CEP installation.
inline std::string ResolveWorkspaceAssetPath(
  const std::string& source,
  const std::string& recordedRoot,
  const std::string& installedRoot,
  const std::string& runtimeRoot
) {
  namespace fs = std::filesystem;
  if (source.empty()) return {};
  const std::string marker = "/adobe/cep/extensions/momentumjs/user/";
  auto managedSuffix = [&](const std::string& path) -> std::string {
    std::string lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
      [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto pos = lower.rfind(marker);
    return pos == std::string::npos ? std::string() : path.substr(pos + marker.size());
  };
  auto exists = [](const std::string& path) {
    std::error_code error;
    return fs::is_regular_file(fs::u8path(path), error);
  };
  auto join = [](const std::string& root, const std::string& suffix) {
    return (fs::u8path(root) / fs::u8path(suffix)).lexically_normal().generic_u8string();
  };

  std::string relative = source;
  if (IsAbsoluteAssetPath(source)) {
    if (exists(source)) return source;
    relative = managedSuffix(source);
    if (relative.empty() || IsAbsoluteAssetPath(relative)) return source;
    for (const auto& part : fs::u8path(relative)) {
      if (part == "..") return source;
    }
  }

  // Custom CEP installations record their own root. For a standard installation
  // opened under another account, prefer the current user's corresponding root.
  std::string root = recordedRoot;
  if (root.empty() || (!installedRoot.empty() && !managedSuffix(root + "/.").empty())) {
    root = installedRoot;
  }
  if (!root.empty()) {
    const auto path = join(root, relative);
    if (exists(path) || !recordedRoot.empty() || IsAbsoluteAssetPath(source)) return path;
  }
  // Legacy documents may have used relative references into the native runtime.
  if (!runtimeRoot.empty()) {
    const auto legacy = join(runtimeRoot, relative);
    const auto legacyUser = join(join(runtimeRoot, "user"), relative);
    if (exists(legacy)) return legacy;
    if (exists(legacyUser)) return legacyUser;
  }
  return root.empty() ? source : join(root, relative);
}
}  // namespace momentum::runtime_internal
