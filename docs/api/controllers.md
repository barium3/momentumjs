# Controllers

Controllers are one of Momentum's core features because they make it possible to drive sketch variables with After Effects keyframes.

In vector mode, controllers are AE expression controls on a dedicated `__controller__` layer.

In bitmap mode, controllers are plugin controls on the bitmap effect layer.
Existing sliders, checkboxes, points, selections, colors, angles, Code and
Restart retain their original controls and native keyframe stopwatches.
Pixel getters use composition/layer dropdowns on a separate control row.
Property getters show the selected property name and its source below **Choose property...**. The summary follows the current source keyframe. Reopen the picker to see the selected property in its tree and preview its value.
Their native source parameters retain stopwatches and hold keyframes.

In both cases, sketch code reads the host-side control values back into the runtime.

Bitmap controller objects also expose `changed(callback)`. The callback runs
only when the value checked out from After Effects actually changes, which
provides an event phase for `redraw()` or `loop()` while a sketch is paused.
This method is Bitmap-only because Vector mode uses AE expressions rather than
a persistent JavaScript event runtime.

---

## Overview

Controller APIs:

- `createSlider([min], [max], [value], [step])`
- `createAngle([defaultDegrees])`
- `createColorPicker(...)`
- `createCheckbox([label], [checked])`
- `createSelect()`
- `createPoint([defaultX], [defaultY])`
- `getPixels([comp[, layer]])` (Bitmap only)
- `getProperty()` / `getProperty(comp, layer, path)` (Bitmap only)

Pixel/Property Getters share the sketch's sixteen-control pool with the other
controller types.

---

## `getPixels(comp?, layer?)`

Mode: Bitmap

Creates a controller that reads pixels from an AE composition or layer.

```js
const source = getPixels();
const comp = getPixels("Source Comp");
const layer = getPixels("Source Comp", "Shape Layer 1");
```

Omit `layer` to read the entire composition, or omit both arguments to choose
in Effect Controls. Names must uniquely identify the source.

Arguments set the initial source. Later panel selections and source keyframes
take precedence. To change an existing effect's source, use Effect Controls;
changing these arguments through Edit Code is not supported.

### Methods

| Method | Returns |
|---|---|
| `value()` | Current frame as an `Image`, or `null` if unavailable |
| `width()` / `height()` | Source composition dimensions in pixels, or `0` if unbound or missing |
| `info()` | Source metadata and status |
| `changed(callback)` | Registers a source/content change callback; returns the getter |

Use `loadPixels()` and `pixels` on the returned image to access row-major RGBA
values (0–255). Use `frame.get()` for an independent copy before storing or
editing it. Repeated `value()` calls in one evaluation return the same image.

`info()` returns `status`, `type`, `comp`, `layer`, `propertyPath`, and `message`.
Status is `unbound`, `ready`, `inactive`, `missing`, or `unsupported`.

### Source behavior

- Sources follow the current composition time, including sources in other compositions.
- Source changes support hold keyframes. Animating the source itself does not require getter keyframes.
- Isolated 2D layers use the source composition's canvas dimensions, with layer opacity applied.
- To include active layer effects or masks, isolate the layer in a composition and select **Entire composition**. A layer with a 3D transform or 3D parent also requires a composition source. Choose a composition source when blending or track mattes affect the image you need.
- Binding a 2D layer creates a disabled, locked guide layer and a solid named **Momentum pixel source**. The guide sits at the bottom of the source composition, so existing layer indices keep their order and expressions using `thisComp.numLayers` include the guide. AE keeps its channel references linked to the selected layer. Bindings that use that layer, including earlier source keyframes, share the guide. After you remove the last binding, Momentum removes the managed guide and its unused solid when After Effects is idle.
- When you open an older project in After Effects, Momentum upgrades saved layer bindings on the UI thread. It reuses the saved composition and layer IDs for each static source and each source keyframe. Saving the project keeps the upgrade.
- Sources that include the consuming Momentum effect cannot be read.
- `changed()` compares pixel content and requires frame extraction. Advancing time over identical pixels does not trigger it.

