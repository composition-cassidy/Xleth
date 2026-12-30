import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { afterAll, describe, expect, it } from 'vitest';

const {
  encodeBmp, renderGenerated, unpremultiply,
  checkRecipe, textName, bleedEdges, encodeText, readTextRecipe, createText,
} = await import('./still-media.js');

const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-still-test-'));
afterAll(() => fs.rmSync(tmp, { recursive: true, force: true }));

const RECIPE = {
  text: 'OMG TEH EPICNESS\nПривет 日本 😀', font: 'Arial', size: 120, bold: true, italic: false,
  align: 'center', color: '#ffffffff', outlineColor: '#000000ff', outlineWidth: 8,
  shadow: true, shadowColor: '#00000080', shadowDistance: 10,
};
const W = 64, H = 32;
const rgba = () => {
  const px = new Uint8ClampedArray(W * H * 4);
  px.set([10, 20, 30, 255], (5 * W + 5) * 4);
  px.set([200, 100, 50, 128], (20 * W + 40) * 4);
  return px;
};
const save = (name, data) => { const f = path.join(tmp, name); fs.writeFileSync(f, data); return f; };

const alphaAt = ({ w, px }, x, y) => px[(y * w + x) * 4 + 3];

// BGRA of pixel (x, y) in a renderGenerated result, as [r, g, b].
const rgbAt = ({ w, px }, x, y) => { const o = (y * w + x) * 4; return [px[o + 2], px[o + 1], px[o]]; };

