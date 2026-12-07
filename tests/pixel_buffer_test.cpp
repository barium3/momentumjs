#include "scripting/api/pixel_buffer.h"
#include "scripting/api/bootstrap_scripts.h"
#include "scripting/runtime/internal.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>

// Host-free bindings for the production JavaScript execution boundary.
namespace momentum {
thread_local JsHostRuntime* g_activeRuntime = nullptr;
std::string JsValueToStdString(JSContextRef ctx, JSValueRef value) {
  JSStringRef text = JSValueToStringCopy(ctx, value, nullptr);
  std::vector<char> bytes(JSStringGetMaximumUTF8CStringSize(text));
  JSStringGetUTF8CString(text, bytes.data(), bytes.size());
  JSStringRelease(text);
  return bytes.data();
}
namespace runtime_internal {
void AppendEffectRuntimeDiagnostic(PF_InData*, const char*, A_long, PF_ParamIndex, long, const std::string&) {}
}
}

static JSValueRef Cancel(JSContextRef ctx, JSObjectRef, JSObjectRef, std::size_t,
                       const JSValueRef[], JSValueRef* exception) {
  momentum::g_activeRuntime->renderCancelled = true;
  JSStringRef message = JSStringCreateWithUTF8CString("render-cancelled");
  JSValueRef arg = JSValueMakeString(ctx, message);
  *exception = JSObjectMakeError(ctx, 1, &arg, nullptr);
  JSStringRelease(message);
  return JSValueMakeUndefined(ctx);
}

static JSValueRef Eval(JSContextRef ctx, const char* source) {
  JSStringRef text = JSStringCreateWithUTF8CString(source);
  JSValueRef exception = nullptr;
  JSValueRef value = JSEvaluateScript(ctx, text, nullptr, nullptr, 1, &exception);
  JSStringRelease(text);
  if (exception) {
    JSStringRef error = JSValueToStringCopy(ctx, exception, nullptr);
    char message[2048]; JSStringGetUTF8CString(error, message, sizeof message);
    std::cerr << message << '\n'; JSStringRelease(error);
  }
  assert(!exception);
  return value;
}

