#include "host/effect/getter_ui.h"
#include "host/effect/getter_ui_layout.h"
#include "host/effect/events.h"
#include "host/effect/code_editor.h"
#include "host/code/snapshot.h"
#include "host/parameter_layout.h"
#include "controllers/getter_binding.h"
#include "controllers/schema.h"
#include "AE_EffectSuites.h"
#include <JavaScriptCore/JavaScript.h>
#include <algorithm>
#include <vector>

namespace momentum {
namespace {
class Painter {
  AEFX_SuiteScoper<PF_EffectCustomUISuite2> ui;
  AEFX_SuiteScoper<DRAWBOT_DrawbotSuite1> draw;
  AEFX_SuiteScoper<DRAWBOT_SurfaceSuite2> surface;
  AEFX_SuiteScoper<DRAWBOT_SupplierSuite1> supplier;
  DRAWBOT_SurfaceRef canvas = nullptr;
  DRAWBOT_SupplierRef factory = nullptr;
  DRAWBOT_FontRef font = nullptr;
 public:
  Painter(PF_InData* input, PF_EventExtra* event)
    : ui(input,kPFEffectCustomUISuite,kPFEffectCustomUISuiteVersion2,nullptr),
      draw(input,kDRAWBOT_DrawSuite,kDRAWBOT_DrawSuite_VersionCurrent,nullptr),
      surface(input,kDRAWBOT_SurfaceSuite,kDRAWBOT_SurfaceSuite_VersionCurrent,nullptr),
      supplier(input,kDRAWBOT_SupplierSuite,kDRAWBOT_SupplierSuite_VersionCurrent,nullptr) {
    DRAWBOT_DrawRef ref = nullptr;
    if (!ui.get() || !draw.get() || !surface.get() || !supplier.get() ||
        ui->PF_GetDrawingReference(event->contextH,&ref) || !ref) return;
    if (draw->GetSurface(ref,&canvas) || draw->GetSupplier(ref,&factory)) { canvas=nullptr; return; }
    float size = 11;
    supplier->GetDefaultFontSize(factory,&size);
    supplier->NewDefaultFont(factory,size,&font);
  }
  ~Painter() { if(font) supplier->ReleaseObject(reinterpret_cast<DRAWBOT_ObjectRef>(font)); }
  void Fill(DRAWBOT_RectF32 rect, float r, float g, float b) {
    if (!canvas || rect.width <= 0 || rect.height <= 0) return;
    DRAWBOT_ColorRGBA color{r,g,b,1}; surface->PaintRect(canvas,&color,&rect);
  }
  void Text(DRAWBOT_RectF32 rect, const std::string& text, bool disabled=false, bool centered=false,
            DRAWBOT_TextTruncation truncation=kDRAWBOT_TextTruncation_EndEllipsis, bool secondary=false) {
    if (!canvas || !font || rect.width <= 0 || rect.height <= 0) return;
    DRAWBOT_ColorRGBA color = disabled ? DRAWBOT_ColorRGBA{.45f,.45f,.45f,1} :
      secondary ? DRAWBOT_ColorRGBA{.62f,.62f,.62f,1} : DRAWBOT_ColorRGBA{.85f,.85f,.85f,1};
    DRAWBOT_BrushRef brush = nullptr;
    if (supplier->NewBrush(factory,&color,&brush) || !brush) return;
    JSStringRef str = JSStringCreateWithUTF8CString(text.c_str());
    std::vector<DRAWBOT_UTF16Char> chars(JSStringGetLength(str)+1,0);
    const JSChar* source = JSStringGetCharactersPtr(str);
    if (source) std::copy(source,source+JSStringGetLength(str),chars.begin());
    JSStringRelease(str);
    DRAWBOT_PointF32 point{centered ? rect.left+rect.width*.5f : rect.left+4,rect.top + rect.height * .73f};
    surface->DrawString(canvas,brush,font,chars.data(),&point,centered ? kDRAWBOT_TextAlignment_Center : kDRAWBOT_TextAlignment_Left,
      truncation,std::max(0.0f,rect.width-8));
    supplier->ReleaseObject(reinterpret_cast<DRAWBOT_ObjectRef>(brush));
  }
  void Field(DRAWBOT_RectF32 rect, const std::string& text, bool dropdown=false, bool disabled=false, bool centered=false) {
    Fill(rect,.27f,.27f,.27f);
    Fill({rect.left+1,rect.top+1,std::max(0.0f,rect.width-2),rect.height-2},.17f,.17f,.17f);
    auto label=rect; if(dropdown) label.width=std::max(0.0f,label.width-16);
    Text(label,text,disabled,centered);
    if(dropdown) Text({rect.left+rect.width-17,rect.top,17,rect.height},"\xE2\x96\xBE",disabled);
  }
};
} // namespace

PF_Err HandleGetterUIEvent(PF_InData* input, PF_OutData* output,
  PF_ParamDef* params[], PF_EventExtra* event) {
  if (!input || !output || !params || !event || !event->contextH ||
      (*event->contextH)->w_type != PF_Window_EFFECT ||
      event->effect_win.area != PF_EA_CONTROL) return PF_Err_NONE;
  const int sourceSlot = GetterSlotFromParamIndex(event->effect_win.index);
  if (sourceSlot < 0 || !params[GetterParamIndex(sourceSlot)]) return PF_Err_NONE;
  const auto bundle = ReadEffectRuntimeSketchBundle(input, params);
  const int logicalSlot = ControllerSlotForGetterStreamSlot(bundle, sourceSlot);
  if (logicalSlot < 0) return PF_Err_NONE;
  const bool pixels = ResolveControllerSlotKind(bundle, logicalSlot) == RuntimeControllerSlotKind::kPixelGetter;
  const auto layout = LayoutGetterControl(event->effect_win, pixels);
  CodeSnapshotValue stored;
  GetterBinding binding;
  if (ReadCodeSnapshotHandle(input, params[GetterParamIndex(sourceSlot)]->u.arb_d.value, &stored))
    ParseGetterBinding(stored.sourceText, &binding);
  auto enabled = [&](int field) {
    if (!pixels) return true;
    return field == 0 || binding.compId != 0;
  };
  if (event->e_type == PF_Event_DRAW) {
    const std::string labels[] = {
      binding.compId ? binding.compName : "Composition",
      binding.layerId ? binding.layerName :
        (binding.compId && binding.type != "pending-pixels" ? "Entire composition" : "Layer")
    };
    if (pixels) {
      Painter paint(input, event);
      for (int i = 0; i < layout.count; ++i)
        paint.Field(layout.fields[i], labels[i], true, !enabled(i));
    } else if (layout.count == 1) {
      DrawEffectButton(input, event, layout.fields[0], "Choose property...");
      if (!binding.path.empty() && layout.propertyName.height > 0) {
        Painter paint(input, event);
        // AE can redraw repeatedly while the mouse moves. Cache text only;
        // project edits and keyed binding changes must resolve fresh host refs.
        struct DisplayCache {
          void* effect = nullptr;
          std::string revision, source, name, location;
        };
        static thread_local std::array<DisplayCache, kGetterSlotCount> displays;
        auto& display = displays[sourceSlot];
        const auto revision = GetterProjectRevision(input);
        if (display.effect != input->effect_ref || revision.empty() ||
            display.revision != revision || display.source != stored.sourceText) {
          const bool available = ResolvePropertyGetterDisplay(input, binding);
          const auto& leaf = binding.path.back();
          display.name = leaf.name.empty() ? leaf.matchName : leaf.name;
          display.location = available ? "" : "Source missing";
          auto append = [&](const std::string& part) {
            if (part.empty()) return;
            if (!display.location.empty()) display.location += " / ";
            display.location += part;
          };
          append(binding.compName);
          append(binding.layerName);
          for (size_t i = 0; i + 1 < binding.path.size(); ++i)
            append(binding.path[i].name.empty() ? binding.path[i].matchName : binding.path[i].name);
          display.effect = input->effect_ref;
          display.revision = revision;
          display.source = stored.sourceText;
        }
        paint.Text(layout.propertyName, display.name);
        paint.Text(layout.location, display.location, false, false, kDRAWBOT_TextTruncation_PathEllipsis, true);
      }
    }
    event->evt_out_flags |= PF_EO_HANDLED_EVENT;
    return PF_Err_NONE;
  }
  if (!pixels) {
    if (!layout.count || !TrackEffectButton(input, event, layout.fields[0])) return PF_Err_NONE;
  } else if (event->e_type == PF_Event_ADJUST_CURSOR) {
    const int field = layout.Hit(event->u.adjust_cursor.screen_point);
    if (field >= 0 && enabled(field)) {
      event->u.adjust_cursor.set_cursor = PF_Cursor_FINGER_POINTER;
      event->evt_out_flags |= PF_EO_HANDLED_EVENT;
    }
    return PF_Err_NONE;
  }
  if (!pixels || event->e_type == PF_Event_DO_CLICK) {
    const int field = layout.Hit(event->u.do_click.screen_point);
    // Do not consume clicks on AE's title/stopwatch/keyframe controls.
    if (field < 0) return PF_Err_NONE;
    event->evt_out_flags |= PF_EO_HANDLED_EVENT;
    if (!enabled(field)) return PF_Err_NONE;
    const PF_Err error = pixels
      ? OpenGetterDropdown(input, output, params, logicalSlot, field)
      : OpenGetterPicker(input,output,params,logicalSlot);
    if (!error) {
      output->out_flags |= PF_OutFlag_REFRESH_UI;
      event->evt_out_flags |= PF_EO_UPDATE_NOW;
      AEFX_SuiteScoper<PFAppSuite6, true> app(input, kPFAppSuite, kPFAppSuiteVersion6, output);
      if (app.get()) app->PF_InvalidateRect(event->contextH, nullptr);
    }
    return error;
  }
  return PF_Err_NONE;
}
} // namespace momentum
