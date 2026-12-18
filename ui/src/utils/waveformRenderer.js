/**
 * Waveform drawing for stride-3 peak data [min, max, rms, ...].
 *
 * One routine (drawEnvelope) covers every zoom, from minutes per screen down to
 * single samples. All coordinates are CSS pixels: the caller has already
 * applied DPR scaling with ctx.setTransform(dpr, 0, 0, dpr, 0, 0).
 */

// ── Level of detail ─────────────────────────────────────────────────────────
//
// Peak arrays are sized by source duration, not by pixels. Each array gets a
// pyramid of halved copies, built once on first use, so a draw reads one level
// and costs O(pixels) however long the source is.
//
// Level columns sit on a fixed grid counted from column 0. Buckets cut from the
// visible window instead would regroup on every scroll step, and the waveform
// would shimmer while panning.

const _pyramids = new WeakMap()

function halve(src) {
  const n = Math.floor(src.length / 3)
  const out = new Float32Array(Math.ceil(n / 2) * 3)
  for (let o = 0, a = 0; a < n * 3; o += 3, a += 6) {
    const b = a + 3 < n * 3 ? a + 3 : a
    out[o]     = Math.min(src[a], src[b])
    out[o + 1] = Math.max(src[a + 1], src[b + 1])
    out[o + 2] = Math.sqrt((src[a + 2] ** 2 + src[b + 2] ** 2) / 2)
  }
  return out
}

/**
 * The coarsest copy of `peaks` that still has at least one column per device
 * pixel. Each of its columns spans `size` columns of the original.
 */
export function pickPeakLevel(peaks, colsPerDevicePx) {
  let levels = _pyramids.get(peaks)
  if (!levels) _pyramids.set(peaks, levels = [peaks])
  let k = 0
  for (let d = colsPerDevicePx; d >= 2; d /= 2) {
    if (!levels[k + 1]) levels[k + 1] = halve(levels[k])
    k++
  }
  return { data: levels[k], size: 2 ** k }
}

/**
 * Narrow a [startCol, endCol) span to the columns inside a visible pixel range
 * (plus one each side, so the outline runs past the edge), with the sub-rect
 * they occupy. Kept columns stay exactly where a full-width draw puts them.
 *
 * @returns {{startCol:number, endCol:number, x:number, w:number}|null}
 *   null when nothing in the span is visible.
 */
export function visibleColumnWindow(x, w, startCol, endCol, visL, visR) {
  const cols = endCol - startCol
  if (cols <= 0 || !(w > 0)) return null

  const f0 = Math.max(0, Math.min(1, (visL - x) / w))
  const f1 = Math.max(0, Math.min(1, (visR - x) / w))
  if (f1 <= f0) return null

  const c0 = Math.max(startCol, startCol + Math.floor(f0 * cols) - 1)
  const c1 = Math.min(endCol, startCol + Math.ceil(f1 * cols) + 1)

  const step = w / cols
  return { startCol: c0, endCol: c1, x: x + (c0 - startCol) * step, w: (c1 - c0) * step }
}

// ── Drawing ─────────────────────────────────────────────────────────────────

// Scratch, reused across calls: the timeline draws hundreds of clips a frame.
let _xs = new Float32Array(0)
let _lo = new Float32Array(0)
let _hi = new Float32Array(0)

// Fill the band between _lo and _hi. Columns wider than a pixel or so are also
// stroked, which is what keeps a single-sample line visible on steep slopes.
function paintBand(ctx, n, mid, amp, color, strokeWidth) {
  ctx.beginPath()
  for (let j = 0; j < n; j++) {
    let top = mid - _hi[j] * amp
    if (!strokeWidth) top = Math.min(top, mid - ((_hi[j] + _lo[j]) / 2) * amp - 0.5)
    if (j === 0) ctx.moveTo(_xs[j], top)
    else         ctx.lineTo(_xs[j], top)
  }
  for (let j = n - 1; j >= 0; j--) {
    let bot = mid - _lo[j] * amp
    if (!strokeWidth) bot = Math.max(bot, mid - ((_hi[j] + _lo[j]) / 2) * amp + 0.5)
    ctx.lineTo(_xs[j], bot)
  }
  ctx.closePath()
  ctx.fillStyle = color
  ctx.fill()
  if (strokeWidth) {
    ctx.strokeStyle = color
    ctx.lineWidth = strokeWidth
    ctx.lineJoin = 'round'
    ctx.stroke()
  }
}

