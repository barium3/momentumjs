// Argument-aware completions shared by getters and textFont. Read-only host calls.
window.momentumEditorSourceCompletions = (function () {
  const names = new Set(['getPixels', 'getProperty', 'textFont']);
  function decodeLiteral(text) {
    try {
      const ast = window.compilerAst.parse('(' + text + ')', { ecmaVersion: 2020 });
      let node = ast.body[0].expression;
      if (node.type === 'ParenthesizedExpression') node = node.expression;
      return node.type === 'Literal' && typeof node.value === 'string' ? node.value : null;
    } catch (_) {
      try { const value = JSON.parse(text); return typeof value === 'string' ? value : null; }
      catch (_) { return null; }
    }
  }
  function context(model, position) {
    const source = model.getValue(), cursor = model.getOffsetAt(position);
    const stack = [];
    let quote = null, escaped = false, comment = null, token = '', lastToken = '';
    for (let i = 0; i < cursor; i++) {
      const ch = source[i], next = source[i + 1];
      if (comment) {
        if (comment === 'line' && ch === '\n') comment = null;
        else if (comment === 'block' && ch === '*' && next === '/') { comment = null; i++; }
        continue;
      }
      if (quote) {
        if (escaped) escaped = false;
        else if (ch === '\\') escaped = true;
        else if (ch === quote) quote = null;
        continue;
      }
      if (ch === '/' && (next === '/' || next === '*')) { comment = next === '/' ? 'line' : 'block'; i++; continue; }
      if (/[\w$]/.test(ch)) { token += ch; continue; }
      if (token) { lastToken = token; token = ''; }
      if (/\s/.test(ch)) continue;
      if (ch === '"' || ch === "'" || ch === '`') { quote = ch; continue; }
      if (ch === '(' || ch === '[' || ch === '{') {
        stack.push({ opening: ch, name: ch === '(' && names.has(lastToken) ? lastToken : '', start: i + 1, argumentStart: i + 1, args: [] });
      } else if (ch === ')' || ch === ']' || ch === '}') stack.pop();
      else if (ch === ',' && stack.length) {
        const top = stack[stack.length - 1];
        if (top.name) { top.args.push(source.slice(top.start, i)); top.start = i + 1; }
      }
      lastToken = '';
    }
    if (comment || !stack.length) return null;
    const call = stack[stack.length - 1];
    const count = call.name === 'textFont' ? 1 : call.name === 'getPixels' ? 2 : 3;
    if (!call.name || call.args.length >= count) return null;
    const args = call.args.map(decodeLiteral);
    if (args.some(v => v === null)) return null;
    let start = call.start;
    while (start < cursor && /\s/.test(source[start])) start++;
    let end = cursor, query = source.slice(start, cursor);
    const q = source[start];
    if (q === '"' || q === "'") {
      let escape = false, closed = false;
      end = start + 1;
      for (; end < source.length; end++) {
        const c = source[end];
        if (escape) escape = false;
        else if (c === '\\') escape = true;
        else if (c === q) { end++; closed = true; break; }
        else if (c === '\n' || c === '\r') break;
      }
      if (closed && cursor > end) return null;
      if (!closed) end = cursor; // Never swallow the rest of an unfinished line.
      const partial = source.slice(start + 1, Math.min(cursor, closed ? end - 1 : end));
      query = decodeLiteral(q + partial + q);
      if (query === null) query = partial;
    } else {
      if (!/^[\w$\u0080-\uffff]*$/.test(query)) return null;
      while (end < source.length && /[\w$\u0080-\uffff]/.test(source[end])) end++;
    }
    const a = model.getPositionAt(start), b = model.getPositionAt(end);
    return { name: call.name, argumentStart: call.argumentStart, args, query, originalText: source.slice(start, end), isString: false, quoted: q === '"' || q === "'",
      range: new monaco.Range(a.lineNumber, a.column, b.lineNumber, b.column) };
  }
  function createService({ createSuggestion }) {
    const pending = new Map(), recent = new Map();
    let lastError = '';
    function report(message) {
      if (message && message !== lastError && typeof console !== 'undefined')
        console.warn('Getter source suggestions: ' + message);
      lastError = message || '';
    }
    function load(args, kind) {
      const manager = window.effectCodeManager;
      const owner = manager && typeof manager.getSourceOwner === 'function' ? manager.getSourceOwner() : null;
      const key = JSON.stringify({ args, kind, owner });
      if (pending.has(key)) return pending.get(key);
      const cached = recent.get(key);
      if (cached && Date.now() - cached.time < 1000) return Promise.resolve(cached.result);
      const bridge = window.momentumPluginBridge;
      if (!bridge || typeof bridge.evaluateHostScript !== 'function') {
        report('AE bridge is unavailable. Reopen the Momentum panel.');
        return Promise.resolve({ entries: [], error: 'AE bridge is unavailable. Reopen the Momentum panel.' });
      }
      const script = '(function(){try{' +
        'if(typeof getMomentumGetterSources!=="function"||typeof MomentumGetterSourcesVersion==="undefined"||MomentumGetterSourcesVersion!==5)' +
        '$.evalFile(__momentumResolve("plugin/getterSources.jsx"));' +
        'return getMomentumGetterSources(' + JSON.stringify(encodeURIComponent(key)) + ');' +
        '}catch(e){return JSON.stringify({entries:[],error:String(e.message||e)});}})()';
      const request = Promise.resolve().then(() => bridge.evaluateHostScript(script))
        .then(text => {
          const result = JSON.parse(text);
          if (!result || !Array.isArray(result.entries)) throw new Error('Invalid AE source-list response.');
          report(result.error || '');
          if (!result.error) {
            if (recent.size >= 8) recent.delete(recent.keys().next().value);
            recent.set(key, { time: Date.now(), result });
          }
          return result;
        }).catch(error => {
          report(error && error.message || String(error));
          return { entries: [], error: error && error.message || String(error) };
        })
        .finally(() => pending.delete(key));
      pending.set(key, request);
      return request;
    }
    function suggestions(ctx) {
      return load(ctx.args, ctx.name).then(result => {
        const query = ctx.query.toLowerCase();
        const entries = result.entries || [];
        if (!result.error && !entries.length && ctx.name === 'getPixels' && !ctx.args.length) {
          return [createSuggestion(ctx.range, {
            label: 'No available comps',
            insertText: ctx.originalText || '',
            filterText: ctx.originalText || ctx.query || '',
            kind: monaco.languages.CompletionItemKind.Text,
            detail: '', sortText: '0',
          })];
        }
        const matching = entries.filter(entry => entry.name.toLowerCase().includes(query));
        return matching.map(entry => createSuggestion(ctx.range, {
            label: entry.name, insertText: JSON.stringify(entry.name),
            kind: monaco.languages.CompletionItemKind.Value,
            detail: entry.detail || (ctx.args.length ? 'Layer' : 'Composition'),
            filterText: JSON.stringify(entry.name) + ' ' + entry.name,
            sortText: (entry.name.toLowerCase().startsWith(query) ? '0_' : '1_') + entry.name,
          }));
      });
    }
    return { context, suggestions, load };
  }
  return { context, createService };
})();
