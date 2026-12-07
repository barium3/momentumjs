import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

const source = readFileSync(
  new URL("../js/ui/editor/bitmapControllerBootstrap.js", import.meta.url),
  "utf8",
);
const executorSource = readFileSync(
  new URL("../js/ui/editor/codeExecutor.js", import.meta.url),
  "utf8",
);

const context = {
  Promise,
  compilerControllerCollectionPass: {
    callsitePrefix: "__momentum_controller__",
    callsiteId() {
      return "__momentum_controller__test";
    },
    isFactoryName() {
      return true;
    },
  },
};
context.window = context;
context.globalThis = context;
vm.runInNewContext(source, context, {
  filename: "bitmapControllerBootstrap.js",
});

let absolutizeCount = 0;
let planCount = 0;
let compilerCount = 0;
const service = context.momentumBitmapControllerBootstrap.createService({
  absolutizeBitmapAssetCalls(code) {
    absolutizeCount += 1;
    return code;
  },
  buildExecutionPlan() {
    planCount += 1;
    return {
      globalVars: {
        width: 100,
        height: 100,
      },
    };
  },
  getCompiler() {
    compilerCount += 1;
    return {
      compile() {
        return { ok: true };
      },
    };
  },
});

assert.deepEqual(Object.keys(service), ["discoverBitmapControllers"]);
await assert.rejects(service.discoverBitmapControllers("draw();", { ok: true }), /p5.js/);
assert.equal(absolutizeCount, 0);
assert.equal(planCount, 1);
assert.equal(compilerCount, 0);

const calls = [];
const executorContext = {
  momentumAnalysisJobs: {
    begin() { return () => {}; },
    execute(job) { calls.push(job); return Promise.resolve(["ok"]); },
  },
};
executorContext.window = executorContext;
vm.runInNewContext(executorSource, executorContext);
assert.deepEqual(await executorContext.codeExecutor.discoverBitmapControllers("setup();", { config: { width: 100 } }), ["ok"]);
assert.equal(calls[0].kind, "bitmap");
assert.equal(calls[0].config.width, 100);
let applyCount = 0;
let current = true;
let analyze = async () => { throw new Error("analysis failed"); };
executorContext.momentumAnalysisJobs.execute = job => analyze(job);
Object.assign(executorContext, {
  codePreprocessor: { stripComments: text => text },
  ImageAnalyzer: class {},
  FontAnalyzer: class { init() {} collectFontMetricsFromNames() { return {}; } },
  momentumPluginAsset: { absolutizeAeFontPaths: plan => plan },
  momentumPluginBridge: {
    async loadMomentumLibrary() { current = false; },
    async sendPayload() { ++applyCount; },
  },
  sketchCompiler: { compile: () => ({
    ok: true, assets: { images: [], fonts: [] }, config: { width: 32, height: 32 },
    output: { setupCode: "createCanvas(32,32)" },
  }) },
});
await assert.rejects(executorContext.codeExecutor.executeUserCode("setup()", "test"), /analysis failed/);
assert.equal(applyCount, 0);
analyze = async () => ({ setupRenderLayers: [], drawRenderLayers: [] });
function checkCurrent() { if (!current) throw new Error("cancelled"); }
await assert.rejects(executorContext.codeExecutor.executeUserCode("setup()", "test", checkCurrent), /cancelled/);
assert.equal(applyCount, 0);
console.log("Code Executor isolated bootstrap workflow: OK");