/**
 * Draw columns [startCol, endCol) across the rect.
 *
 * @param {CanvasRenderingContext2D} ctx
 * @param {ArrayLike<number>} peaks  stride-3 array [min, max, rms, ...]
 * @param {number} x, y, w, h        drawing rect
 * @param {number} startCol          first column
 * @param {number} endCol            past-the-end column
 * @param {string} fillColor         full min/max range
 * @param {string} [rmsColor]        louder-than-average core; omit to skip
 */
export function drawEnvelope(ctx, peaks, x, y, w, h, startCol, endCol, fillColor, rmsColor) {
  if (!(endCol > startCol) || !(w > 0)) return

  const dpr = Math.abs(ctx.getTransform?.()?.a) || 1
  const pxPerCol = w / (endCol - startCol)
  const { data, size } = pickPeakLevel(peaks, 1 / (pxPerCol * dpr))
  const first = Math.floor(startCol / size)
  const n = Math.min(Math.floor(data.length / 3), Math.ceil(endCol / size)) - first
  if (n <= 0) return
  if (_xs.length < n) {
    _xs = new Float32Array(n * 2)
    _lo = new Float32Array(n * 2)
    _hi = new Float32Array(n * 2)
  }

  const colW = pxPerCol * size
  const x0 = x + (first * size - startCol) * pxPerCol
  const wide = colW * dpr > 1.5
  const mid = y + h / 2
  const amp = h * 0.5

  for (let j = 0; j < n; j++) {
    const i = (first + j) * 3
    _xs[j] = Math.max(x, Math.min(x + w, x0 + (j + 0.5) * colW))
    _lo[j] = data[i]
    _hi[j] = data[i + 1]
    // Neighbouring pixel columns must touch, or steep slopes break into dots.
    if (!wide && j > 0) {
      _lo[j] = Math.min(_lo[j], data[i - 2])
      _hi[j] = Math.max(_hi[j], data[i - 3])
    }
  }
  paintBand(ctx, n, mid, amp, fillColor, wide ? (rmsColor ? 3 : 1) : 0)

  if (!rmsColor) return
  // The core is RMS held inside the real min/max. Zoomed out that is the body
  // of the sound; zoomed in it narrows onto the signal itself.
  for (let j = 0; j < n; j++) {
    const i = (first + j) * 3
    const rms = data[i + 2]
    _lo[j] = Math.max(_lo[j], Math.min(data[i + 1], -rms))
    _hi[j] = Math.min(_hi[j], Math.max(data[i], rms))
  }
  paintBand(ctx, n, mid, amp, rmsColor, wide ? 1 : 0)
}

/** Mark each column with a dot. For zooms where one column is one sample. */
export function drawSampleDots(ctx, peaks, x, y, w, h, startCol, endCol, color) {
  const step = w / (endCol - startCol)
  ctx.fillStyle = color
  for (let c = startCol; c < endCol; c++) {
    const v = (peaks[c * 3] + peaks[c * 3 + 1]) / 2
    ctx.fillRect(x + (c - startCol + 0.5) * step - 1.5, y + h / 2 - v * h * 0.5 - 1.5, 3, 3)
  }
}

// ── Downsample helpers ──────────────────────────────────────────────────────

/**
 * Downsample stride-3 peak data [min,max,rms,...] to a target column count.
 * Returns a new stride-3 array. RMS is aggregated via root-mean-square.
 */
export function downsamplePeaks3(peaks, targetCols) {
  const srcCols = Math.floor(peaks.length / 3)
  if (srcCols <= targetCols) return peaks

  const result = new Array(targetCols * 3)
  const ratio  = srcCols / targetCols

  for (let i = 0; i < targetCols; i++) {
    const s = Math.floor(i * ratio)
    const e = Math.min(srcCols, Math.ceil((i + 1) * ratio))
    let min = 0, max = 0, rmsSum = 0
    for (let j = s; j < e; j++) {
      const idx = j * 3
      if (peaks[idx]     < min) min = peaks[idx]
      if (peaks[idx + 1] > max) max = peaks[idx + 1]
      rmsSum += (peaks[idx + 2] || 0) ** 2
    }
    const idx = i * 3
    result[idx]     = min
    result[idx + 1] = max
    result[idx + 2] = Math.sqrt(rmsSum / Math.max(1, e - s))
  }
  return result
}
