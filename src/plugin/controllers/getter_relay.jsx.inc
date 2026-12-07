R"MRELAY(function(compId, sourceId) {
  var comp = app.project.itemByID(compId);
  var source = app.project.layerByID(sourceId);
  if (!(comp instanceof CompItem) || !source || source.containingComp.id !== compId)
    throw Error("The selected pixel source is unavailable.");
  var tag = "Momentum pixel source v1/" + compId + "/" + sourceId;
  var collapsed = source.matchName === "ADBE Vector Layer" ||
    source.matchName === "ADBE Text Layer" || source.collapseTransformation;
  var width = collapsed ? comp.width : source.width;
  var height = collapsed ? comp.height : source.height;
  if (!width || !height) throw Error("The selected layer has no 2D pixel surface.");
  var relay = null, solid = null, created = false;
  for (var i = 1; i <= comp.numLayers; i++) {
    var candidate = comp.layer(i);
    if (candidate.comment === tag && candidate.source && candidate.source.comment === tag) {
      relay = candidate;
      break;
    }
  }
  try {
    if (!relay) {
      relay = comp.layers.addSolid([0,0,0], "Momentum pixel source " + sourceId,
        width, height, collapsed ? comp.pixelAspect : source.source.pixelAspect, comp.duration);
      created = true;
      solid = relay.source;
      solid.comment = relay.comment = tag;
      relay.moveToEnd();
    }
    relay.locked = false;
    relay.enabled = false;
    relay.guideLayer = true;
    relay.shy = true;
    relay.startTime = 0;
    relay.inPoint = 0;
    relay.outPoint = comp.duration;
    relay.source.width = width;
    relay.source.height = height;
    relay.source.pixelAspect = collapsed ? comp.pixelAspect : source.source.pixelAspect;
    var effects = relay.property("ADBE Effect Parade");
    var channels = effects.property("ADBE Set Channels");
    if (!channels) channels = effects.addProperty("ADBE Set Channels");
    if (!channels || effects.numProperties !== 1)
      throw Error("The managed Momentum pixel source was modified.");
    // Each PF_LAYER is a fixed reference that AE remaps when layers move.
    // The Getter's own HOLD stream selects the appropriate relay per frame.
    for (var c = 0; c < 4; c++) {
      channels.property(c * 2 + 1).setValue(source.index);
      channels.property(c * 2 + 2).setValue(c + 1);
    }
    channels.enabled = true;
    relay.locked = true;
    return String(relay.id);
  } catch (e) {
    if (created && relay) {
      relay.locked = false;
      relay.remove();
      if (solid && solid.usedIn.length === 0) solid.remove();
    } else if (relay) relay.locked = true;
    throw e;
  }
})MRELAY"
