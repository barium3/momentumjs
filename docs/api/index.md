# API Reference

This page is the main entry point for the Momentum API reference.

Use it to quickly navigate to the documentation for each API category.

---

- [Shapes](shapes.md)
  `ellipse`, `circle`, `rect`, `square`, `line`, `point`, `triangle`, `quad`, `arc`, `bezier`, `curve`, `ellipseMode`, `rectMode`, `beginShape`, `vertex`, `bezierVertex`, `quadraticVertex`, `curveVertex`, `beginContour`, `endContour`, `endShape`, `clip`, `beginClip`, `endClip`
- [Transform](transform.md)
  `translate`, `rotate`, `scale`, `applyMatrix`, `shearX`, `shearY`, `push`, `pop`, `resetMatrix`
- [Color](color.md)
  `background`, `clear`, `fill`, `noFill`, `stroke`, `noStroke`, `strokeWeight`, `strokeCap`, `strokeJoin`, `blendMode`, `erase`, `noErase`, `color`, `lerpColor`, `colorMode`, `red`, `green`, `blue`, `alpha`, `hue`, `saturation`, `brightness`, `lightness`, `Color.setRed`, `Color.setGreen`, `Color.setBlue`, `Color.setAlpha`, `Color.toString`
- [Typography](typography.md)
  `text`, `textSize`, `textLeading`, `textFont`, `textStyle`, `textWrap`, `textAlign`, `textWidth`, `textAscent`, `textDescent`, `loadFont`, `Font.textBounds`, `Font.textToPoints`
- [Image](image.md)
  `loadImage`, `image`, `imageMode`, `tint`, `noTint`, `createGraphics`, `createImage`, canvas pixels, Image methods, and Graphics methods
- [Data](data.md)
  `append`, `arrayCopy`, `concat`, `reverse`, `shorten`, `shuffle`, `sort`, `splice`, `subset`, `join`, `split`, `splitTokens`, `trim`, `match`, `matchAll`, `nf`, `nfc`, `nfp`, `nfs`, `str`, `boolean`, `byte`, `char`, `float`, `hex`, `int`, `unchar`, `unhex`, `print`
- [IO](io.md)
  `loadTable`, `loadJSON`, `loadStrings`, `loadBytes`, `loadXML`, `Table.getRowCount`, `Table.getColumnCount`, `Table.get`, `Table.getRow`, `Table.getString`, `Table.getNum`, `Table.getColumn`, `Table.getObject`, `Table.getArray`, `Table.findRow`, `Table.findRows`, `Table.matchRow`, `Table.matchRows`, `Table.set`, `Table.setString`, `Table.setNum`, `Table.addRow`, `Table.removeRow`, `Table.clearRows`, `Table.addColumn`, `Table.removeColumn`, `TableRow.arr`, `TableRow.obj`, `TableRow.get`, `TableRow.getString`, `TableRow.getNum`, `TableRow.set`, `TableRow.setString`, `TableRow.setNum`, `XML.getParent`, `XML.getName`, `XML.getChildren`, `XML.getContent`, `XML.serialize`
- [Environment](environment.md)
  `createCanvas`, `frameRate`, `duration`, `pixelDensity`, `isLooping`, `loop`, `noLoop`, `redraw`, `width`, `height`, `frameCount`
- [Math](math.md)
  Math functions, constants, `createVector`, and Vector instance methods
- [Controllers](controllers.md)
  `createSlider`, `createAngle`, `createColorPicker`, `createCheckbox`, `createSelect`, `createPoint`, `getPixels`, `getProperty`
  Bitmap getters: `PixelGetter.value`, `width`, `height`, `info`, `changed`; `PropertyGetter.value`, `valueAtTime`, `type`, `isBound`, `info`, `changed`

---

## Notes

- API behavior is designed to feel close to p5.js where possible.
- Some APIs are Momentum-specific because they map to After Effects concepts and limitations.
- Several pages call out Bitmap-only features directly in the relevant function sections instead of listing those differences here.
- When behavior differs from p5.js, the Momentum documentation should be treated as the source of truth.
