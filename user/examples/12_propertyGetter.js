// Bitmap mode. Click the property source field, then choose a shape/mask Path in the picker.
let path;

function setup() {
  createCanvas(960, 540);
  path = getProperty();
  noFill();
  stroke(255);
  strokeWeight(2);
}

function draw() {
  clear();
  const shape = path.value();
  if (!shape || !shape.vertices.length) return;
  const points = shape.vertices;
  beginShape();
  vertex(points[0][0], points[0][1]);
  const segments = shape.closed ? points.length : points.length - 1;
  for (let i = 0; i < segments; i++) {
    const j = (i + 1) % points.length;
    bezierVertex(
      points[i][0] + shape.outTangents[i][0],
      points[i][1] + shape.outTangents[i][1],
      points[j][0] + shape.inTangents[j][0],
      points[j][1] + shape.inTangents[j][1],
      points[j][0], points[j][1],
    );
  }
  endShape(shape.closed ? CLOSE : undefined);
}
