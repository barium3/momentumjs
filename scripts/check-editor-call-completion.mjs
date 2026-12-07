import assert from 'node:assert/strict';
import fs from 'node:fs';
import vm from 'node:vm';
let helpers;
const context = {window: {
  momentumEditorFontCompletions: {createService: () => ({})},
  momentumEditorBindingCompletions: {createService: value => { helpers = value; return {}; }},
}};
vm.runInNewContext(fs.readFileSync('js/ui/editor/autocomplete.js', 'utf8'), context);
function follows(suffix) {
  const lines = ('foo' + suffix).split('\n');
  return helpers.hasFollowingCallParen({getLineCount: () => lines.length,
    getLineContent: n => lines[n - 1]}, {startLineNumber: 1, endLineNumber: 1, endColumn: 4});
}
for (const suffix of ['()', ' \n (x)', '/* (ignored) */\n(x)', '// comment\n(x)']) {
  assert.equal(follows(suffix), true);
  assert.equal(helpers.buildFunctionInsertText('foo', [], {hasFollowingCallParen: follows(suffix)}), 'foo');
}
for (const suffix of ['', '\nconst x = (1)', '/* unfinished', ';\n(x)']) assert.equal(follows(suffix), false);
assert.equal(helpers.buildFunctionInsertText('foo', []), 'foo($0)');
console.log('Call completion: existing multiline/comment-separated parentheses and new call snippets passed.');
