// Run the same parent-side scheduler and packaged browser helper used by CEP.
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { readFileSync, writeFileSync, statSync, mkdirSync, mkdtempSync, rmSync, existsSync, truncateSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { webcrypto } from "node:crypto";
import vm from "node:vm";

const root = process.env.MOMENTUM_TEST_EXTENSION || fileURLToPath(new URL("../", import.meta.url));
const binary = process.argv[2];
if (!binary || !existsSync(binary)) throw new Error("Pass the path to a built MomentumAnalysis helper.");
const temp = mkdtempSync(join(tmpdir(), "Momentum analysis 测试 "));
const processes = new Map();
const events = {};
const logs = [];
const call = fn => (...args) => {
  try { return { err: 0, data: fn(...args) }; }
  catch { return { err: 1 }; }
};
const context = {
  csInterface: { getSystemPath: kind => kind === "extension" ? root : temp },
  SystemPath: { EXTENSION: "extension", USER_DATA: "userData" },
  crypto: webcrypto,
  extensionPath: root,
  navigator: { platform: process.platform },
  console: { log: text => logs.push(text), warn: text => logs.push(text), error: text => logs.push(text) },
  setTimeout, clearTimeout,
  addEventListener: (key, fn) => { events[key] = fn; },
  cep: {
    fs: {
      readFile: call(path => {
        assert.ok(path.endsWith(".result"), "the panel may poll results but must never read sketch asset contents");
        return readFileSync(path, "utf8");
      }),
      writeFile: call((path, payload) => {
        assert.ok(Buffer.byteLength(payload) < 128 * 1024, "test jobs transport file references only");
        writeFileSync(path, payload);
      }), stat: call(statSync),
      makedir: call(mkdirSync), deleteFile: call(path => rmSync(path, { force: true })),
    },
    process: {
      createProcess: (_expectedPath, ...args) => {
        const child = spawn(resolve(binary), args, { stdio: "inherit" });
        processes.set(child.pid, child);
        return { err: 0, data: child.pid };
      },
      isRunning: pid => ({ data: processes.get(pid).exitCode === null && processes.get(pid).signalCode === null }),
      terminate: pid => processes.get(pid).kill(),
    },
  },
};
context.window = context;
vm.createContext(context);
vm.runInContext(readFileSync(join(root, "js/plugin/asset.js"), "utf8"), context);
vm.runInContext(readFileSync(join(root, "js/ui/editor/analysisJobs.js"), "utf8"), context);
const jobs = context.momentumAnalysisJobs;
const run = payload => jobs.execute(payload, jobs.begin());
const bitmap = code => run({ kind: "bitmap", code, config: { width: 40, height: 40 } });
const compiler = vm.createContext({});
compiler.window = compiler;
const entry = readFileSync(join(root, "index.html"), "utf8");
for (const [, path] of entry.matchAll(/<script src="([^"]+)"/g)) {
  if (path.includes("/compiler/") || path.endsWith("acorn.min.js") || path.endsWith("includes/registry.js")) {
    vm.runInContext(readFileSync(join(root, path), "utf8"), compiler, { filename: path });
  }
}
function vector(setup, draw, global = "let x=2;") {
  const compiled = compiler.sketchCompiler.compile(`${global}function setup(){${setup}}function draw(){${draw}}`);
  assert.ok(compiled.ok, JSON.stringify(compiled.diagnostics));
  return run({ kind: "vector", plan: compiled.output, analysis: compiled.analysis, assets: compiled.assets });
}

