#!/usr/bin/env node
import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const read = file => fs.readFileSync(path.join(root, file), 'utf8');
const chunks = [...read('src/plugin/scripting/api/controller.cpp').matchAll(/R"MOMENTUM_BOOT\(([\s\S]*?)\)MOMENTUM_BOOT"/g)].map(m => m[1]);
let reads = 0, imageId = 1, pixelHash = 'same-pixels';
const ctx = vm.createContext({
  __momentumNativeGetterPropertyAtTime: (slot, time) => ({slot, time, point: [1, 2]}),
  __momentumBaselineGlobals: {},
  __momentumSanitize: value => value,
  __momentumReviveValue: value => value,
  __momentumCreateImage: descriptor => ({ ...descriptor, __momentumType: 'Image' }),
  __momentumNativeGetterImage: () => { reads++; return { id: imageId, width: 1920, height: 1080, fingerprint: pixelHash }; },
});
vm.runInContext(chunks.join('\n'), ctx);
const pixels = ctx.getPixels(), property = ctx.getProperty();
assert.equal(pixels.width(), 0);
assert.equal(pixels.height(), 0);
assert.equal(property.value(), null);
assert.equal(property.width, undefined);
assert.equal(property.info().status, 'unbound');
assert.equal(property.isBound(),false);assert.equal(property.type(),null);assert.equal(property.valueAtTime(1),null);
for (const time of [NaN,Infinity,'1',null,undefined]) assert.throws(()=>property.valueAtTime(time),/finite time/);
function state(value = 42, hash = '42') {
  return { pixelGetters: [{ width: 1920, height: 1080, info: { status: 'ready' }, value: null, fingerprint: 'time-' + imageId }],
    propertyGetters: [{ info: { status: 'ready', type: 'number' }, value, fingerprint: hash }] };
}
ctx.__momentumApplyControllerState(state(), false);
assert.equal(pixels.width(), 1920);
assert.equal(pixels.height(), 1080);
assert.equal(reads, 0, 'dimension queries must not request pixels');
const frame = pixels.value();
assert.equal(frame.width, 1920);
assert.strictEqual(pixels.value(), frame, 'reuse the current frame image object');
assert.equal(reads, 1);
assert.equal(property.value(), 42);
assert.equal(property.type(),'number');assert.equal(property.isBound(),true);
assert.equal(property.valueAtTime(1.25).time,1.25);
assert.equal(property.valueAtTime(-1).time,-1);
const past=property.valueAtTime(0);past.point[0]=88;assert.equal(property.valueAtTime(0).point[0],1);
assert.equal(property.value(),42,'sampling another time leaves the current sample unchanged');
const info = property.info(); info.status = 'changed-by-user';
assert.equal(property.info().status, 'ready');
let propertyChanges = 0, pixelChanges = 0;
assert.strictEqual(property.changed(() => propertyChanges++), property);
assert.strictEqual(pixels.changed(() => pixelChanges++), pixels);
assert.throws(() => pixels.changed(null), /callback/);
ctx.__momentumApplyControllerState(state(), false);
imageId++;
ctx.__momentumApplyControllerState(state(), true);
assert.equal(pixelChanges, 0, 'moving time across identical pixels does not dispatch changed');
assert.equal(propertyChanges, 0);
pixelHash = 'different-pixels'; imageId++;
ctx.__momentumApplyControllerState(state(43, '43'), true);
assert.equal(pixelChanges, 1);
assert.equal(propertyChanges, 1);
assert.notStrictEqual(pixels.value(), frame);
const shape = { vertices: [[0, 0], [100, 50]], inTangents: [[0, 0], [-10, 0]], outTangents: [[10, 0], [0, 0]], closed: false };
ctx.__momentumApplyControllerState(state(shape, 'path'), false);
const result = property.value(); result.vertices[0][0] = 999;
assert.equal(property.value().vertices[0][0], 0, 'getter values are isolated from user edits');
const revived = ctx.__momentumReviveControllerValue(ctx.__momentumSanitize(property));
assert.equal(revived._controllerSlot, property._controllerSlot);
assert.equal(revived.value().vertices.length, 2);
ctx.__momentumApplyControllerState({ propertyGetters: [{ info: { status: 'unsupported', message: 'Unsupported property' }, value: null, fingerprint: 'unsupported' }] }, false);
assert.throws(() => property.value(), /Unsupported property/);
ctx.__momentumApplyControllerState({ propertyGetters: [{ info: { status: 'missing' }, value: null, fingerprint: 'missing' }] }, false);
assert.equal(property.value(), null);
assert.equal(property.info().status, 'missing');
assert.equal(property.type(),null);assert.equal(property.isBound(),false);assert.equal(property.valueAtTime(0),null);
const picker = read('src/plugin/controllers/getter_picker.jsx.inc').match(/R"MGETTER\(([\s\S]*)\)MGETTER"/)[1].replace(/\)MGETTER"\s*R"MGETTER\(/g, "");
assert.equal(typeof vm.runInNewContext('(' + picker + ')'), 'function', 'embedded picker must be valid JS');
for (const file of ['bundle/includes/registry.js', 'js/analyzer/runtime/stubs.js', 'js/compiler/collectors/controllerCollection.js', 'js/ui/editor/bitmapControllerBootstrap.js']) {
  new vm.Script(read(file), { filename: file });
}
console.log('Getter runtime checks passed: lazy pixels, dimensions, typed values, changes, revival, missing/unsupported sources.');
const namedPixels = ctx.getPixels('Source', 'Layer');
assert.equal(JSON.stringify(namedPixels._controllerData.sourceArgs), '["Source","Layer"]');
const namedPath = ctx.getProperty('Source', 'Layer', 'Shape 1/Path 1');
assert.equal(JSON.stringify(namedPath._controllerData.sourceArgs), '["Source","Layer","Shape 1/Path 1"]');
assert.throws(() => ctx.getPixels(1), /nonempty strings/);
assert.throws(() => ctx.getPixels('Source','Layer','extra'), /Invalid getter arguments/);
assert.throws(() => ctx.getProperty('Source','Layer'), /Invalid getter arguments/);
assert.throws(() => ctx.getProperty('Source','Layer',''), /Property path/);
console.log('Getter initial-argument runtime validation passed.');

assert.equal(ctx.createPixelGetter, undefined);
assert.equal(ctx.createPropertyGetter, undefined);