describe('still-media', () => {
  it('fills a solid colour', () => {
    const img = renderGenerated({ kind: 'solid', color: '#12ab34' });
    expect(img.name).toBe('Solid 12AB34');
    expect(rgbAt(img, 0, 0)).toEqual([0x12, 0xab, 0x34]);
    expect(rgbAt(img, img.w - 1, img.h - 1)).toEqual([0x12, 0xab, 0x34]);
  });

  it('runs a gradient end to end in its direction', () => {
    const h = renderGenerated({ kind: 'gradient', from: '#ff0000', to: '#0000ff', direction: 'horizontal' });
    expect(rgbAt(h, 0, 5)).toEqual([255, 0, 0]);
    expect(rgbAt(h, h.w - 1, 5)).toEqual([0, 0, 255]);
    const v = renderGenerated({ kind: 'gradient', from: '#000000', to: '#ffffff', direction: 'vertical' });
    expect(rgbAt(v, 5, 0)).toEqual([0, 0, 0]);
    expect(rgbAt(v, 5, v.h - 1)).toEqual([255, 255, 255]);
    const r = renderGenerated({ kind: 'gradient', from: '#ffffff', to: '#000000', direction: 'radial' });
    expect(rgbAt(r, r.w >> 1, r.h >> 1)[0]).toBeGreaterThan(250);
    expect(rgbAt(r, 0, r.h >> 1)).toEqual([0, 0, 0]);
  });

  it('carries opacity: #rrggbbaa solids, and a fade to transparent keeps its colour', () => {
    const solid = renderGenerated({ kind: 'solid', color: '#ff000080' });
    expect(solid.name).toBe('Solid FF000080');
    expect(alphaAt(solid, 3, 3)).toBe(0x80);
    expect(renderGenerated({ kind: 'solid', color: '#ff0000ff' }).name).toBe('Solid FF0000');
    // Red to transparent black: halfway is still pure red, half see-through.
    const fade = renderGenerated({ kind: 'gradient', from: '#ff0000ff', to: '#00000000', direction: 'horizontal' });
    const mid = fade.w >> 1;
    expect(rgbAt(fade, mid, 5)).toEqual([255, 0, 0]);
    expect(Math.abs(alphaAt(fade, mid, 5) - 128)).toBeLessThanOrEqual(1);
    expect(alphaAt(fade, fade.w - 1, 5)).toBe(0);
  });

  it('turns premultiplied pixels back into straight alpha', () => {
    const px = Buffer.from([0, 0, 64, 128, 0, 0, 0, 0, 10, 20, 30, 255]);
    expect([...unpremultiply(px)]).toEqual([0, 0, 128, 128, 0, 0, 0, 0, 10, 20, 30, 255]);
  });

  it('rejects anything that is not a known kind, #rrggbb colour or direction', () => {
    expect(() => renderGenerated({ kind: 'solid', color: 'red' })).toThrow();
    expect(() => renderGenerated({ kind: 'gradient', from: '#000000', to: '#ffffff', direction: '../x' })).toThrow();
    expect(() => renderGenerated({ kind: 'video' })).toThrow();
  });

  it('keeps a text recipe inside the picture, after the last pixel', () => {
    const file = encodeText(RECIPE, W, H, rgba());
    expect(file.readInt32LE(18)).toBe(W);
    expect(file.subarray(54 + W * H * 4).toString('utf8', 0, 11)).toBe('XLETHTEXT1\n');
    expect(readTextRecipe(save('a.bmp', file))).toEqual(RECIPE);
  });

  it('swaps to BGRA and leaves straight alpha alone', () => {
    const px = encodeText(RECIPE, W, H, rgba()).subarray(54);
    expect([...px.subarray((5 * W + 5) * 4, (5 * W + 5) * 4 + 4)]).toEqual([30, 20, 10, 255]);
    expect([...px.subarray((20 * W + 40) * 4, (20 * W + 40) * 4 + 4)]).toEqual([50, 100, 200, 128]);
  });

  it('gives clear pixels next to the text its colour, still clear', () => {
    const px = Buffer.alloc(5 * 1 * 4);
    px.set([9, 8, 7, 255], 2 * 4);
    bleedEdges(px, 5, 1);
    expect([...px]).toEqual([0, 0, 0, 0, 9, 8, 7, 0, 9, 8, 7, 255, 9, 8, 7, 0, 0, 0, 0, 0]);
  });

  it('reads nothing from a plain BMP, a damaged recipe or an oversized one', () => {
    const file = encodeText(RECIPE, W, H, rgba());
    const pixels = file.subarray(0, 54 + W * H * 4);
    const withTail = (tail) => readTextRecipe(save('b.bmp', Buffer.concat([pixels, Buffer.from(tail)])));
    expect(readTextRecipe(save('plain.bmp', pixels))).toBeNull();
    expect(readTextRecipe(save('cut.bmp', file.subarray(0, file.length - 20)))).toBeNull();
    expect(withTail('XLETHTEXT1\nnot json')).toBeNull();
    expect(withTail('OTHERTHING\n' + JSON.stringify(RECIPE))).toBeNull();
    expect(withTail('XLETHTEXT1\nnull')).toBeNull();
    expect(withTail('XLETHTEXT1\n' + JSON.stringify({ ...RECIPE, size: 1e9 }))).toBeNull();
    expect(withTail('XLETHTEXT1\n' + JSON.stringify(RECIPE) + ' '.repeat(70000))).toBeNull();
    expect(readTextRecipe(save('c.png', file))).toBeNull();
    expect(readTextRecipe(path.join(tmp, 'missing.bmp'))).toBeNull();
    expect(readTextRecipe(42)).toBeNull();
    // A header that claims a huge picture must not be trusted for the offset.
    const huge = Buffer.from(file);
    huge.writeInt32LE(1 << 30, 18);
    expect(readTextRecipe(save('huge.bmp', huge))).toBeNull();
  });

  it('checks every recipe field and passes on only the known ones', () => {
    expect(checkRecipe({ ...RECIPE, evil: '../x' })).toEqual(RECIPE);
    const bad = {
      text: '   ', font: 'a"; }', size: 3, bold: 'yes', italic: 1, align: 'justify',
      color: 'white', outlineColor: '#fff', outlineWidth: -1, shadow: null,
      shadowColor: '#00000', shadowDistance: 1.5,
    };
    for (const [key, value] of Object.entries(bad)) {
      expect(() => checkRecipe({ ...RECIPE, [key]: value }), key).toThrow();
    }
    expect(() => checkRecipe({ ...RECIPE, text: 'x'.repeat(2001) })).toThrow();
  });

  it('rejects bad picture sizes and pixel buffers', () => {
    expect(() => encodeText(RECIPE, W, H, new Uint8ClampedArray(W * H * 4 - 1))).toThrow();
    expect(() => encodeText(RECIPE, W, H, new Uint32Array(W * H * 4))).toThrow();
    expect(() => encodeText(RECIPE, W, H, 'pixels')).toThrow();
    expect(() => encodeText(RECIPE, 8, 8, new Uint8ClampedArray(8 * 8 * 4))).toThrow();
    expect(() => encodeText(RECIPE, 7681, H, new Uint8ClampedArray(7681 * H * 4))).toThrow();
    expect(() => encodeText(RECIPE, 64.5, H, rgba())).toThrow();
  });

  it('names a text after its first few words, safe for Windows', () => {
    expect(textName('OMG TEH EPICNESS')).toBe('Text - OMG TEH EPICNESS');
    expect(textName('one two three four five')).toBe('Text - one two three four');
    expect(textName('a<b>c:"d"/e\\f|g?h*i\nj')).toBe('Text - a b c d');
    expect(textName('wait...')).toBe('Text - wait');
    expect(textName('???')).toBe('Text');
    expect(textName('CON')).toBe('Text - CON');
    expect(Array.from(textName('😀'.repeat(100)))).toHaveLength(47);
  });

  it('writes each version to a folder of its own, under the same name', async () => {
    const image = { recipe: RECIPE, width: W, height: H, pixels: rgba() };
    const first = await createText(image, tmp);
    const again = await createText(image, tmp);
    const edited = await createText({ ...image, recipe: { ...RECIPE, italic: true } }, tmp);
    expect(again).toBe(first);
    expect(path.basename(first)).toBe('Text - OMG TEH EPICNESS Привет.bmp');
    expect(path.basename(edited)).toBe(path.basename(first));
    expect(path.dirname(edited)).not.toBe(path.dirname(first));
    expect(path.basename(path.dirname(first))).toMatch(/^[0-9a-f]{8}$/);
    expect(readTextRecipe(first)).toEqual(RECIPE);
  });

  it('writes a top-down 32-bit BMP header', () => {
    const bmp = encodeBmp(2, 3, Buffer.alloc(2 * 3 * 4));
    expect(bmp.toString('ascii', 0, 2)).toBe('BM');
    expect(bmp.readUInt32LE(2)).toBe(54 + 24);
    expect(bmp.readInt32LE(18)).toBe(2);
    expect(bmp.readInt32LE(22)).toBe(-3);
    expect(bmp.readUInt16LE(28)).toBe(32);
  });
});
