window.momentumPluginAsset = (function () {
  function userDirectory() {
    return window.extensionPath
      ? String(window.extensionPath).replace(/\\/g, "/").replace(/\/+$/, "") + "/user"
      : "";
  }

  function resolveAssetPath(value) {
    const path = String(value || "").replace(/\\/g, "/");
    if (!path) return "";
    const files = window.__momentumAnalysisFiles;
    if (files && Object.prototype.hasOwnProperty.call(files.paths, path)) return files.paths[path];
    const root = userDirectory();
    if (!/^(?:\/|[A-Za-z]:\/)/.test(path)) return root ? root + "/" + path : "";

    // Preserve external paths. Only recover files from a previous installation
    // under the known Momentum asset directory when the original has disappeared.
    const managed = /\/Adobe\/CEP\/extensions\/momentumjs\/user\/(.+)$/i.exec(path);
    const fs = window.cep && window.cep.fs;
    if (managed && root && fs && typeof fs.stat === "function" &&
        !/^(?:\/|[A-Za-z]:\/)/.test(managed[1]) && !managed[1].split("/").includes("..")) {
      try {
        if (fs.stat(path).err !== 0) return root + "/" + managed[1];
      } catch (_unavailable) {}
    }
    return path;
  }

  function fileUrl(fullPath) {
    if (!fullPath) return null;
    const path = String(fullPath).replace(/\\/g, "/");
    const files = window.__momentumAnalysisFiles;
    if (files && Object.prototype.hasOwnProperty.call(files.urls, path)) return files.urls[path];
    const encoded = path.split("/").map(encodeURIComponent).join("/");
    if (window.location && window.location.origin === "https://momentum-analysis.invalid") {
      const extension = String(window.extensionPath || "").replace(/\\/g, "/").replace(/\/+$/, "") + "/";
      if (path.toLowerCase().startsWith(extension.toLowerCase())) {
        return window.location.origin + "/" + path.slice(extension.length).split("/").map(encodeURIComponent).join("/");
      }
    }
    if (/^[A-Za-z]:\//.test(path)) return "file:///" + encoded.replace(/^([A-Za-z])%3A/, "$1:");
    if (path.startsWith("//")) return "file:" + encoded;
    return (path.startsWith("/") ? "file://" : "file:///") + encoded;
  }

  function prepareAnalysisFiles(assets, extensionRoot) {
    const paths = Object.create(null);
    const external = [];
    const declared = new Set();
    const root = String(extensionRoot).replace(/\\/g, "/").replace(/\/+$/, "") + "/";
    const windowsRoot = /^[A-Za-z]:|^\/\//.test(root);
    const folderKey = windowsRoot ? root.toLowerCase() : root;
    const types = {
      png: "image/png", jpg: "image/jpeg", jpeg: "image/jpeg", gif: "image/gif", bmp: "image/bmp",
      webp: "image/webp", svg: "image/svg+xml", json: "application/json",
      csv: "text/csv", tsv: "text/tab-separated-values", ssv: "text/plain",
    };
    for (const key of [].concat(assets.images || [], assets.tables || [], assets.json || [])) {
      const source = String(key).replace(/\\/g, "/");
      const fullPath = resolveAssetPath(source);
      if (!fullPath) continue;
      paths[source] = fullPath;
      const pathKey = windowsRoot ? fullPath.toLowerCase() : fullPath;
      if ((pathKey.startsWith(folderKey) && !fullPath.split("/").includes("..")) || declared.has(fullPath)) continue;
      declared.add(fullPath);
      const suffix = /\.([a-z0-9]+)$/i.exec(fullPath);
      const extension = suffix ? suffix[1].toLowerCase() : "";
      const type = typeof types[extension] === "string" ? types[extension] : "application/octet-stream";
      // p5 derives its table delimiter from the URL extension.
      external.push({ path: fullPath, name: String(external.length) + (extension ? "." + extension : ""), type });
    }
    return { paths, external };
  }

  function absolutizeLoadFontCalls(code) {
    if (!code || !window.extensionPath) return code;
    let ast;
    try {
      ast = window.compilerAst.parse(code);
    } catch (_fragment) {
      return code;
    }
    const edits = [];
    window.compilerAst.walk(ast, function (node) {
      if (node.type !== "CallExpression" || node.callee.type !== "Identifier") return;
      const name = node.callee.name;
      if (name !== "loadFont") return;
      const arg = node.arguments[0];
      if (!arg || arg.type !== "Literal" || typeof arg.value !== "string") return;
      if (!/\.(ttf|otf|ttc|otc|dfont)$/i.test(arg.value)) return;
      const absolute = resolveAssetPath(arg.value);
      if (absolute && absolute !== arg.value) {
        edits.push({ start: arg.start, end: arg.end, text: JSON.stringify(absolute) });
      }
    });
    return window.compilerAst.applyTextReplacements(code, edits);
  }

  function absolutizeAeFontPaths(plan) {
    if (!plan) return plan;
    const result = { ...plan };
    for (const key of ["aeDrawCode", "aeSetupCode", "aeGlobalCode", "aeDrawFullCode",
      "aeSetupFullCode", "aePreloadFullCode"]) {
      result[key] = absolutizeLoadFontCalls(plan[key] || "");
    }
    return result;
  }

  return { userDirectory, resolveAssetPath, fileUrl, prepareAnalysisFiles, absolutizeAeFontPaths };
})();
