#pragma once
#include "rendering/software/text.h"
#include "rendering/software/font_fallback.h"
#include <algorithm>
#include <stdexcept>
#include <cmath>
#include <iostream>

namespace text_fallback_tests {
inline void Check(bool result, const char* expression) {
  if (!result) throw std::runtime_error(std::string("Text fallback test failed: ") + expression);
}
#define TEXT_CHECK(expression) Check(!!(expression), #expression)
inline void Run() {
  using namespace momentum;
  SceneCommand command;
  command.type = "text"; command.fontName = "Arial";
  command.fontSourceKind = "system"; command.textSize = 32;
  command.hasFill = true; command.fill = PF_Pixel{255,255,255,255};
  command.transform = MakeIdentityTransform();
  const auto fallback = ResolveSystemFallbackFonts("Arial", "ArialMT", u8"中", false, false);
  if (fallback.empty()) {
    std::cout << "System has no CJK substitute; skipping CJK shape comparison.\n";
    return;
  }
  command.text = u8"中";
  RasterizedText first, second;
  TEXT_CHECK(RasterizeTextCommand(command, &first));
  command.text = u8"文";
  TEXT_CHECK(RasterizeTextCommand(command, &second));
  TEXT_CHECK(!first.fillAlpha.empty() && !second.fillAlpha.empty());
  TEXT_CHECK(first.fillAlpha != second.fillAlpha && "Chinese must render distinct glyphs, not identical missing-glyph boxes");

  TextLayoutMetrics latin, chinese, mixed;
  command.text = "AV"; TEXT_CHECK(MeasureTextCommand(command, &latin));
  command.text = u8"中文"; TEXT_CHECK(MeasureTextCommand(command, &chinese));
  command.text = u8"AV中文"; TEXT_CHECK(MeasureTextCommand(command, &mixed));
  TEXT_CHECK(std::fabs(mixed.width - latin.width - chinese.width) < 0.01);
  RasterizedText raster;
  TEXT_CHECK(RasterizeTextCommand(command, &raster));
  GlyphAtlasTextRender atlas;
  TEXT_CHECK(BuildGlyphAtlasTextCommand(command, 1, 2, &atlas));
  TEXT_CHECK(atlas.hasFillAtlas && atlas.fillQuads.size() == 4);
  TEXT_CHECK(std::fabs(raster.metrics.width - mixed.width) < 0.01);
  TEXT_CHECK(std::fabs(atlas.metrics.width - mixed.width) < 0.01);
  std::vector<TextPoint> points;
  TEXT_CHECK(ComputeTextPoints(command, 0.1, 0, &points) && !points.empty());

  command.hasStroke = true; command.strokeWeight = 2;
  TEXT_CHECK(BuildGlyphAtlasTextCommand(command, 3, 4, &atlas));
  TEXT_CHECK(atlas.hasFillAtlas && atlas.hasStrokeAtlas);
  command.textHasWidth = true; command.textWrap = "char"; command.width.value = chinese.width / 2 + 1;
  command.text = u8"中文中文";
  TextLayoutMetrics wrapped;
  TEXT_CHECK(MeasureTextCommand(command, &wrapped));
  TEXT_CHECK(wrapped.height > chinese.height && wrapped.width <= command.width.value + 0.01);
  // Warm-cache reuse must preserve identical output and face ownership.
  command.textHasWidth = false; command.hasStroke = false; command.text = u8"中";
  TEXT_CHECK(RasterizeTextCommand(command, &second));
  TEXT_CHECK(first.fillAlpha == second.fillAlpha);
  for (const char* text : {u8"ภาษาไทย", u8"नमस्ते", u8"العربية", u8"한글", "A\xcc\x81"}) {
    command.text = text;
    TEXT_CHECK(MeasureTextCommand(command, &mixed) && std::isfinite(mixed.width));
    TEXT_CHECK(RasterizeTextCommand(command, &second));
    TEXT_CHECK(BuildGlyphAtlasTextCommand(command, 1, 2, &atlas));
    TEXT_CHECK(std::fabs(second.metrics.width - atlas.metrics.width) < 0.01);
  }
  std::cout << "System fallback: distinct CJK glyphs, Latin preservation, wrapping, atlas, stroke, outlines and multilingual metrics passed.\n";
}
}

#undef TEXT_CHECK
