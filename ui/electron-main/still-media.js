'use strict';

// ── Still images and generated media ─────────────────────────────────────────
// The engine imports stills through FFmpeg, whose build here has no zlib and so
// no PNG decoder. PNGs are decoded by Electron and rewritten as BMP, which
// FFmpeg reads natively, alpha included. Solid colours and gradients are drawn
// straight into a BMP the same way. JPEG / BMP / WebP / GIF go to the engine
// untouched.
//
// Text is drawn by the renderer (src/components/textSource.js) and written here.
// It stays editable because its settings ("recipe") sit after the last pixel,
// where FFmpeg does not look, so they travel with every copy of the file.
//
// Files land in <project>/media when the project has a folder, else in
// <userData>/generated-media.

const { ipcMain, nativeImage } = require('electron');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const { callWorker } = require('./worker');
const { userDataPath } = require('../runtimePaths');

const CONVERT_EXT = new Set(['.png']);
const GRADIENT_DIRECTIONS = new Set(['horizontal', 'vertical', 'diagonal', 'radial']);

// 32-bit top-down BMP from straight-alpha BGRA rows (FFmpeg decodes it as bgra).
function encodeBmp(width, height, bgra) {
  const header = Buffer.alloc(54);
  header.write('BM', 0, 'ascii');
  header.writeUInt32LE(54 + bgra.length, 2);
  header.writeUInt32LE(54, 10);
  header.writeUInt32LE(40, 14);
  header.writeInt32LE(width, 18);
  header.writeInt32LE(-height, 22);
  header.writeUInt16LE(1, 26);
  header.writeUInt16LE(32, 28);
  header.writeUInt32LE(bgra.length, 34);
  return Buffer.concat([header, bgra]);
}

// #rrggbb or #rrggbbaa -> [r, g, b, a].
function parseHex(hex) {
  const m = /^#?([0-9a-f]{6})([0-9a-f]{2})?$/i.exec(String(hex || ''));
  if (!m) throw new Error(`Invalid colour: ${hex}`);
  const n = parseInt(m[1], 16);
  return [(n >> 16) & 255, (n >> 8) & 255, n & 255, m[2] ? parseInt(m[2], 16) : 255];
}

// Already validated by parseHex; '#' is left out of file names (it breaks URLs),
// and a fully opaque alpha is left off so old names stay the same.
const hexName = (hex) => String(hex).replace('#', '').toUpperCase().replace(/^(.{6})FF$/, '$1');

// Electron's bitmaps are premultiplied; the compositor blends straight alpha.
function unpremultiply(bgra) {
  for (let i = 0; i < bgra.length; i += 4) {
    const a = bgra[i + 3];
    if (a === 0 || a === 255) continue;
    for (let k = 0; k < 3; k++) bgra[i + k] = Math.min(255, Math.round(bgra[i + k] * 255 / a));
  }
  return bgra;
}

// Small sizes are enough: the compositor scales the still with bilinear
// filtering, so a flat fill or a smooth ramp upscales without visible steps.
function renderGenerated({ kind, color, from, to, direction }) {
  if (kind === 'solid') {
    const [r, g, b, a] = parseHex(color);
    const w = 64, h = 36, px = Buffer.alloc(w * h * 4);
    for (let i = 0; i < px.length; i += 4) { px[i] = b; px[i + 1] = g; px[i + 2] = r; px[i + 3] = a; }
    return { w, h, px, name: `Solid ${hexName(color)}` };
  }
  if (kind === 'gradient') {
    if (!GRADIENT_DIRECTIONS.has(direction)) throw new Error(`Invalid gradient direction: ${direction}`);
    const a = parseHex(from), c = parseHex(to);
    const w = 640, h = 360, px = Buffer.alloc(w * h * 4);
    for (let y = 0; y < h; y++) {
      for (let x = 0; x < w; x++) {
        const u = x / (w - 1), v = y / (h - 1);
        let t;
        if (direction === 'horizontal') t = u;
        else if (direction === 'vertical') t = v;
        else if (direction === 'diagonal') t = (u + v) / 2;
        else t = Math.min(1, Math.hypot(u - 0.5, (v - 0.5) * h / w) / 0.5);
        // Blend premultiplied so a fade to transparent keeps its colour
        // instead of dipping through the transparent end's RGB.
        const al = a[3] + (c[3] - a[3]) * t;
        const o = (y * w + x) * 4;
        for (let k = 0; k < 3; k++) {
          const pm = a[k] * a[3] + (c[k] * c[3] - a[k] * a[3]) * t;
          px[o + 2 - k] = al > 0 ? Math.round(pm / al) : 0;
        }
        px[o + 3] = Math.round(al);
      }
    }
    return { w, h, px, name: `Gradient ${direction} ${hexName(from)} to ${hexName(to)}` };
  }
  throw new Error(`Unknown generated media kind: ${kind}`);
}

