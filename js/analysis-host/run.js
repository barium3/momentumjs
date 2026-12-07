// Loaded only by the standalone helper. It has no CEP or After Effects bridge.
// WebKit returns local file responses without MIME headers. p5 uses the image
// MIME to choose its GIF decoder and warns on every image with a missing type.
if (location.protocol === "file:") {
  const fetchResource = window.fetch.bind(window);
  const imageTypes = { png: "image/png", jpg: "image/jpeg", jpeg: "image/jpeg",
    gif: "image/gif", webp: "image/webp", svg: "image/svg+xml", bmp: "image/bmp" };
  window.fetch = function (input, options) {
    const result = fetchResource(input, options);
    const url = new URL(input instanceof Request ? input.url : input, location.href);
    const type = imageTypes[url.pathname.split(".").pop().toLowerCase()];
    if (url.protocol !== "file:" || typeof type !== "string") return result;
    return result.then(response => {
      if ((response.ok || response.status === 0) && !response.headers.has("Content-Type")) {
        const headers = new Headers(response.headers);
        headers.set("Content-Type", type);
        Object.defineProperty(response, "headers", { value: headers });
      }
      return response;
    });
  };
}

window.runAnalysis = async function (job) {
  const logs = [];
  window.extensionPath = job.extensionPath;
  if (job.files) {
    const urls = Object.create(null);
    const base = location.protocol === "file:" ? "momentum-asset://files/" : "https://momentum-assets.invalid/__momentum_assets__/";
    for (const asset of job.files.external) urls[asset.path] = base + asset.name;
    window.__momentumAnalysisFiles = { paths: job.files.paths, urls };
  }
  window.__momentumImageMetadata = job.imageMetadata || {};
  for (const level of ["log", "info", "warn", "error", "debug"]) {
    console[level] = (...args) => {
      if (logs.length >= 200) return;
      const seen = new WeakSet();
      const json = JSON.stringify(args, (_key, value) => {
        if (typeof value === "bigint" || typeof value === "function" || value === undefined) return String(value);
        if (value instanceof Error) return String(value);
        if (value && typeof value === "object") {
          if (seen.has(value)) return "[Circular]";
          seen.add(value);
        }
        return value;
      });
      logs.push([level, json.length <= 8192 ? JSON.parse(json) : [json.slice(0, 8192) + "…"]]);
    };
  }
  try {
    let value;
    if (job.kind === "bitmap") {
      const bootstrap = window.momentumBitmapControllerBootstrap.createService({
        buildExecutionPlan: compiled => ({ globalVars: compiled.config }),
        getCompiler: () => window.sketchCompiler,
      });
      value = await bootstrap.discoverBitmapControllers(job.code, { ok: true, config: job.config });
    } else if (job.kind === "vector" || job.kind === "images") {
      const images = job.assets && job.assets.images || [];
      const metadata = images.length ? await new ImageAnalyzer().loadImagesFromFrontend(images) : {};
      window.__momentumImageMetadata = metadata;
      if (job.kind === "images") return JSON.stringify({ value: metadata, logs });
      const p = job.plan;
      const analyzer = new P5Analyzer();
      try {
        value = await analyzer.analyzeSetupAndDraw(
          p.setupCode, p.drawCode, p.globalCode, p.setupFullCode, p.drawFullCode,
          p.preloadFullCode, job.analysis,
        );
        value.ioRecords = window.__momentumIO && window.__momentumIO.records;
        value.imageMetadata = metadata;
      } finally {
        analyzer.destroy();
      }
    } else {
      throw new Error("Unknown analysis operation.");
    }
    return JSON.stringify({ value, logs });
  } catch (error) {
    return JSON.stringify({ error: String(error && error.message || error), logs });
  }
};

if (window.chrome && window.chrome.webview) {
  window.chrome.webview.addEventListener("message", async event => {
    window.chrome.webview.postMessage(await window.runAnalysis(event.data));
  });
}
