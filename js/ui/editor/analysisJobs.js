// A run stays current across all async preparation, including AE library loading.
window.momentumAnalysisJobs = (function () {
  let generation = 0;
  let stopProcess = null;

  function cancel() {
    ++generation;
    if (stopProcess) stopProcess();
  }

  function begin() {
    cancel();
    const id = generation;
    return function checkCurrent() {
      if (id !== generation) throw new Error("Sketch analysis cancelled.");
    };
  }

  function execute(job, checkCurrent) {
    return new Promise((resolve, reject) => {
      checkCurrent();
      const cep = window.cep;
      if (!cep || !cep.process || !cep.fs) throw new Error("The CEP analysis service is unavailable.");
      const root = csInterface.getSystemPath(SystemPath.EXTENSION);
      const folder = csInterface.getSystemPath(SystemPath.USER_DATA) + "/MomentumAnalysis";
      if (cep.fs.stat(folder).err && cep.fs.makedir(folder).err) {
        throw new Error("Could not create the analysis job directory.");
      }
      const nonce = Array.from(crypto.getRandomValues(new Uint32Array(4)), n => n.toString(16)).join("-");
      const path = folder + "/" + nonce + ".json";
      const resultPath = path + ".result";
      const helper = root + "/bin/MomentumAnalysis" + (/Win/i.test(navigator.platform) ? ".exe" : "");
      let pid = 0;
      let timer;
      function finish(error, value, terminate) {
        clearTimeout(timer);
        if (terminate && pid) cep.process.terminate(pid);
        stopProcess = null;
        cep.fs.deleteFile(path);
        cep.fs.deleteFile(resultPath);
        if (error) reject(error);
        else resolve(value);
      }
      const deadline = Date.now() + 10000;
      function poll() {
        try {
          if (Date.now() >= deadline) {
            finish(new Error("Sketch analysis timed out after 10 seconds."), null, true);
            return;
          }
          const read = cep.fs.readFile(resultPath);
          if (!read.err) {
            const reply = JSON.parse(read.data);
            for (const [level, args] of reply.logs || []) {
              if (["log", "info", "warn", "error", "debug"].includes(level)) console[level](...args);
            }
            if (reply.error || !Object.prototype.hasOwnProperty.call(reply, "value")) {
              throw new Error(reply.error || "The analysis helper returned an invalid response.");
            }
            finish(null, reply.value, false);
            return;
          }
          if (!cep.process.isRunning(pid).data) {
            // The helper may have atomically published its result since our read.
            if (!cep.fs.stat(resultPath).err) { timer = setTimeout(poll, 0); return; }
            throw new Error("The sketch analysis helper exited without a result.");
          }
          timer = setTimeout(poll, 40);
        } catch (error) {
          finish(error, null, true);
        }
      }
      try {
        const files = job.assets
          ? window.momentumPluginAsset.prepareAnalysisFiles(job.assets, root) : undefined;
        if (cep.fs.writeFile(path, JSON.stringify({ ...job, files, extensionPath: root })).err) {
          throw new Error("Could not write the sketch analysis request.");
        }
        const child = cep.process.createProcess(helper, root, path);
        if (child.err || !(child.data > 0)) throw new Error("Could not start the Momentum analysis helper. Reinstall the matching plug-in and panel.");
        pid = child.data;
        stopProcess = () => finish(new Error("Sketch analysis cancelled."), null, true);
        poll();
      } catch (error) {
        finish(error, null, true);
      }
    });
  }

  window.addEventListener("pagehide", cancel);
  window.addEventListener("beforeunload", cancel);
  function cancelOnEscape(event) {
    const key = event.detail && typeof event.detail === "object" ? event.detail : event;
    if (key.key === "Escape" || key.keyCode === 27) cancel();
  }
  window.addEventListener("keydown", cancelOnEscape, true);
  window.addEventListener("momentum:cep-keydown", cancelOnEscape, true);
  return { begin, execute };
})();
