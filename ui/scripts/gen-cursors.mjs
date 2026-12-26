// Draws the cursor set into assets/cursors/ at 1x, 1.5x and 2x (src/ui-kit/cursors.css uses it).
// Shapes live on a 32 px grid; symmetric ones are centred on pixel (16, 16). Every vertex snaps to a
// whole device pixel at each scale, so straight edges stay hard; only diagonals are antialiased.
// Keep precise hotspots on even coordinates: x1.5 is then still a whole pixel.
//
// Edit a shape and run:  node scripts/gen-cursors.mjs
import { mkdirSync, writeFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { PNG } from 'pngjs';

const FILL = [244, 244, 244];
const INK = [16, 16, 16];      // 1 px rim: keeps the shape readable on light clips and waveforms
const ORANGE = [255, 53, 31];  // centre mark, or the tail / cuff of the pointing shapes
const SIZE = 32;
const SS = 8;                  // samples per device pixel, each way

const rect = (x0, y0, x1, y1, color = FILL) => ({ pts: [[x0, y0], [x1, y0], [x1, y1], [x0, y1]], color });
const poly = (color, ...pts) => ({ pts, color });
const map = (shapes, fn) => shapes.map((s) => ({ ...s, pts: s.pts.map(fn) }));
const turn = (shapes) => map(shapes, ([x, y]) => [33 - y, x]);   // quarter turn about the centre pixel
const mirror = (shapes) => map(shapes, ([x, y]) => [33 - x, y]);
const quarters = (shapes) => [shapes, turn(shapes), turn(turn(shapes)), turn(turn(turn(shapes)))].flat();

const centre = rect(15, 15, 18, 18, ORANGE);
const arrow = [
  poly(ORANGE, [6, 13], [10, 12], [13, 20], [9, 22]),
  poly(FILL, [2, 2], [2, 19], [6, 15], [14, 14]),
];
const leftArrow = (stemEnd) => [poly(FILL, [4, 16], [10, 10], [10, 23], [4, 17]), rect(10, 15, stemEnd, 18)];
const ewResize = [...leftArrow(15), ...mirror(leftArrow(15)), centre];
const colResize = [...leftArrow(13), ...mirror(leftArrow(13)), rect(15, 6, 18, 27, ORANGE)];
const nwseResize = [
  poly(FILL, [6, 6], [15, 6], [6, 15]),
  poly(FILL, [27, 27], [18, 27], [27, 18]),
  poly(FILL, [9, 11], [11, 9], [24, 22], [22, 24]),
  centre,
];

const CURSORS = {
  default: arrow,
  crosshair: [...quarters([rect(16, 5, 17, 14)]), rect(16, 16, 17, 17, ORANGE)],
  pointer: [
    rect(9, 2, 12, 14), rect(13, 9, 16, 14), rect(17, 10, 20, 14), rect(21, 11, 24, 14),
    poly(FILL, [9, 14], [24, 14], [24, 19], [22, 22], [11, 22], [4, 15], [6, 13], [9, 16]),
    rect(11, 23, 22, 26, ORANGE),
  ],
  grab: [
    rect(8, 7, 11, 15), rect(12, 5, 15, 15), rect(16, 5, 19, 15), rect(20, 7, 23, 15),
    poly(FILL, [8, 15], [23, 15], [23, 19], [21, 22], [11, 22], [3, 15], [5, 13], [8, 16]),
    rect(11, 23, 21, 26, ORANGE),
  ],
  grabbing: [
    rect(8, 11, 11, 15), rect(12, 10, 15, 15), rect(16, 10, 19, 15), rect(20, 11, 23, 15),
    poly(FILL, [6, 15], [23, 15], [23, 19], [21, 22], [11, 22], [6, 18]),
    rect(11, 23, 21, 26, ORANGE),
  ],
  text: [
    rect(16, 7, 17, 15), rect(16, 18, 17, 26), rect(16, 15, 17, 18, ORANGE),
    rect(13, 6, 16, 7), rect(17, 6, 20, 7), rect(13, 26, 16, 27), rect(17, 26, 20, 27),
  ],
  move: [...quarters([poly(FILL, [16, 3], [17, 3], [22, 9], [11, 9]), rect(15, 9, 18, 14)]), centre],
  copy: [...arrow, rect(19, 14, 22, 23, ORANGE), rect(16, 17, 25, 20, ORANGE)],
  help: [
    ...arrow,
    rect(17, 9, 25, 12, ORANGE), rect(22, 12, 25, 17, ORANGE), rect(19, 15, 22, 19, ORANGE), rect(19, 21, 22, 24, ORANGE),
  ],
  'not-allowed': [
    ...quarters([rect(12, 5, 21, 8), poly(FILL, [21, 5], [28, 12], [25, 12], [21, 8])]),
    poly(ORANGE, [9, 11], [11, 9], [24, 22], [22, 24]),
  ],
  'ew-resize': ewResize,
  'ns-resize': turn(ewResize),
  'nwse-resize': nwseResize,
  'nesw-resize': mirror(nwseResize),
  'col-resize': colResize,
  'row-resize': turn(colResize),
};

function inside(pts, x, y) {
  let hit = false;
  for (let i = 0, j = pts.length - 1; i < pts.length; j = i, i += 1) {
    const [xi, yi] = pts[i];
    const [xj, yj] = pts[j];
    if ((yi > y) !== (yj > y) && x < ((xj - xi) * (y - yi)) / (yj - yi) + xi) hit = !hit;
  }
  return hit;
}

function draw(shapes, scale) {
  const n = SIZE * scale;
  const m = n * SS;
  const snapped = map(shapes, (p) => p.map((v) => Math.floor(v * scale) * SS));
  const hit = new Int16Array(m * m).fill(-1);   // sample -> index of the shape on top
  for (let y = 0; y < m; y += 1) {
    for (let x = 0; x < m; x += 1) {
      for (let i = snapped.length - 1; i >= 0; i -= 1) {
        if (inside(snapped[i].pts, x + 0.5, y + 0.5)) { hit[y * m + x] = i; break; }
      }
    }
  }
  // Rim: the silhouette grown by a square, one pass per axis, which keeps its corners sharp.
  const r = Math.ceil(scale) * SS;
  const grow = (src, at) => {
    const out = new Uint8Array(m * m);
    for (let a = 0; a < m; a += 1) {
      for (let b = 0; b < m; b += 1) {
        for (let d = -r; d <= r && !out[at(a, b)]; d += 1) {
          if (b + d >= 0 && b + d < m && src[at(a, b + d)]) out[at(a, b)] = 1;
        }
      }
    }
    return out;
  };
  const rim = grow(grow(hit.map((i) => (i >= 0 ? 1 : 0)), (a, b) => a * m + b), (a, b) => b * m + a);

  const png = new PNG({ width: n, height: n });
  for (let py = 0; py < n; py += 1) {
    for (let px = 0; px < n; px += 1) {
      const sum = [0, 0, 0];
      let covered = 0;
      for (let sy = 0; sy < SS; sy += 1) {
        for (let sx = 0; sx < SS; sx += 1) {
          const at = (py * SS + sy) * m + px * SS + sx;
          if (!rim[at]) continue;
          covered += 1;
          const c = hit[at] >= 0 ? shapes[hit[at]].color : INK;
          for (let k = 0; k < 3; k += 1) sum[k] += c[k];
        }
      }
      if (covered) png.data.set([...sum.map((v) => Math.round(v / covered)), Math.round((255 * covered) / (SS * SS))], (py * n + px) * 4);
    }
  }
  return PNG.sync.write(png);
}

const out = join(dirname(fileURLToPath(import.meta.url)), '..', 'assets', 'cursors');
mkdirSync(out, { recursive: true });
for (const [name, shapes] of Object.entries(CURSORS)) {
  for (const scale of [1, 1.5, 2]) writeFileSync(join(out, `${name}@${scale}x.png`), draw(shapes, scale));
}
