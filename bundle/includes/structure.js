// Structure helpers.

function _compactTruthy(items) {
  var compact = [];
  for (var i = 0; i < items.length; i++) {
    if (items[i]) compact.push(items[i]);
  }
  return compact;
}

function getUserCodeLib(label, source) {
  if (!source) return "";
  return [
    "// ===== User " + label + " =====",
    String(source)
  ].join("\n");
}

function getExpressionSeedLib() {
  // Embed the seeds once when the AE expression is generated.
  return [
    "if (typeof randomSeed === 'function') randomSeed(" + Math.floor(Math.random() * 1000000) + ");",
    "if (typeof noiseSeed === 'function') noiseSeed(" + Math.floor(Math.random() * 1000000) + ");"
  ].join("\n");
}

function getMainCompGlobalsLib(globalVarNames, pullFromMainComp) {
  if (!(pullFromMainComp && globalVarNames && globalVarNames.length > 0)) {
    return "";
  }
  var block = ["// ===== Main Comp Globals ====="];
  for (var i = 0; i < globalVarNames.length; i++) {
    var varName = globalVarNames[i];
    block.push(
      "var __pull_" + varName + ' = _getMainCompGlobalVar("' + varName + '");'
    );
    block.push(
      "if (__pull_" + varName + " !== undefined) " + varName + " = __pull_" + varName + ";"
    );
  }
  return block.join("\n");
}

function getUserRegistryLib() {
  return [
    "var __user__ = {",
    "  preload: (typeof preload === 'function') ? preload : null,",
    "  setup: (typeof setup === 'function') ? setup : null,",
    "  draw: (typeof draw === 'function') ? draw : null",
    "};"
  ].join("\n");
}

function buildUserScope(
  processedGlobal,
  processedPreloadFull,
  processedSetupFull,
  processedDrawFull,
  hasSetup,
  hasDraw,
  globalVarNames,
  pullFromMainComp
) {
  return _compactTruthy([
    getExpressionSeedLib(),
    getUserCodeLib("globals", processedGlobal),
    getUserCodeLib("preload", processedPreloadFull),
    getUserCodeLib("setup", processedSetupFull),
    getUserCodeLib("draw", processedDrawFull),
    getMainCompGlobalsLib(globalVarNames, pullFromMainComp),
    getUserRegistryLib()
  ]);
}

function getDrawLoopLib(hasShapes, envDeps) {
  // AE evaluates the expression independently for each requested frame. Replay in
  // one lexical scope so closures, controller handles, RNG and style remain live.
  var block = [
    "for (var __frame = 0; __frame <= __momentumTargetFrame; __frame++) {",
    "  currentFrame = __frame; currentTime = __frame / fps;",
    "  var __drawsThisFrame = _ctx._redrawRequested ||",
    "    ((!_ctx._hasDrawn || _ctx._looping || _ctx._loopRequested) ? 1 : 0);",
    "  _ctx._redrawRequested = 0; _ctx._loopRequested = false;",
    "  for (var __draw = 0; __draw < __drawsThisFrame; __draw++) {",
    "    _ctx.env.frameCount = ++_ctx._drawCount;"
  ];
  if (envDeps.frameCount) block.push("    frameCount = _ctx._drawCount;");
  if (hasShapes) {
    block.push("    _callsiteCounters = {}; resetMatrix();");
  }
  block.push(
    // Retain the last actual draw if noLoop stops before the requested frame.
    "    _render = " + (envDeps.noLoop ? "true" : "(__frame === __momentumTargetFrame)") + ";",
    "    _setMomentumRenderTargets('draw'); _ctx._inUserDraw = true;",
    "    try { __user__.draw(); } finally { _ctx._inUserDraw = false; __momentumPhase = 'idle'; }",
    "    _ctx._hasDrawn = true;",
    "  }",
    "}",
    "_refreshMergedRenderState();"
  );
  return block.join("\n");
}

function buildExecutionLogic(hasDraw, hasSetup, hasShapes, envDeps) {
  var expr = ["if (__user__.preload) __user__.preload();"];
  if (hasSetup) {
    expr.push(
      "_setMomentumRenderTargets('setup');",
      "__user__.setup();",
      "_refreshMergedRenderState();"
    );
  }
  expr.push("_ctx._setupDone = true; __momentumPhase = 'idle';");
  if (hasDraw) expr.push(getDrawLoopLib(hasShapes, envDeps));
  expr.push("_ctx._lastComputedFrame = __momentumTargetFrame;");
  return expr;
}

// Context serialization.
function buildPathCreation() {
  return [
    "var _slotIndex = {};",
    "var _arr = _ctx.shapes || [];",
    "for (var i = 0; i < _arr.length; i++) {",
    "  var s = _arr[i];",
    "  if (s && s.slotKey) _slotIndex[s.slotKey] = i;",
    "}",
    "_ctx.slotIndex = _slotIndex;",
    "var _bgSlotIndex = {};",
    "var _bgs = _ctx.backgrounds || [];",
    "for (var j = 0; j < _bgs.length; j++) {",
    "  var bg = _bgs[j];",
    "  if (bg && bg.slotKey) _bgSlotIndex[bg.slotKey] = j;",
    "}",
    "_ctx.backgroundSlotIndex = _bgSlotIndex;",
    "JSON.stringify(_ctx)"
  ].join("\n");
}
