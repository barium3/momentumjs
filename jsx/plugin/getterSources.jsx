// Shared by source completions and binding creation. No render-time name search.
var MomentumGetterSources = (function () {
  function type(p) {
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
  function unique(items, name, kind) {
    var matches = [];
    for (var i = 0; i < items.length; i++)
      if (items[i].name === name) matches.push(items[i]);
    if (matches.length !== 1) throw Error(kind + ' "' + name + '": ' +
      (matches.length ? 'ambiguous name (' + matches.length + ' matches).' : 'not found.'));
    return matches[0];
  }
  function comps() {
    var out = [];
    for (var i = 1; i <= app.project.numItems; i++) {
      var item = app.project.item(i);
      if (item instanceof CompItem) out.push(item);
    }
    return out;
  }
  function layers(comp) {
    var out = [];
    for (var i = 1; i <= comp.numLayers; i++) {
      var layer = comp.layer(i);
      if (String(layer.comment || '').indexOf('Momentum pixel source v1/') !== 0) out.push(layer);
    }
    return out;
  }
  function applicable(p, layer) {
    if (p.matchName === 'ADBE Audio Group') return layer.hasAudio === true;
    if (p.matchName === 'ADBE Material Options Group') return !!(layer.threeDLayer || layer.threeDPerChar);
    if (p.matchName === 'ADBE Time Remapping') return layer.timeRemapEnabled === true;
    return true;
  }
  function transparent(p) {
    return p.elided || p.matchName === 'ADBE Root Vectors Group' ||
      p.matchName === 'ADBE Vectors Group';
  }
  function children(group, layer, flatten) {
    var out = [];
    for (var i = 1; i <= group.numProperties; i++) {
      var p = group.property(i);
      if (!p || !applicable(p, layer)) continue;
      if (flatten && p.propertyType !== PropertyType.PROPERTY && transparent(p))
        out = out.concat(children(p, layer, true));
      else out.push(p);
    }
    return out;
  }
  function splitPath(path) {
    if (path instanceof Array) {
      if (!path.length) throw Error('Property path must not be empty.');
      for (var k = 0; k < path.length; k++)
        if (typeof path[k] !== 'string' || !path[k]) throw Error('Property path segments must be nonempty strings.');
      return path;
    }
    if (typeof path !== 'string' || !path) throw Error('Property path must be a nonempty string.');
    var out = [], part = '', escaped = false;
    for (var i = 0; i < path.length; i++) {
      var c = path.charAt(i);
      if (escaped) { if (c !== '/' && c !== '\\') throw Error('Invalid path escape.'); part += c; escaped = false; }
      else if (c === '\\') escaped = true;
      else if (c === '/') { if (!part) throw Error('Empty property path segment.'); out.push(part); part = ''; }
      else part += c;
    }
    if (escaped || !part) throw Error('Invalid property path.');
    out.push(part); return out;
  }
  function escapeName(name) { return String(name).replace(/\\/g, '\\\\').replace(/\//g, '\\/'); }
  function defaultLeaf(p) {
    // Only a Bezier path group has an implicit leaf. No generic "first child".
    if (p.matchName === 'ADBE Vector Shape - Group') return p.property('ADBE Vector Shape');
    return p;
  }
  function resolveProperty(layer, path) {
    var parts = splitPath(path), current = layer;
    for (var i = 0; i < parts.length; i++) {
      if (current.propertyType === PropertyType.PROPERTY) throw Error('Path continues beyond a property.');
      var direct = children(current, layer, false), flat = children(current, layer, true), candidates = [];
      // Allow both explicit containers and semantic paths, without choosing
      // direct matches over equally named transparent descendants.
      for (var j = 0; j < direct.length; j++)
        if (transparent(direct[j]) && direct[j].name === parts[i]) candidates.push(direct[j]);
      candidates = candidates.concat(flat);
      current = unique(candidates, parts[i], 'Property');
    }
    current = defaultLeaf(current);
    if (!current || current.propertyType !== PropertyType.PROPERTY || !type(current))
      throw Error('Select a supported leaf property; this group has no default value.');
    return current;
  }
  function binding(kind, args) {
    if (!(args instanceof Array) || !args.length) return null;
    var pixels = kind === 'pixelGetter';
    if ((pixels && args.length !== 1 && args.length !== 2) || (!pixels && args.length !== 3))
      throw Error(pixels ? 'getPixels expects (comp[, layer]).' : 'getProperty expects (comp, layer, path).');
    for (var i = 0; i < Math.min(args.length, 2); i++)
      if (typeof args[i] !== 'string' || !args[i]) throw Error('Composition and layer names must be nonempty strings.');
    var comp = unique(comps(), args[0], 'Composition');
    var layer = args.length > 1 ? unique(layers(comp), args[1], 'Layer') : null;
    var prop = pixels ? null : resolveProperty(layer, args[2]);
    var path = [], names = [], cursor = prop;
    while (cursor && cursor.parentProperty) {
      path.unshift({index:cursor.propertyIndex,matchName:cursor.matchName,name:cursor.name,
        indexed:cursor.parentProperty.propertyType === PropertyType.INDEXED_GROUP});
      names.unshift(cursor.name); cursor = cursor.parentProperty;
    }
    return {version:1,compId:comp.id,layerId:layer ? layer.id : 0,comp:comp.name,
      layer:layer ? layer.name : '',propertyPath:names.join(' / '),type:pixels ? 'pixels' : type(prop),path:path};
  }
  function prepare(bundle) {
    var configs = bundle && bundle.controller && bundle.controller.configs || [];
    for (var i = 0; i < configs.length; i++) {
      var cfg = configs[i];
      if (cfg.type !== 'pixelGetter' && cfg.type !== 'propertyGetter') continue;
      delete cfg.getterBinding;
      if (cfg.sourceArgs && cfg.sourceArgs.length)
        cfg.getterBinding = JSON.stringify(binding(cfg.type, cfg.sourceArgs));
    }
  }
  function containsComp(source, ownerComp, seen) {
    if (!(source instanceof CompItem)) return false;
    if (source.id === ownerComp.id) return true;
    if (seen[source.id]) return false;
    seen[source.id] = true;
    for (var i = 1; i <= source.numLayers; i++)
      if (containsComp(source.layer(i).source, ownerComp, seen)) return true;
    return false;
  }
  function safePixelLayer(layer, owner) {
    return layer.id !== owner.layer.id && !containsComp(layer.source, owner.comp, {});
  }
  function hasSelectablePixelLayer(comp, owner) {
    var options = layers(comp), counts = {};
    for (var i = 0; i < options.length; i++) {
      var key = '$' + options[i].name;
      counts[key] = (counts[key] || 0) + 1;
    }
    for (var j = 0; j < options.length; j++)
      if (counts['$' + options[j].name] === 1 && safePixelLayer(options[j], owner)) return true;
    return false;
  }
  function hiddenProperty(p) {
    for (var cursor = p; cursor; cursor = cursor.parentProperty)
      if (cursor.matchName === 'Momentum' || cursor.matchName === 'ADBE Layer Styles') return true;
    return false;
  }
  function catalog(args, kind, owner) {
    var entries = [], list, i;
    if (!args.length) list = comps();
    else {
      var comp = unique(comps(), args[0], 'Composition');
      if (args.length === 1) list = layers(comp);
      else {
        var layer = unique(layers(comp), args[1], 'Layer');
        function walk(group, segments) {
          var kids = children(group, layer, true);
          for (var j = 0; j < kids.length; j++) {
            var p = kids[j], next = segments.concat([p.name]), leaf = defaultLeaf(p);
            if (hiddenProperty(p)) continue;
            if (leaf && leaf.propertyType === PropertyType.PROPERTY && type(leaf)) {
              var encoded = [];
              for (var k = 0; k < next.length; k++) encoded.push(escapeName(next[k]));
              var text = encoded.join('/');
              try { resolveProperty(layer, text); entries.push({name:text,detail:type(leaf)}); } catch (ignored) {}
            } else if (p.propertyType !== PropertyType.PROPERTY) walk(p, next);
          }
        }
        walk(layer, []); return entries;
      }
    }
    for (i = 0; i < list.length; i++) {
      var entry = {name:list[i].name};
      if (owner && kind === 'getPixels') {
        if (!args.length && containsComp(list[i], owner.comp, {})) {
          if (!hasSelectablePixelLayer(list[i], owner)) continue;
          entry.detail = 'Composition · choose a layer';
        }
        if (args.length === 1 && !safePixelLayer(list[i], owner)) continue;
      }
      try { unique(list, entry.name, 'Source'); entries.push(entry); } catch (ignored) {}
    }
    return entries;
  }
  return {binding:binding,prepare:prepare,catalog:catalog,resolveProperty:resolveProperty};
})();
function getMomentumGetterSources(encodedArgs) {
  try {
    var request = JSON.parse(decodeURIComponent(encodedArgs));
    var args = request.args;
    if (!(args instanceof Array)) throw Error("Invalid getter source request.");
    var owner = null;
    if (request.owner) {
      owner = _momentumResolveStoredCodeEditTarget(request.owner.sessionToken, request.owner.locator);
      if (!owner) throw Error('The edited effect is unavailable. Reopen Edit Code.');
    }
    return JSON.stringify({entries:MomentumGetterSources.catalog(args, request.kind, owner)});
  }
  catch (e) { return JSON.stringify({entries:[],error:String(e.message || e)}); }
}

var MomentumGetterSourcesVersion = 5;