In Effect Controls, choose a composition and a layer or **Entire composition**.
Choose **None** to clear the source. If the composition contains this Momentum
effect, choose a safe layer within it.

```js
let source;

function setup() {
  createCanvas(1920, 1080);
  source = getPixels();
}

function draw() {
  clear();
  const frame = source.value();
  if (frame) image(frame, 0, 0, source.width(), source.height());
}
```

---

## `getProperty()` / `getProperty(comp, layer, path)`

Mode: Bitmap

Creates a controller that reads an AE property. Supply all three arguments,
or omit them to select the property in Effect Controls.

```js
const source = getProperty();
const outline = getProperty("Main Comp", "Shape Layer 1", "Shape 1/Path 1");
const color = getProperty("Main Comp", "Shape Layer 1", "Shape 1/Fill 1/Color");
```

Arguments set the initial source; later panel selections and source keyframes
take precedence. Use Effect Controls to change an existing effect's source.

### Property paths

Paths use names from the AE interface. These examples use English AE names;
replace them with the names in your project. Names must be unambiguous.

Shape **Contents** groups can be omitted. A **Path 1** group selects its **Path**
property; other groups require a specific property, such as **Fill 1/Color**.
For names containing `/` or `\`, use an array:

```js
getProperty("Main Comp", "Shape Layer 1", ["Group/with slash", "Path 1"]);
```

The editor's tree fills all three arguments when you select a property.
In Effect Controls, open the source button, choose a property, and click
**Select**. Choose **None** to clear the binding. Momentum effects and
**Layer Styles** are omitted from both selectors.

### Methods

| Method | Returns |
|---|---|
| `value()` | Current property value; `null` if unbound or missing |
| `valueAtTime(seconds)` | Value at a source-composition time; `null` if unbound or missing |
| `type()` | Data type string; `null` if unavailable or unsupported |
| `isBound()` | Whether the source resolves |
| `info()` | Source metadata and status, as described for `getPixels()` |
| `changed(callback)` | Registers a source/value change callback; returns the getter |

`valueAtTime()` takes a finite number of seconds on the source composition's
time axis. Negative times are allowed within AE's supported range. It samples
the currently bound property without changing the binding or the current value.
Read once and reuse the result inside loops.

Values are independent copies. Unsupported property types throw when read,
even if `isBound()` is `true`; check `type()` or `info()` when needed.

### Returned data

| `type()` | AE property | Value |
|---|---|---|
| `number` | Slider, Angle, scalar | Number |
| `vector2` / `vector3` | 2D / 3D property | `[x, y]` / `[x, y, z]` |
| `color` | Color | `[r, g, b, a]`, components scaled to 0–255 |
| `path` | Shape or Mask Path | `{ vertices, inTangents, outTangents, closed }` |
| `text` | Source Text | `{ text }`; no style data |
| `layer` | Layer reference | `{ layerId }`; AE ID, not layer index |
| `mask` | Mask reference | `{ maskId }`; AE ID, not mask index |

On hosts that do not supply a usable ID for an indexed group, Momentum follows its unique name within its parent. If that name changes or becomes ambiguous, select the property again in Effect Controls.

Paths use local coordinates. Tangents are offsets from their vertices.
Values include the result of any expression already applied in AE.

Source changes support hold keyframes. To select a different property type,
clear the current binding first.

```js
let source;

function setup() {
  createCanvas(800, 600);
  source = getProperty();
}

