R"MCLEAN(function(referenced, legacySources) {
  if (!app.project || app.isRenderEngine || app.project.renderQueue.rendering) return "0";
  var keep = {}, prefix = "Momentum pixel source v1/";
  for (var n = 0; n < referenced.length; n++) keep[referenced[n]] = true;
  var protectedTags = {};
  for (var s = 0; legacySources && s < legacySources.length; s++)
    protectedTags[prefix + legacySources[s][0] + "/" + legacySources[s][1]] = true;
  // Gather first: removing a solid item changes project item indices.
  var unused = [];
  for (var i = 1; i <= app.project.numItems; i++) {
    var comp = app.project.item(i);
    if (!(comp instanceof CompItem)) continue;
    for (var j = 1; j <= comp.numLayers; j++) {
      var layer = comp.layer(j);
      if (keep[layer.id] || !layer.locked || layer.enabled || !layer.guideLayer) continue;
      var tag = String(layer.comment || "");
      if (protectedTags[tag] || tag.indexOf(prefix + comp.id + "/") !== 0 || !layer.source ||
          layer.source.comment !== tag || !(layer.source.mainSource instanceof SolidSource)) continue;
      var effects = layer.property("ADBE Effect Parade");
      if (effects.numProperties === 1 && effects.property(1).matchName === "ADBE Set Channels")
        unused.push(layer);
    }
  }
  if (unused.length) {
    app.beginUndoGroup("Remove unused Momentum pixel sources");
    try {
      for (var k = 0; k < unused.length; k++) {
        var relay = unused[k], solid = relay.source;
        relay.locked = false;
        relay.remove();
        if (!solid.usedIn.length) solid.remove();
      }
    } finally { app.endUndoGroup(); }
  }
  return String(unused.length);
})MCLEAN"