async function mediaDir() {
  let projectDir = '';
  try { projectDir = (await callWorker('project_getInfo', []))?.projectDir || ''; } catch {}
  const dir = projectDir ? path.join(projectDir, 'media') : userDataPath('generated-media');
  fs.mkdirSync(dir, { recursive: true });
  return dir;
}

// The path the engine should import for `filePath`: itself, or a BMP copy of a PNG.
async function prepareImport(filePath) {
  if (typeof filePath !== 'string' || !filePath) throw new Error('prepareImport(filePath: string)');
  const ext = path.extname(filePath).toLowerCase();
  if (!CONVERT_EXT.has(ext)) return filePath;

  const img = nativeImage.createFromPath(filePath);
  if (img.isEmpty()) throw new Error('Could not read the image.');
  const { width, height } = img.getSize();
  const stat = fs.statSync(filePath);
  // A per-file subfolder keeps the source's own name while two red.png files from
  // different folders (or an edited one) still get separate copies.
  const tag = crypto.createHash('sha1').update(`${filePath}|${stat.size}|${stat.mtimeMs}`).digest('hex').slice(0, 8);
  const dir = path.join(await mediaDir(), tag);
  fs.mkdirSync(dir, { recursive: true });
  const out = path.join(dir, `${path.basename(filePath, ext)}.bmp`);
  if (!fs.existsSync(out)) fs.writeFileSync(out, encodeBmp(width, height, unpremultiply(img.toBitmap())));
  return out;
}

// ── Text images ──────────────────────────────────────────────────────────────

const TEXT_MARKER = Buffer.from('XLETHTEXT1\n');
const MAX_RECIPE_BYTES = 64 * 1024;
const MAX_TEXT_LENGTH = 2000;
const MIN_SIDE = 16, MAX_WIDTH = 7680, MAX_HEIGHT = 4320;  // the project canvas limits

const isInt = (v, lo, hi) => Number.isInteger(v) && v >= lo && v <= hi;
const isColour = (v) => typeof v === 'string' && /^#[0-9a-f]{8}$/i.test(v);
const isSize = (w, h) => isInt(w, MIN_SIDE, MAX_WIDTH) && isInt(h, MIN_SIDE, MAX_HEIGHT);

