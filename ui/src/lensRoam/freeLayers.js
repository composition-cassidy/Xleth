// Free layers: every video track is a layer on the canvas, placed by Track
// Motion (the engine's Roam). Pure arithmetic, no React, no IPC.
//
// A layer has a rest box (FullscreenLayer.box, canvas-UV) and Track Motion on
// top of it: offset (canvas fractions), scale X / Y (times the box size) and
// rotation. What the user sees and types is the RESULT: X, Y, Width, Height.

import { roamQuad } from './lensRoamModel.js'

const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v))

export const FULL_BOX = Object.freeze({ x: 0, y: 0, w: 1, h: 1 })

/** The layer's rect on the canvas (before rotation), canvas-UV. */
export const layerRect = (geo, roam) => roamQuad(roam, geo).rect

/**
 * The Track Motion values that put the layer at `rect` (canvas-UV), keeping
 * its rest box. Width and height stay linked when the rect keeps the box's shape.
 */
export function roamForRect(geo, rect) {
  const { home, unit } = geo
  const scale = clamp(rect.w / home.w, 1e-3, 1e3)
  const scaleY = clamp(rect.h / home.h, 1e-3, 1e3)
  const linked = Math.abs(scale - scaleY) < 1e-6
  return {
    offsetX: (rect.x + rect.w / 2 - (home.x + home.w / 2)) / unit.w,
    offsetY: (rect.y + rect.h / 2 - (home.y + home.h / 2)) / unit.h,
    scale,
    scaleY: linked ? scale : scaleY,
    scaleLinked: linked,
  }
}

/**
 * Auto-arrange: `count` boxes filling a columns x rows collage, row by row.
 * gap is the share of each cell left empty (0..0.5), split over both sides,
 * the way the old grid gap was. More layers than cells wrap onto the first cells.
 */
export function arrangeBoxes(count, { columns = 3, rows = 3, gap = 0 } = {}) {
  const cols = Math.max(1, Math.floor(columns))
  const rws = Math.max(1, Math.floor(rows))
  const g = clamp(Number.isFinite(gap) ? gap : 0, 0, 0.5)
  const w = 1 / cols
  const h = 1 / rws
  const out = []
  for (let i = 0; i < count; i++) {
    const cell = i % (cols * rws)
    const x = (cell % cols) * w
    const y = Math.floor(cell / cols) * h
    out.push({ x: x + (w * g) / 2, y: y + (h * g) / 2, w: w * (1 - g), h: h * (1 - g) })
  }
  return out
}

/** Smallest collage that holds `count` layers, wider than tall. */
export function fitGrid(count) {
  const columns = Math.max(1, Math.ceil(Math.sqrt(Math.max(1, count))))
  return { columns, rows: Math.max(1, Math.ceil(Math.max(1, count) / columns)) }
}

// ── Snapping (the magnet) ────────────────────────────────────────────────────

/**
 * Snap a moved rect to the nearest line on each axis: the canvas edges and
 * centre, the snap grid (every `gridSpacing` percent of the canvas) and the
 * edges and centres of the other layers. A rect's left, centre and right (top,
 * middle, bottom) can each catch a line; the closest catch within `threshold`
 * (canvas-UV) wins. Returns the moved rect and the lines it caught, for guides.
 */
export function snapRect(rect, { others = [], gridSpacing = 5, thresholdX = 0.01, thresholdY = 0.01 } = {}) {
  const lines = (lo, size) => {
    const set = [0, 0.5, 1]
    const step = gridSpacing > 0 ? gridSpacing / 100 : 0
    if (step >= 0.005) for (let v = step; v < 1 - 1e-9; v += step) set.push(v)
    for (const o of others) set.push(o[lo], o[lo] + o[size] / 2, o[lo] + o[size])
    return set
  }
  const axis = (pos, size, candidates, threshold) => {
    let best = null
    for (const anchor of [0, size / 2, size]) {
      for (const line of candidates) {
        const d = line - (pos + anchor)
        if (Math.abs(d) <= threshold && (!best || Math.abs(d) < Math.abs(best.d))) best = { d, line }
      }
    }
    return best
  }
  const sx = axis(rect.x, rect.w, lines('x', 'w'), thresholdX)
  const sy = axis(rect.y, rect.h, lines('y', 'h'), thresholdY)
  return {
    rect: { ...rect, x: rect.x + (sx ? sx.d : 0), y: rect.y + (sy ? sy.d : 0) },
    guideX: sx ? sx.line : null,
    guideY: sy ? sy.line : null,
  }
}

/** Snap an angle to the nearest multiple of `step` degrees (0 = no snapping). */
export const snapAngle = (deg, step) => (step > 0 ? Math.round(deg / step) * step : deg)

/** Snap a size (canvas-UV) to the snap grid, never below one grid step. */
export function snapSize(size, gridSpacing) {
  const step = gridSpacing > 0 ? gridSpacing / 100 : 0
  return step >= 0.005 ? Math.max(step, Math.round(size / step) * step) : size
}

/**
 * The magnet for a PanCrop framing box. `corners` are the box's corners in
 * source-UV ({x, y}); the box catches the source's edges and centre and the snap
 * grid, by its own edges and centre. Returns how far to shift its centre, and
 * the lines caught. `threshold` is in source-UV per axis.
 */
export function snapFrame(corners, { gridSpacing = 5, thresholdX = 0.01, thresholdY = 0.01 } = {}) {
  const xs = corners.map((c) => c.x)
  const ys = corners.map((c) => c.y)
  const rect = { x: Math.min(...xs), y: Math.min(...ys), w: Math.max(...xs) - Math.min(...xs), h: Math.max(...ys) - Math.min(...ys) }
  const s = snapRect(rect, { gridSpacing, thresholdX, thresholdY })
  return { dx: s.rect.x - rect.x, dy: s.rect.y - rect.y, width: rect.w, guideX: s.guideX, guideY: s.guideY }
}
