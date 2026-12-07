R"MGETTER(function(previous, wheelPath, selectors) {
  function quote(s) {
    return '"' + String(s).replace(/[\\"\x00-\x1f]/g, function(c) {
      if (c === '"' || c === '\\') return '\\' + c;
      return '\\u' + ('0000' + c.charCodeAt(0).toString(16)).slice(-4);
    }) + '"';
  }
  function json(v) {
    if (v === null) return 'null';
    if (typeof v === 'string') return quote(v);
    if (typeof v === 'number' || typeof v === 'boolean') return String(v);
    var out = [], i, k;
    if (v instanceof Array) {
      for (i = 0; i < v.length; i++) out.push(json(v[i]));
      return '[' + out.join(',') + ']';
    }
    for (k in v) if (v.hasOwnProperty(k)) out.push(quote(k) + ':' + json(v[k]));
    return '{' + out.join(',') + '}';
  }
  function propertyType(p) {
    switch (p.propertyValueType) {
      case PropertyValueType.OneD: return 'number';
      case PropertyValueType.TwoD: case PropertyValueType.TwoD_SPATIAL: return 'vector2';
      case PropertyValueType.ThreeD: case PropertyValueType.ThreeD_SPATIAL: return 'vector3';
      case PropertyValueType.COLOR: return 'color';
      case PropertyValueType.SHAPE: return 'path';
      case PropertyValueType.TEXT_DOCUMENT: return 'text';
      case PropertyValueType.LAYER_INDEX: return 'layer';
      case PropertyValueType.MASK_INDEX: return 'mask';
    }
    return null;
  }
  function makeBinding(comp, layer, prop) {
    var path = [], labels = [], type = propertyType(prop);
    if (!type) throw Error('This property type is not supported.');
    if (previous && previous.type && previous.type !== type)
      throw Error('Choose another ' + previous.type + ' property, or select None first.');
    var cursor = prop;
    while (cursor && cursor.parentProperty) {
      path.unshift({ index: cursor.propertyIndex, matchName: cursor.matchName,
        name: cursor.name, indexed: cursor.parentProperty.propertyType === PropertyType.INDEXED_GROUP });
      labels.unshift(cursor.name);
      cursor = cursor.parentProperty;
    }
    return { version: 1, compId: comp.id, layerId: layer ? layer.id : 0,
      comp: comp.name, layer: layer ? layer.name : '', propertyPath: labels.join(' / '), type: type, path: path };
  }
  var chosen = 'cancel', active = app.project.activeItem;
  var win = new Window('dialog', 'Property source');
  win.orientation = 'column'; win.alignChildren = 'fill';
  win.spacing = 6; win.margins = 12;
  var comps = win.add('dropdownlist', undefined, []);
  var layers = win.add('dropdownlist', undefined, []);
  // Keep long item names from changing geometry during first activation.
  comps.preferredSize = [440, 24]; layers.preferredSize = [440, 24];
  comps.minimumSize = [440, 24]; layers.minimumSize = [440, 24];
  comps.maximumSize = [440, 24]; layers.maximumSize = [440, 24];
  var treeHost = win.add('group');
  var tree = null, treeCache = {};
  treeHost.orientation = 'stack'; treeHost.alignChildren = 'fill';
  treeHost.margins = 0;
  treeHost.preferredSize = [440, 220];
  treeHost.minimumSize = [440, 220]; treeHost.maximumSize = [440, 220];
  // ScriptUI's multiline EditText changes its own scroll offset on mouseout.
  // Draw only the visible lines here; the scrollbar owns the sole offset.
  var preview = win.add('group');
  var previewCanvas = null, previewScroll = null, previewTextValue = '';
  var previewLines = [], previewOffset = 0;
  var previewLineHeight = 18, previewWidth = 424;
  var nativeWheelFile = wheelPath ? new File(wheelPath) : null;
  var nativeWheelTotal = 0;
  function syncNativeWheel() {
    if (!nativeWheelFile || !nativeWheelFile.exists || !nativeWheelFile.open('r')) return;
    var value = parseFloat(nativeWheelFile.read());
    nativeWheelFile.close();
    if (isNaN(value) || value === nativeWheelTotal) return;
    var delta = value - nativeWheelTotal;
    nativeWheelTotal = value;
    var limit = Math.max(0, previewLines.length * previewLineHeight + 10 - 120);
    previewOffset = Math.max(0, Math.min(limit, previewOffset + delta));
    previewScroll.value = previewOffset;
  }
  preview.orientation = 'row'; preview.alignChildren = 'fill';
  preview.spacing = 0; preview.margins = 0;
  preview.preferredSize = [440, 120];
  preview.minimumSize = [440, 120]; preview.maximumSize = [440, 120];
  previewCanvas = preview.add('customView', [0, 0, previewWidth, 120]);
  previewCanvas.preferredSize = [previewWidth, 120];
  previewCanvas.minimumSize = [previewWidth, 120];
  previewCanvas.maximumSize = [previewWidth, 120];
  // Scrollbar orientation is fixed from its bounds when ScriptUI creates it.
  previewScroll = preview.add('scrollbar', [previewWidth, 0, 440, 120], 0, 0, 1);
  previewScroll.preferredSize = [16, 120];
  previewScroll.minimumSize = [16, 120];
  previewScroll.maximumSize = [16, 120];
  previewScroll.stepdelta = 2; previewScroll.jumpdelta = 90;
  previewCanvas.onDraw = function() {
    syncNativeWheel();
    var g = previewCanvas.graphics;
    var bg = g.newBrush(g.BrushType.SOLID_COLOR, [0.10, 0.10, 0.10, 1]);
    var border = g.newPen(g.PenType.SOLID_COLOR, [0.23, 0.23, 0.23, 1], 1);
    var ink = g.newPen(g.PenType.SOLID_COLOR, [0.72, 0.72, 0.72, 1], 1);
    g.newPath(); g.rectPath(0, 0, previewWidth, 120); g.fillPath(bg); g.strokePath(border);
    var first = Math.floor(previewOffset / previewLineHeight);
    for (var i = first; i < previewLines.length &&
         5 + i * previewLineHeight - previewOffset < 120; i++)
      g.drawString(previewLines[i], ink, 10,
        5 + i * previewLineHeight - previewOffset);
  };
  function scrollTo(value) {
    var limit = Math.max(0, previewLines.length * previewLineHeight + 10 - 120);
    var next = Math.max(0, Math.min(limit, value));
    if (next === previewOffset) return;
    previewOffset = next;
    previewScroll.value = next;
    previewCanvas.notify('onDraw');
  }
  previewScroll.onChanging = previewScroll.onChange = function() {
    scrollTo(previewScroll.value);
  };
  // Some hosts provide a wheel event directly. AE uses the native bridge.
  function wheel(e) {
    var delta = typeof e.deltaY === 'number' ? e.deltaY :
      typeof e.wheelDelta === 'number' ? -e.wheelDelta / 4 :
      typeof e.detail === 'number' ? e.detail * 8 : 0;
    if (delta) scrollTo(previewOffset + delta);
  }
  var wheelNames = ['wheel', 'mousewheel', 'scrollwheel'];
  for (var wheelIndex = 0; wheelIndex < wheelNames.length; wheelIndex++) {
    try { previewCanvas.addEventListener(wheelNames[wheelIndex], wheel); }
    catch (ignored) {}
  }
  var dragY = null;
  previewCanvas.addEventListener('mousedown', function(e) {
    if (e.button === 1) dragY = e.screenY;
  });
  previewCanvas.addEventListener('mousemove', function(e) {
    if (dragY === null) return;
    scrollTo(previewOffset + dragY - e.screenY);
    dragY = e.screenY;
  });
  previewCanvas.addEventListener('mouseup', function() { dragY = null; });
  previewCanvas.addEventListener('mouseout', function() { dragY = null; });
  function measurePreviewWidth(text) {
    var size = previewCanvas.graphics.measureString(text);
    return typeof size.width === 'number' ? size.width : size[0];
  }
  function wrapPreview(text) {
    var source = String(text).split(/\r\n|\r|\n/), lines = [];
    var maxWidth = previewWidth - 22;
    for (var i = 0; i < source.length; i++) {
      var remaining = source[i];
      if (!remaining.length) { lines.push(''); continue; }
      while (remaining.length) {
        if (measurePreviewWidth(remaining) <= maxWidth) {
          lines.push(remaining); break;
        }
        var lo = 1, hi = remaining.length, count = 1;
        while (lo <= hi) {
          var middle = Math.floor((lo + hi) / 2);
          if (measurePreviewWidth(remaining.slice(0, middle)) <= maxWidth) {
            count = middle; lo = middle + 1;
          } else hi = middle - 1;
        }
        lines.push(remaining.slice(0, count));
        remaining = remaining.slice(count);
      }
    }
    return lines;
  }
  function showPreview(text) {
    if (previewTextValue === text) return;
    previewTextValue = text;
    previewLines = text ? wrapPreview(text) : [];
    previewOffset = 0;
    previewScroll.maxvalue = Math.max(0,
      previewLines.length * previewLineHeight + 10 - 120);
    previewScroll.value = 0;
    previewCanvas.notify('onDraw');
  }
  var message = win.add('statictext', undefined, ''); message.characters = 58;
  var actions = win.add('group');
  actions.orientation = 'row'; actions.alignChildren = ['left', 'center'];
  actions.spacing = 0; actions.margins = [6, 5, 6, 5];
  actions.preferredSize = [440, 40];
  actions.minimumSize = [440, 40]; actions.maximumSize = [440, 40];
  var cancel = actions.add('button', undefined, 'Cancel', { name: 'cancel' });
  var spacer = actions.add('group');
)MGETTER"
R"MGETTER(  spacer.preferredSize = [156, 1];
  spacer.minimumSize = [156, 1]; spacer.maximumSize = [156, 1];
  var confirm = actions.add('button', undefined, 'Select', { name: 'ok' });
  cancel.preferredSize = confirm.preferredSize = [136, 30];
  cancel.minimumSize = confirm.minimumSize = [136, 30];
  cancel.maximumSize = confirm.maximumSize = [136, 30];
  function canSelect() {
    if (!comps.selection) return false;
    if (!comps.selection.sourceComp) return true; // None clears the binding.
    if (!layers.selection) return false;
    var p = tree && tree.selection ? tree.selection.sourceProperty : null;
    var type = p && p.propertyType === PropertyType.PROPERTY ? propertyType(p) : null;
    return !!type && !(previous && previous.type && previous.type !== type);
  }
  function updateSelect() {
    confirm.enabled = canSelect();
  }
  function attempt(comp, layer, prop) {
    try { chosen = json(makeBinding(comp, layer, prop)); win.close(1); }
    catch (e) { message.text = e.message; }
  }
  function applicable(p, layer) {
    if (p.matchName === "Momentum" || p.matchName === "ADBE Layer Styles") return false;
    // AE exposes these groups even when the layer cannot use them.
    if (p.matchName === 'ADBE Audio Group') return layer.hasAudio === true;
    if (p.matchName === 'ADBE Material Options Group')
      return layer.threeDLayer === true || layer.threeDPerChar === true;
    if (p.matchName === 'ADBE Time Remapping') return layer.timeRemapEnabled === true;
    return true;
  }
  function previewValue(p) {
    var v = p.value, type = propertyType(p), i;
    if (v === null || v === undefined) throw Error('Value unavailable.');
    if (type === 'path') return { closed: v.closed, vertices: v.vertices,
      inTangents: v.inTangents, outTangents: v.outTangents };
    if (type === 'text') return { text: String(v.text) };
    if (type === 'color') {
      var color = [];
      for (i = 0; i < v.length; i++) color.push(v[i] * 255);
      return color;
    }
    if (type === 'layer') {
      var comp = comps.selection.sourceComp;
      return { layerId: v ? comp.layer(v).id : 0 };
    }
    // ExtendScript exposes a mask index, not the native stable mask ID.
    if (type === 'mask') throw Error('getter.value() returns { "maskId": <native mask ID> }. This ID is unavailable in this preview.');
    return v;
  }
  function pretty(v, indent) {
    if (!v || typeof v !== 'object') return json(v);
    var parts = [], k, next = indent + '  ';
    if (v instanceof Array) {
      for (k = 0; k < v.length; k++) parts.push(pretty(v[k], next));
      if (!v.length || typeof v[0] !== 'object') return '[' + parts.join(', ') + ']';
      return '[\n' + next + parts.join(',\n' + next) + '\n' + indent + ']';
    }
    for (k in v) if (v.hasOwnProperty(k)) parts.push(quote(k) + ': ' + pretty(v[k], next));
    return '{\n' + next + parts.join(',\n' + next) + '\n' + indent + '}';
  }
  function updatePreview() {
    updateSelect();
    var p = tree.selection ? tree.selection.sourceProperty : null;
    if (!p || p.propertyType !== PropertyType.PROPERTY) {
      showPreview(''); return;
    }
    try { showPreview(pretty(previewValue(p), '')); }
    catch (e) { showPreview(e.message); }
  };
  function collect(group, layer, restoreDepth) {
    var result = [];
    for (var i = 1; i <= group.numProperties; i++) {
      var p;
      try { p = group.property(i); } catch (e) { continue; }
      if (!p || !applicable(p, layer)) continue;
      var isGroup = p.propertyType !== PropertyType.PROPERTY;
      if (!isGroup && !propertyType(p)) continue;
      var selector = restoreDepth >= 0 && selectors ? selectors[restoreDepth] : null;
      var matches = selector != null && (selector === p.matchName || selector === p.propertyIndex);
      var nested = isGroup ? collect(p, layer, matches ? restoreDepth + 1 : -1) : null;
      if (isGroup && !nested.length) continue;
      // Elided groups are structural parents, not timeline UI rows. Retain
      // the original property objects so binding still includes those parents.
      if (isGroup && p.elided) result = result.concat(nested);
      else result.push({ property: p, children: nested,
        expanded: matches && isGroup, selected: matches && !isGroup && restoreDepth + 1 === selectors.length, label: p.name });
    }
    return result;
  }
  // Render disclosure glyphs inside list text padding. Native TreeView clips
  // its root disclosure controls in AE; moving the outer frame cannot fix it.
  function buildRows(list, entries) {
    var rebuilding = false;
    function render(restore) {
      rebuilding = true;
      list.removeAll();
      function addRows(nodes, depth) {
        for (var i = 0; i < nodes.length; i++) {
          var entry = nodes[i], prefix = '  ';
          for (var j = 0; j < depth; j++) prefix += '    ';
          var row = list.add('item', prefix +
            (entry.children ? (entry.expanded ? '\u25be  ' : '\u25b8  ') : '    ') + entry.label);
          row.sourceProperty = entry.property;
          row.entry = entry;
          if (restore && entry.selected) list.selection = row;
          if (entry.children && entry.expanded) addRows(entry.children, depth + 1);
        }
      }
      addRows(entries, 0);
      rebuilding = false;
    }
    list.onChange = function() {
      if (rebuilding) return;
      var row = list.selection;
      if (row && row.entry.children) {
        row.entry.expanded = !row.entry.expanded;
        render();
      }
      updatePreview();
    };
    render(true);
  }
  var updating = false, shownComp = null, shownLayer = null;
  function refreshTree() {
    var layer = layers.selection ? layers.selection.sourceLayer : null;
    if (layer === shownLayer) { updateSelect(); return; }
    message.text = '';
    var key = layer ? String(comps.selection.sourceComp.id) + ':' + layer.id : 'empty';
    var next = treeCache[key];
    if (!next) {
      // Keep the old tree painted while building the next one off-screen.
      var restore = layer && previous && previous.layerId === layer.id &&
        previous.compId === comps.selection.sourceComp.id;
      var entries = layer ? collect(layer, layer, restore ? 0 : -1) : [];
      next = treeHost.add('listbox', undefined, [], { multiselect: false });
      next.visible = false;
      next.preferredSize = [440, 220];
      next.minimumSize = [440, 220]; next.maximumSize = [440, 220];
      buildRows(next, entries);
      treeCache[key] = next;
      treeHost.layout.layout(true);
    }
    var old = tree;
    tree = next; shownLayer = layer;
    next.visible = true;
    if (old && old !== next) old.visible = false;
    updatePreview();
  }

  function refreshLayers() {
    var comp = comps.selection ? comps.selection.sourceComp : null;
    if (comp === shownComp) return;
    shownComp = comp;
    layers.removeAll();
    var target = 0;
    if (comp) {
      for (var i = 1; i <= comp.numLayers; i++) {
        var layer = comp.layer(i);
        if (String(layer.comment || '').indexOf('Momentum pixel source v1/') === 0) continue;
        var item = layers.add('item', i + '. ' + layer.name);
        item.sourceLayer = layer;
        if (previous && layer.id === previous.layerId) target = item.index;
      }
    }
    if (layers.items.length) layers.selection = target;
    refreshTree();
  }
  layers.onChange = function() {
    if (updating) return;
    updating = true;
    try { refreshTree(); } finally { updating = false; }
  };
  comps.onChange = function() {
    if (updating) return;
    updating = true;
    try { refreshLayers(); } finally { updating = false; }
  };
  function populate() {
    if (updating) return;
    updating = true;
    try {
      var selectedComp = comps.selection ? comps.selection.sourceComp : null;
      comps.removeAll(); var target = 0;
      comps.add('item', 'None').sourceComp = null;
      for (var i = 1; i <= app.project.numItems; i++) {
        var comp = app.project.item(i);
        if (!(comp instanceof CompItem)) continue;
        var item = comps.add('item', comp.name); item.sourceComp = comp;
        if ((selectedComp && comp === selectedComp) || (!selectedComp &&
            ((previous && comp.id === previous.compId) || (!previous && comp === active)))) target = item.index;
      }
      if (comps.items.length) comps.selection = target;
      refreshLayers();
    } finally { updating = false; }
  }
  confirm.onClick = function() {
    if (!canSelect()) return;
    if (comps.selection && !comps.selection.sourceComp) {
      chosen = 'clear'; win.close(1); return;
    }
    if (!comps.selection || !layers.selection) { message.text = 'Choose a source.'; return; }
    var prop = tree && tree.selection ? tree.selection.sourceProperty : null;
    if (!prop || prop.propertyType !== PropertyType.PROPERTY) { message.text = 'Choose a property.'; return; }
    attempt(comps.selection.sourceComp, layers.selection.sourceLayer, prop);
  };
  cancel.onClick = function() { win.close(0); };
  populate();
  updateSelect();
  // Complete the initial layout before centering/showing the native dialog.
  win.layout.layout(true);
  win.center(); win.show(); return chosen;
})MGETTER"
