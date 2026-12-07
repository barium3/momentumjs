// A Monaco content widget, anchored inside the editor rather than a modal.
window.momentumPropertyTree = (function () {
  const owners = new WeakMap();
  function split(path) {
    const parts = []; let part = '', escape = false;
    for (const ch of path) {
      if (escape) { part += ch; escape = false; }
      else if (ch === '\\') escape = true;
      else if (ch === '/') { parts.push(part); part = ''; }
      else part += ch;
    }
    parts.push(part); return parts;
  }
  function propertyNodes(entries, comp, layer) {
    const roots = [];
    for (const entry of entries) {
      let siblings = roots;
      const parts = split(entry.name);
      parts.forEach((name, i) => {
        let node = siblings.find(n => n.name === name);
        if (!node) { node = {name, children: [], expanded: false}; siblings.push(node); }
        if (i === parts.length - 1) node.args = [comp, layer, entry.name];
        siblings = node.children;
      });
    }
    return roots;
  }
  function argumentEnd(source, start) {
    const brackets = [];
    let quote = '', escape = false, comment = '';
    for (let i = start; i < source.length; i++) {
      const c = source[i], next = source[i + 1];
      if (comment) {
        if (comment === 'line' && c === '\n') comment = '';
        else if (comment === 'block' && c === '*' && next === '/') { comment = ''; i++; }
      } else if (quote) {
        if (escape) escape = false;
        else if (c === '\\') escape = true;
        else if (c === quote) quote = '';
      } else if (c === '/' && (next === '/' || next === '*')) { comment = next === '/' ? 'line' : 'block'; i++; }
      else if (c === '"' || c === "'" || c === '`') quote = c;
      else if (!brackets.length && (c === ')' || c === ';' || c === '}' || c === ']')) return i;
      else if (!brackets.length && (c === '\n' || c === '\r') &&
          /^\s*(?:function|const|let|var|return|if|for|while|class)\b/.test(source.slice(i + 1))) return i;
      else if ('([{'.includes(c)) brackets.push(c);
      else if (')]}'.includes(c)) {
        if (brackets.pop() !== {')':'(', ']':'[', '}':'{'}[c]) return -1;
      }
    }
    return !quote && !brackets.length && comment !== 'block' ? source.length : -1;
  }
  function attach(editor) {
    const service = window.momentumEditorSourceCompletions.createService({createSuggestion: (range, data) => data});
    const root = document.createElement('div');
    root.className = 'momentum-property-tree';
    root.setAttribute('role', 'tree'); root.setAttribute('aria-label', 'Property source');
    root.style.cssText = 'display:none;box-sizing:border-box;width:430px;max-width:var(--momentum-editor-overlay-max-width,calc(100vw - 40px));max-height:300px;overflow:auto;background:#252526;color:#d4d4d4;border:1px solid #454545;box-shadow:0 2px 8px #0006;z-index:60;padding:0;';
    function option(name) {
      const options = monaco.editor && monaco.editor.EditorOption;
      return options && typeof editor.getOption === 'function' ? editor.getOption(options[name]) : null;
    }
    let rowHeight = 18;
    function syncTypography() {
      const font = option('fontInfo') || {};
      const size = option('suggestFontSize') || font.fontSize || 13;
      rowHeight = option('suggestLineHeight') || font.lineHeight || 18;
      root.style.fontFamily = font.fontFamily || 'SFMono-Regular, Menlo, Monaco, Consolas, monospace';
      root.style.fontSize = size + 'px';
      root.style.lineHeight = rowHeight + 'px';
      root.style.fontWeight = font.fontWeight || 'normal';
    }
    let current = null, roots = [], rows = [], selected = 0, generation = 0, dismissed = null, disposed = false;
    const widget = {getId: () => 'momentum.propertyTree', getDomNode: () => root,
      allowEditorOverflow: false, suppressMouseDown: true,
      getPosition: () => current && root.style.display !== 'none' ? {
        position: current.model.getPositionAt(current.start), preference: [2, 1],
      } : null};
    editor.addContentWidget(widget);
    function hide() { generation++; current = null; root.style.display = 'none'; editor.layoutContentWidget(widget); }
    function paint() {
      syncTypography();
      const scroll = root.scrollTop;
      root.textContent = ''; rows = [];
      function walk(nodes, depth, parent) {
        nodes.forEach(node => {
          const row = document.createElement('div'), index = rows.length;
          const branch = !node.args;
          row.setAttribute('role', 'treeitem');
          if (branch) row.setAttribute('aria-expanded', String(!!node.expanded));
          row.setAttribute('aria-selected', String(index === selected));
          row.style.cssText = 'display:flex;align-items:center;gap:12px;cursor:pointer;white-space:nowrap;padding:0 8px;box-sizing:border-box;';
          row.style.height = rowHeight + 'px';
          row.style.paddingLeft = (8 + depth * 16) + 'px';
          row.style.background = index === selected ? '#094771' : '';
          const label = document.createElement('span');
          label.style.cssText = 'flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;';
          label.textContent = (branch ? node.expanded ? '\u25be ' : '\u25b8 ' : '  ') + node.name;
          row.appendChild(label);
          if (node.fetchArgs) {
            const detail = document.createElement('span');
            detail.style.cssText = 'flex:none;opacity:0.7;text-align:right;';
            detail.textContent = node.fetchArgs.length === 1 ? 'Composition' : 'Layer';
            row.appendChild(detail);
          }
          row.title = node.args ? node.args.join(' / ') : node.name;
          row.onmousedown = event => event.preventDefault();
          row.onclick = () => { selected = index; activate(node); };
          root.appendChild(row); rows.push({node, row, parent});
          if (node.expanded) walk(node.children || [], depth + 1, node);
        });
      }
      walk(roots, 0, null);
      root.style.display = rows.length ? 'block' : 'none';
      root.scrollTop = scroll;
      editor.layoutContentWidget(widget);
    }
    function choose(node) {
      if (!current) return;
      const model = current.model;
      const live = service.context(model, editor.getPosition());
      if (!live || live.name !== 'getProperty' || live.argumentStart !== current.start) { hide(); return; }
      const start = current.start;
      let end = argumentEnd(model.getValue(), start);
      if (end < start) return;
      const hasClosingParen = model.getValue()[end] === ')';
      if (!hasClosingParen) {
        while (end > start && /\s/.test(model.getValue()[end - 1])) end--;
      }
      const text = node.args.map(value => JSON.stringify(value)).join(', ') + (hasClosingParen ? '' : ')');
      const a = model.getPositionAt(start), b = model.getPositionAt(end);
      dismissed = {model, start}; hide();
      editor.pushUndoStop();
      editor.executeEdits('momentum.propertyTree', [{range: new monaco.Range(a.lineNumber, a.column, b.lineNumber, b.column), text}]);
      editor.pushUndoStop();
      editor.setPosition(model.getPositionAt(start + text.length + (hasClosingParen ? 1 : 0))); editor.focus();
    }
    async function activate(node) {
      if (node.args) { choose(node); return; }
      if (!node.loaded && node.fetchArgs) {
        if (node.loading) return;
        const ticket = generation; node.loading = true;
        const result = await service.load(node.fetchArgs, 'getProperty');
        node.loading = false;
        if (disposed || ticket !== generation || !current) return;
        if (result.error) return;
        node.children = node.fetchArgs.length === 1
          ? result.entries.map(e => ({name: e.name, fetchArgs: [node.name, e.name], children: []}))
          : propertyNodes(result.entries, node.fetchArgs[0], node.fetchArgs[1]);
        node.loaded = true;
      }
      node.expanded = !node.expanded; paint();
    }
    async function sync(force) {
      const model = editor.getModel(), position = editor.getPosition();
      const ctx = model && position ? service.context(model, position) : null;
      if (!ctx || ctx.name !== 'getProperty') { dismissed = null; hide(); return; }
      if (!force && dismissed && dismissed.model === model && dismissed.start === ctx.argumentStart) return;
      if (current && current.model === model && current.start === ctx.argumentStart) return;
      hide(); dismissed = null;
      current = {model, start: ctx.argumentStart};
      owners.set(model, api);
      const ticket = generation;
      editor.trigger('momentum.propertyTree', 'hideSuggestWidget', {});
      const result = await service.load([], 'getProperty');
      if (disposed || ticket !== generation || !current) return;
      roots = (result.entries || []).map(e => ({name: e.name, fetchArgs: [e.name], children: []}));
      selected = 0; paint();
    }
    const registeredModels = new Set();
    function registerModel() {
      const model = editor.getModel();
      if (model) { owners.set(model, api); registeredModels.add(model); }
    }
    const handles = [];
    handles.push(editor.onDidChangeCursorPosition(() => sync(false)));
    handles.push(editor.onDidChangeModelContent(() => sync(false)));
    handles.push(editor.onDidChangeModel(() => { hide(); registerModel(); sync(false); }));
    handles.push(editor.onKeyDown(event => {
      if (!current || root.style.display === 'none') return;
      const keyboard = event.browserEvent;
      if (keyboard.isComposing || keyboard.metaKey || keyboard.ctrlKey || keyboard.altKey || keyboard.shiftKey) return;
      const key = keyboard.key;
      if (!['ArrowUp','ArrowDown','ArrowLeft','ArrowRight','Enter','Escape'].includes(key)) return;
      event.preventDefault(); event.stopPropagation();
      if (key === 'Escape') { dismissed = {model: current.model, start: current.start}; hide(); return; }
      if (key === 'ArrowDown') selected = Math.min(rows.length - 1, selected + 1);
      else if (key === 'ArrowUp') selected = Math.max(0, selected - 1);
      else if (key === 'Enter') { if (rows[selected]) activate(rows[selected].node); return; }
      else if (key === 'ArrowRight') {
        const node = rows[selected] && rows[selected].node;
        if (node && !node.args && !node.expanded) { activate(node); return; }
        selected = Math.min(rows.length - 1, selected + 1);
      } else if (rows[selected]) {
        const entry = rows[selected];
        if (entry.node.expanded) entry.node.expanded = false;
        else if (entry.parent) selected = rows.findIndex(r => r.node === entry.parent);
      }
      paint(); if (rows[selected]) rows[selected].row.scrollIntoView({block:'nearest'});
    }));
    function outside(event) {
      if (current && !root.contains(event.target) && !editor.getDomNode().contains(event.target)) {
        dismissed = {model: current.model, start: current.start}; hide();
      }
    }
    root.addEventListener('wheel', event => event.stopPropagation());
    document.addEventListener('mousedown', outside, true);
    const api = {open: () => sync(true), dispose() {
      disposed = true; hide(); handles.forEach(d => d.dispose());
      document.removeEventListener('mousedown', outside, true);
      registeredModels.forEach(model => { if (owners.get(model) === api) owners.delete(model); });
      editor.removeContentWidget(widget);
    }};
    registerModel();
    return api;
  }
  return {attach, open(model) { const owner = owners.get(model); if (!owner) return false; owner.open(); return true; },
    propertyNodes, argumentEnd};
})();
