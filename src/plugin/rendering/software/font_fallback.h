#pragma once
#include <string>
#include <vector>

namespace momentum {
struct SystemFallbackFont {
  std::string path;
  std::string postscript;
  long faceIndex = 0;
  double scale = 1.0;
};
// Candidates follow the OS cascade order. Unreadable formats can be skipped.
std::vector<SystemFallbackFont> ResolveSystemFallbackFonts(const std::string& baseFamily,
  const std::string& basePostscript, const std::string& text, bool bold, bool italic);
}
