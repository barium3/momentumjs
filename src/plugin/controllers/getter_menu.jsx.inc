R"MMENU(function(field, previous, ownerCompId, ownerLayerId) {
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
  previous = previous || {};
  var entries = [], comp = null, i;
  function containsOwner(source, seen) {
    if (!(source instanceof CompItem)) return false;
    if (source.id === ownerCompId) return true;
    if (seen[source.id]) return false;
    seen[source.id] = true;
    for (var n = 1; n <= source.numLayers; n++) {
      if (containsOwner(source.layer(n).source, seen)) return true;
    }
    return false;
  }
  function binding(c, l) {
    return {version:1, compId:c.id, layerId:l ? l.id : 0, comp:c.name,
      layer:l ? l.name : '', propertyPath:'', type:'pixels', path:[]};
  }
  function add(label, value, selected, enabled) {
    entries.push({label:label, binding:value ? json(value) : '', selected:!!selected, enabled:enabled !== false});
  }
  for (i = 1; i <= app.project.numItems; i++) {
    var item = app.project.item(i);
    if (item instanceof CompItem && item.id === previous.compId) comp = item;
  }
  if (field === 0) {
    add('None', null, !previous.compId);
    for (i = 1; i <= app.project.numItems; i++) {
      var c = app.project.item(i);
      if (!(c instanceof CompItem)) continue;
      var value = binding(c, null);
      // The composition can be selected before choosing a safe layer within it.
      if (containsOwner(c, {})) value.type = 'pending-pixels';
      add(c.name, value, c.id === previous.compId);
    }
  } else if (field === 1 && comp) {
    add('Entire composition', binding(comp, null),
      !previous.layerId && previous.type === 'pixels', !containsOwner(comp, {}));
    for (i = 1; i <= comp.numLayers; i++) {
      var l = comp.layer(i);
      if (String(l.comment || '').indexOf('Momentum pixel source v1/') === 0) continue;
      var enabled = l.id !== ownerLayerId && !containsOwner(l.source, {});
      add(i + '. ' + l.name, binding(comp, l), l.id === previous.layerId, enabled);
    }
  }
  return json(entries);
})MMENU"
