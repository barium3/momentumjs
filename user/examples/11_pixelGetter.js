// Bitmap mode. Apply, then use the Composition and Layer dropdowns in Effect Controls.
let source;

function setup() {
  createCanvas(960, 540);
  source = getPixels();
}

function draw() {
  clear();
  const frame = source.value();
  if (!frame) return;
  image(frame, 0, 0, width, height);
}