int main(int argc, char**) {
  using namespace momentum;
  auto ctx = JSGlobalContextCreate(nullptr);
  std::vector<PF_Pixel> native{{255, 10, 20, 30}, {40, 50, 60, 70}};
  JSValueRef exception = nullptr;
  auto buffer = MakeRgbaPixelBuffer(ctx, native, &exception);
  assert(buffer && !exception);
  JSStringRef name = JSStringCreateWithUTF8CString("pixels");
  JSObjectSetProperty(ctx, JSContextGetGlobalObject(ctx), name, buffer, 0, nullptr);
  JSStringRelease(name);
  assert(JSValueToBoolean(ctx, Eval(ctx, "pixels.length===8 && pixels[0]===10 && pixels[3]===255 && pixels[7]===40")));
  Eval(ctx, "pixels[0]=123");
  assert(native[0].red == 10); // editing JS cannot mutate an immutable source
#if defined(__APPLE__)
  assert(JSValueToBoolean(ctx, Eval(ctx, "pixels instanceof Uint8ClampedArray")));
  auto view = JSValueToObject(ctx, Eval(ctx, "pixels.subarray(4,8)"), nullptr);
  std::vector<unsigned char> bytes;
  assert(CopyRgbaByteBuffer(ctx, view, &bytes));
  assert((bytes == std::vector<unsigned char>{50,60,70,40}));
  Eval(ctx, "pixels[1]=999; pixels[2]=-1");
  assert(CopyRgbaByteBuffer(ctx, buffer, &bytes));
  assert(bytes[0] == 123 && bytes[1] == 255 && bytes[2] == 0);
  auto empty = MakeRgbaPixelBuffer(ctx, {}, &exception);
  assert(empty && CopyRgbaByteBuffer(ctx, empty, &bytes) && bytes.empty());
#endif
  // Exercise the actual shipped JS bridge on the same JS engine as AE.
  Eval(ctx, "function curveTightness(){}; function textFont(){}; function createImage(){}; function background(){}; function fill(){}; function stroke(){}; function noFill(){}; function noStroke(){}; function colorMode(){}; function beginClip(){}; function endClip(){}");
  Eval(ctx, BootstrapFoundationScript());
  Eval(ctx, BootstrapP5CompatScript());
  Eval(ctx, BootstrapStateCaptureScript());
  assert(JSValueToBoolean(ctx, Eval(ctx, R"JS((function(){
    var original = new Uint8ClampedArray([10,20,30,255,50,60,70,40]);
    __momentumNativeImageLoadPixels = function(){ return original; };
    var image = new p5.Image({id:1, width:2, height:1, pixelDensity:1, loaded:true});
    image.loadPixels();
    if(image.pixels!==original || !image._pixelsLoaded) return false;
    var expanded = __momentumExpandCanvasPixels(original,2,1,2);
    var compressed = __momentumCompressCanvasPixels(expanded,2,1,2);
    if(compressed.join(',')!==original.join(',')) return false;
    if(__momentumCompressCanvasPixels(original,2,1,1)!==original) return false;
    var other = new p5.Image({id:2,width:2,height:1}); other.pixels=original;
    other.pixels[0]=0; if(original[0]!==10) return false;
    var state=JSON.parse(JSON.stringify(__momentumSanitize(original)));
    var restored=__momentumReviveValue(state);
    if(!(restored instanceof Uint8ClampedArray) || restored.join(',')!==original.join(',')) return false;
    if(__momentumDeepAssign(original,state)!==original) return false;
    globalThis.retainedPixels=original;
    var snapshot=__momentumCaptureState(); original[0]=99;
    __momentumRestoreState(snapshot);
    if(globalThis.retainedPixels!==original || original[0]!==10) return false;
    __momentumCanvasPixels=original; __momentumCanvasPixelsLoaded=true;
    var bindings=__momentumCaptureGraphicsBindings();
    __momentumCanvasPixels=[];
    __momentumRestoreGraphicsBindings(JSON.parse(JSON.stringify(__momentumSanitize(bindings))));
    return __momentumCanvasPixels instanceof Uint8ClampedArray && __momentumCanvasPixels.join(',')===original.join(',');
  })())JS")));
  JsHostRuntime runtime;
  g_activeRuntime = &runtime;
  name = JSStringCreateWithUTF8CString("cancelNative");
  JSObjectSetProperty(ctx, JSContextGetGlobalObject(ctx), name,
    JSObjectMakeFunctionWithCallback(ctx, name, Cancel), 0, nullptr);
  JSStringRelease(name);
  auto draw = Eval(ctx, "(function(){try{cancelNative()}catch(e){}})");
  std::string error;
  assert(!runtime_internal::CallFunction(ctx, JSContextGetGlobalObject(ctx), draw, &error));
  assert(error == "render-cancelled");
  assert(!runtime_internal::EvaluateScript(ctx, "try{cancelNative()}catch(e){}", "cancel-test", nullptr, &error));
  assert(error == "render-cancelled");
  error.clear();
  assert(runtime_internal::EvaluateScript(ctx, "1+1", "retry", nullptr, &error));
  assert(!runtime.renderCancelled);
  assert(!runtime_internal::EvaluateScript(ctx, "throw new Error('ordinary')", "error-test", nullptr, &error));
  assert(error.find("ordinary") != std::string::npos);
  g_activeRuntime = nullptr;
  JSGlobalContextRelease(ctx);

  if (argc > 1) {
    std::vector<PF_Pixel> frame(1920 * 1080, PF_Pixel{255,30,80,140});
    for (bool bulk : {false, true}) {
      ctx = JSGlobalContextCreate(nullptr);
      const auto start = std::chrono::steady_clock::now();
      if (bulk) buffer = MakeRgbaPixelBuffer(ctx, frame, &exception);
      else {
        buffer = JSObjectMakeArray(ctx, 0, nullptr, nullptr);
        for (unsigned i=0; i<frame.size(); ++i) {
          JSObjectSetPropertyAtIndex(ctx,buffer,4*i,JSValueMakeNumber(ctx,frame[i].red),nullptr);
          JSObjectSetPropertyAtIndex(ctx,buffer,4*i+1,JSValueMakeNumber(ctx,frame[i].green),nullptr);
          JSObjectSetPropertyAtIndex(ctx,buffer,4*i+2,JSValueMakeNumber(ctx,frame[i].blue),nullptr);
          JSObjectSetPropertyAtIndex(ctx,buffer,4*i+3,JSValueMakeNumber(ctx,frame[i].alpha),nullptr);
        }
      }
      assert(buffer && !exception);
      const double ms = std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
      std::cout << (bulk ? "buffer" : "per-channel") << " 1920x1080 transferMs=" << ms << '\n';
      JSGlobalContextRelease(ctx);
    }
  }
  std::cout << "Pixel buffer, mutation isolation, density and snapshot checks passed.\n";
}