try {
  const normal = await bitmap("function setup(){createSlider(0, 10, 6);}");
  assert.equal(normal[0].value, 6);
  const firstProcess = Array.from(processes.values())[0];
  for (let i = 0; firstProcess.exitCode === null && i < 40; ++i) {
    await new Promise(resolve => setTimeout(resolve, 50));
  }
  assert.equal(firstProcess.exitCode, 0, "a successful helper must exit as soon as the result is published");
  const geometry = await vector("x += 2; print(x);", "ellipse(x, 2, 5, 5);");
  assert.equal(geometry.drawRenderLayers.length, 1);
  assert.ok(logs.includes(4));
  const external = join(temp, "图 #1.json").replaceAll("\\", "/");
  const csv = join(temp, "表 #2.tsv").replaceAll("\\", "/");
  // Valid inputs larger than 24 MiB. JSON whitespace and JPEG trailing padding
  // keep the decoded outputs small enough to verify the protocol independently.
  writeFileSync(external, " ".repeat(25 * 1024 * 1024) + JSON.stringify({ amount: 913 }));
  const photo = join(temp, "外部 #3.jpg").replaceAll("\\", "/");
  writeFileSync(photo, readFileSync(join(root, "user/examples/img/td_1.jpg")));
  truncateSync(photo, 26 * 1024 * 1024);
  writeFileSync(csv, "name\tcount\n模型\t17\n");
  const records = await vector("print(config.amount); print(table.getString(0, 'name'));", "image(photo,0,0);",
    `const configPath = ${JSON.stringify(external)}; let config, table, photo; function preload() { config = loadJSON(configPath); table = loadTable(${JSON.stringify(csv)}, "header"); photo = loadImage(${JSON.stringify(photo)}); }`);
  assert.equal(records.imageMetadata[photo].width, 1080);
  assert.equal(records.drawRenderLayers[0].fullPath, photo);
  assert.equal(records.ioRecords.json[external].amount, 913);
  assert.deepEqual(Array.from(records.ioRecords.tables[csv].rows[0]), ["模型", "17"]);
  assert.ok(logs.includes(913) && logs.includes("模型"));
  const example = compiler.sketchCompiler.compile(readFileSync(join(root, "user/examples/04_tintedImages.js"), "utf8"));
  assert.ok(example.ok);
  const tinted = await run({ kind: "vector", plan: example.output, analysis: example.analysis, assets: example.assets });
  assert.equal(tinted.drawRenderLayers.filter(layer => layer.type === "image").length, 3);
  assert.ok(!logs.some(message => String(message).includes("does not have a Content-Type header")));
  await assert.rejects(bitmap("function setup(){throw new Error('sketch failed')}"), /sketch failed/);
  let ticks = 0;
  const heartbeat = setInterval(() => { ticks++; }, 75);
  try {
    const blocked = vector("while (true) {}", "");
    setTimeout(() => events.keydown({ key: "Escape" }), 500);
    await assert.rejects(blocked, /cancelled/);
    assert.ok(ticks > 1);
    const closing = bitmap("function draw(){for(;;){}}");
    setTimeout(() => events.pagehide(), 200);
    await assert.rejects(closing, /cancelled/);
    // A single synchronous call into WebAssembly never returns to JavaScript.
    // This also rules out a JavaScript loop counter as a substitute for process termination.
    const wasm = [
      0, 97, 115, 109, 1, 0, 0, 0, 1, 4, 1, 96, 0, 0, 3, 2, 1, 0,
      7, 8, 1, 4, 115, 112, 105, 110, 0, 0, 10, 9, 1, 7, 0, 3, 64, 12, 0, 11, 11,
    ];
    const nativeCall = `function setup(){
      const module = new WebAssembly.Module(new Uint8Array([${wasm}]));
      new WebAssembly.Instance(module).exports.spin();
    }`;
    await assert.rejects(bitmap(nativeCall), /timed out/);
    assert.equal((await bitmap("function draw(){createSlider(0, 4, 3);}"))[0].value, 3);
  } finally {
    clearInterval(heartbeat);
  }
  console.log("Isolated process, vector geometry, controller discovery, logs, interruption and recovery: OK");
} finally {
  for (const child of processes.values()) if (child.exitCode === null) child.kill();
  rmSync(temp, { recursive: true, force: true });
}