const RECIPE_FIELDS = {
  text: (v) => typeof v === 'string' && v.trim() !== '' && v.length <= MAX_TEXT_LENGTH,
  font: (v) => typeof v === 'string' && /^[^"\\\x00-\x1f]{1,100}$/.test(v),
  size: (v) => isInt(v, 4, 2000),
  bold: (v) => typeof v === 'boolean',
  italic: (v) => typeof v === 'boolean',
  align: (v) => v === 'left' || v === 'center' || v === 'right',
  color: isColour,
  outlineColor: isColour,
  outlineWidth: (v) => isInt(v, 0, 200),
  shadow: (v) => typeof v === 'boolean',
  shadowColor: isColour,
  shadowDistance: (v) => isInt(v, 0, 500),
};

// A recipe read from a file is somebody else's data: every field is checked and
// nothing but the known fields is passed on.
function checkRecipe(recipe) {
  const out = {};
  for (const [key, valid] of Object.entries(RECIPE_FIELDS)) {
    if (!valid(recipe?.[key])) throw new Error(`Invalid text setting: ${key}`);
    out[key] = recipe[key];
  }
  return out;
}

// "Text - OMG TEH EPICNESS": the first few words, minus what Windows does not
// allow in a file name. The "Text - " start rules out reserved names (CON, NUL).
function textName(text) {
  const words = text.replace(/[<>:"/\\|?*\x00-\x1f]/g, ' ').split(/\s+/).filter(Boolean).slice(0, 4).join(' ');
  const short = Array.from(words).slice(0, 40).join('').replace(/[. ]+$/, '');
  return short ? `Text - ${short}` : 'Text';
}

// The compositor filters straight alpha, so the colour of a fully clear pixel
// bleeds into the edge beside it when the picture is scaled. Give each clear
// pixel that touches the text the colour of those neighbours; alpha stays 0.
function bleedEdges(bgra, width, height) {
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const o = (y * width + x) * 4;
      if (bgra[o + 3] !== 0) continue;
      let b = 0, g = 0, r = 0, n = 0;
      for (let ny = Math.max(0, y - 1); ny <= Math.min(height - 1, y + 1); ny++) {
        for (let nx = Math.max(0, x - 1); nx <= Math.min(width - 1, x + 1); nx++) {
          const q = (ny * width + nx) * 4;
          if (bgra[q + 3] === 0) continue;
          b += bgra[q]; g += bgra[q + 1]; r += bgra[q + 2]; n++;
        }
      }
      if (n) { bgra[o] = b / n; bgra[o + 1] = g / n; bgra[o + 2] = r / n; }
    }
  }
  return bgra;
}

// The whole file: a BMP of the canvas pixels (straight-alpha RGBA, so only the
// channels are swapped), then the recipe.
function encodeText(recipe, width, height, rgba) {
  const clean = checkRecipe(recipe);
  if (!isSize(width, height) || !ArrayBuffer.isView(rgba) || rgba.BYTES_PER_ELEMENT !== 1
      || rgba.length !== width * height * 4) {
    throw new Error('Invalid text image size');
  }
  const px = Buffer.from(rgba);
  for (let i = 0; i < px.length; i += 4) { const red = px[i]; px[i] = px[i + 2]; px[i + 2] = red; }
  return Buffer.concat([
    encodeBmp(width, height, bleedEdges(px, width, height)),
    TEXT_MARKER,
    Buffer.from(JSON.stringify(clean)),
  ]);
}

// The recipe inside `filePath`, or null when it is not a text image.
function readTextRecipe(filePath) {
  if (typeof filePath !== 'string' || !/\.bmp$/i.test(filePath)) return null;
  let fd;
  try {
    fd = fs.openSync(filePath, 'r');
    const head = Buffer.alloc(54);
    if (fs.readSync(fd, head, 0, 54, 0) !== 54 || head.toString('ascii', 0, 2) !== 'BM') return null;
    const width = head.readInt32LE(18), height = Math.abs(head.readInt32LE(22));
    if (!isSize(width, height) || head.readUInt16LE(28) !== 32) return null;
    const start = 54 + width * height * 4;
    const length = fs.fstatSync(fd).size - start;
    if (length <= TEXT_MARKER.length || length > MAX_RECIPE_BYTES) return null;
    const tail = Buffer.alloc(length);
    if (fs.readSync(fd, tail, 0, length, start) !== length) return null;
    if (!tail.subarray(0, TEXT_MARKER.length).equals(TEXT_MARKER)) return null;
    return checkRecipe(JSON.parse(tail.toString('utf8', TEXT_MARKER.length)));
  } catch {
    return null;
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
  }
}

// Every picture gets a path of its own (caches go by path), in a folder named by
// its hash so the file, and so the source, is named after the text alone.
async function createText({ recipe, width, height, pixels } = {}, root) {
  const file = encodeText(recipe, width, height, pixels);
  const tag = crypto.createHash('sha1').update(file).digest('hex').slice(0, 8);
  const dir = path.join(root ?? await mediaDir(), tag);
  fs.mkdirSync(dir, { recursive: true });
  const out = path.join(dir, `${textName(recipe.text)}.bmp`);
  // The size check redoes a write that was cut off.
  if (!fs.existsSync(out) || fs.statSync(out).size !== file.length) fs.writeFileSync(out, file);
  return out;
}

async function createGenerated(spec) {
  const { w, h, px, name } = renderGenerated(spec || {});
  const out = path.join(await mediaDir(), `${name}.bmp`);
  if (!fs.existsSync(out)) fs.writeFileSync(out, encodeBmp(w, h, px));
  return out;
}

function init({ safeHandler }) {
  ipcMain.handle('xleth:project:prepareImport', safeHandler((_, filePath) => prepareImport(filePath)));
  ipcMain.handle('xleth:project:createGeneratedMedia', safeHandler((_, spec) => createGenerated(spec)));
  ipcMain.handle('xleth:project:createTextMedia', safeHandler((_, image) => createText(image)));
  ipcMain.handle('xleth:project:readTextMedia', safeHandler((_, filePath) => readTextRecipe(filePath)));
}

module.exports = {
  init, encodeBmp, renderGenerated, unpremultiply,
  checkRecipe, textName, bleedEdges, encodeText, readTextRecipe, createText,
};