function draw() {
  clear();
  if (source.type() !== "path") return;
  const shape = source.value();
  for (const [x, y] of shape.vertices) circle(x, y, 6);
}
```

---

## `createSlider([min], [max], [value], [step])`

Mode: Vector, Bitmap

Creates a slider controller.

### Signature

```js
createSlider(min, max, value, step)
```

### Parameters

- `min`: Minimum value
- `max`: Maximum value
- `value`: Default value
- `step`: Step size

### Notes

- All parameters are optional.
- Defaults are `min = 0`, `max = 100`, `step = 0`.

### Returns

A controller object with:

- `value()`
- `changed(callback)` (Bitmap only)

### Example

```js
let speed = createSlider(0, 100, 50, 1);
let v = speed.value();
```

- Values are clamped to the configured range.
- If `step` is greater than `0`, values are snapped to that step.

---

## `createAngle([defaultDegrees])`

Mode: Vector, Bitmap

Creates an angle controller.

### Signature

```js
createAngle(defaultDegrees)
```

### Parameters

- `defaultDegrees`: Default angle in degrees

### Notes

- The argument is optional.

### Returns

A controller object with:

- `value()`
- `degrees()`
- `radians()`
- `changed(callback)` (Bitmap only)

### Example

```js
let ang = createAngle(45);
rotate(radians(ang.value()));
```

- Internally, this controller is degree-based.

---

## `createColorPicker(...)`

Mode: Vector, Bitmap

Creates a color controller.

### Supported forms

```js
createColorPicker()
createColorPicker("#ff0000")
createColorPicker(r, g, b)
createColorPicker(r, g, b, a)
```

### Returns

A controller object with:

- `color()`
- `value()`
- `changed(callback)` (Bitmap only)

### Behavior

- `color()` returns a Momentum color value
- `value()` returns a hex-style string

### Example

```js
let picker = createColorPicker("#ff0000");
fill(picker.color());
```

---

## `createCheckbox([label], [checked])`

Mode: Vector, Bitmap

Creates a checkbox controller.

### Signature

```js
createCheckbox(label, checked)
```

### Parameters

- `label`: Controller label
- `checked`: Default checked state

### Notes

- Both arguments are optional.

### Returns

A controller object with:

- `value()`
- `checked()`
- `changed(callback)` (Bitmap only)

### Example

```js
let enabled = createCheckbox("Show shape", true);

if (enabled.checked()) {
  circle(50, 50, 20);
}
```

---

## `createSelect()`

Mode: Vector, Bitmap

Creates a dropdown-style selection controller.

### Signature

```js
createSelect()
```

### Returns

A controller object with:

- `option(label, [value])`
- `index()`
- `value()`
- `selected()`
- `selected(v)`
- `changed(callback)` (Bitmap only)

### Example

```js
let sel = createSelect();
sel.option("A");
sel.option("B");
sel.selected("B");

let v = sel.value();
```

### Notes

- Options are defined in sketch code order.
- The selected result is read back from the AE dropdown control.

---

## `createPoint(defaultX, defaultY)`

Mode: Vector, Bitmap

Creates a point controller.

### Signature

```js
createPoint(defaultX, defaultY)
```

### Notes

- Both arguments are optional.

### Returns

A controller object with:

- `value()`
- `x()`
- `y()`
- `changed(callback)` (Bitmap only)

### Example

```js
let pt = createPoint(100, 200);
circle(pt.x(), pt.y(), 20);
```

---

## Common Pattern

Mode: Vector, Bitmap

Create controllers once, then read them in setup or draw logic.

```js
let sizeCtrl;
let colorCtrl;

function setup() {
  sizeCtrl = createSlider(10, 100, 40, 1);
  colorCtrl = createColorPicker("#00aaff");
}

function draw() {
  fill(colorCtrl.color());
  circle(50, 50, sizeCtrl.value());
}
```

### Paused Bitmap Pattern

```js
let sizeCtrl;

function setup() {
  sizeCtrl = createSlider(10, 100, 40, 1);
  noLoop();
  sizeCtrl.changed(function () {
    redraw();
  });
}

function draw() {
  background(20);
  circle(50, 50, sizeCtrl.value());
}
```

`changed()` returns the same controller object, so it can also be chained from
the corresponding `create...()` call.

---

## Minimal Example

Mode: Vector, Bitmap

```js
let sizeCtrl;

function setup() {
  createCanvas(200, 100);
  sizeCtrl = createSlider(10, 80, 30, 1);
}

function draw() {
  background(30);
  circle(100, 50, sizeCtrl.value());
}
```

---

## Related

- [`README.md`](../../README.md)
- [`bundle/includes/controller.js`](../../bundle/includes/controller.js)
- [`bundle/includes/registry.js`](../../bundle/includes/registry.js)
