// Use the shipped Monaco registry: older 0.30.1 has no TS modeConfiguration.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
const read = p => fs.readFileSync(new URL('../' + p, import.meta.url), 'utf8');
const bundled = read('js/vendor/monaco-editor/min/vs/editor/editor.main.js');
const marker = bundled.indexOf('e.LanguageFeatureRequestDelays=e.LanguageFeatureRegistry');
assert(marker > 0);
const start = bundled.lastIndexOf('define(', marker);
const end = bundled.indexOf('}),define(', marker) + 2;
const exports = {};
vm.runInNewContext(bundled.slice(start, end), {
 J: [], ee: x => x,
 define(id, deps, factory) {
  factory(null, exports,
   { Emitter: class { fire() {} } }, {}, {toDisposable: dispose => ({dispose})}, {}, {},
   { score: (selector, uri, language) => (typeof selector === 'string' ? selector : selector.language) === language ? 10 : 0 },
   { shouldSynchronizeModel: () => true });
 },
});
const registry = new exports.LanguageFeatureRegistry();
const native = {}, custom = {};
const model = { uri: { toString: () => 'inmemory://momentum.js' }, getLanguageId: () => 'javascript' };
registry.register('javascript', native);
const disposeOld = registry.register('javascript', custom);
assert.equal(registry.all(model).length, 2, 'old registration leaves both completion providers active');
disposeOld.dispose();
registry.register({ language: 'javascript', exclusive: true }, custom);
assert.deepEqual(Array.from(registry.all(model)), [custom], 'source/font provider excludes built-in JS completions');
// Reconfiguration and later native registration must not restore default entries.
registry.register('javascript', {});
assert.deepEqual(Array.from(registry.all(model)), [custom]);
console.log('Bundled Monaco 0.30.1: exclusive Momentum completion ownership passed.');
