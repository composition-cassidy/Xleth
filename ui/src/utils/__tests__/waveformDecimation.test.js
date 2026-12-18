import { describe, it, expect } from 'vitest'
import { drawEnvelope, pickPeakLevel, visibleColumnWindow } from '../waveformRenderer.js'

// Build a stride-3 [min,max,rms] array with a single sharp transient so the
// peak-preserving requirement is directly observable.
function makePeaks(n, transientAt = -1) {
  const a = new Array(n * 3)
  for (let i = 0; i < n; i++) {
    const quiet = 0.05
    const amp = i === transientAt ? 0.97 : quiet
    a[i * 3]     = -amp
    a[i * 3 + 1] = amp
    a[i * 3 + 2] = amp * 0.6
  }
  return a
}

// Minimal 2D context recorder — counts path nodes so the decimation win is a
// measured property, not an assumption.
function recordingCtx() {
  const calls = { moveTo: 0, lineTo: 0, arc: 0 }
  const points = []
  return {
    calls, points,
    beginPath() {}, closePath() {}, fill() {}, stroke() {},
    moveTo(x, y) { calls.moveTo++; points.push([x, y]) },
    lineTo(x, y) { calls.lineTo++; points.push([x, y]) },
    arc() { calls.arc++ },
    set fillStyle(_v) {}, set strokeStyle(_v) {}, set lineWidth(_v) {},
  }
}

describe('pickPeakLevel', () => {
  it('returns the source itself when it has under two columns a pixel', () => {
    const peaks = makePeaks(50)
    expect(pickPeakLevel(peaks, 1.9)).toEqual({ data: peaks, size: 1 })
  })

  it('keeps between one and two columns a pixel, and every transient', () => {
    const { data, size } = pickPeakLevel(makePeaks(4001, 1234), 4001 / 30)
    expect(size).toBe(128)
    expect(data.length / 3).toBe(Math.ceil(4001 / 128))
    const col = Math.floor(1234 / size)
    expect(data[col * 3]).toBeCloseTo(-0.97, 5)
    expect(data[col * 3 + 1]).toBeCloseTo(0.97, 5)
  })

  it('builds each level once', () => {
    const peaks = makePeaks(4000)
    expect(pickPeakLevel(peaks, 8).data).toBe(pickPeakLevel(peaks, 9).data)
  })
})

describe('drawEnvelope', () => {
  const ys = (c) => c.points.map(p => p[1])

  it('emits path nodes bounded by width, not by column count', () => {
    const ctx = recordingCtx()
    drawEnvelope(ctx, makePeaks(4000), 0, 0, 30, 40, 0, 4000, '#fff', '#000')
    // At most 2 columns a pixel x 2 outline passes x 2 shapes.
    expect(ctx.calls.moveTo + ctx.calls.lineTo).toBeLessThanOrEqual(240)
  })

  it('stays inside the drawing rect horizontally', () => {
    const ctx = recordingCtx()
    drawEnvelope(ctx, makePeaks(4000), 12, 0, 30, 40, 7, 3990, '#fff', '#000')
    const xs = ctx.points.map(p => p[0])
    expect(Math.min(...xs)).toBeGreaterThanOrEqual(12)
    expect(Math.max(...xs)).toBeLessThanOrEqual(42)
  })

  it('reaches the same height at every zoom', () => {
    const peaks = makePeaks(2000, 900)
    const wide = recordingCtx()
    drawEnvelope(wide, peaks, 0, 0, 4000, 40, 0, 2000, '#fff')
    const narrow = recordingCtx()
    drawEnvelope(narrow, peaks, 0, 0, 25, 40, 0, 2000, '#fff')
    expect(Math.min(...ys(narrow))).toBeCloseTo(Math.min(...ys(wide)), 4)
    expect(Math.max(...ys(narrow))).toBeCloseTo(Math.max(...ys(wide)), 4)
  })

  it('keeps a full-scale oscillation full height instead of averaging it flat', () => {
    const peaks = []
    for (let i = 0; i < 100; i++) peaks.push(-0.9, 0.9, 0.6)
    const ctx = recordingCtx()
    drawEnvelope(ctx, peaks, 0, 0, 100, 40, 0, 100, '#fff')
    expect(Math.max(...ys(ctx)) - Math.min(...ys(ctx))).toBeCloseTo(36, 1)
  })

  it('draws the same shape, only moved, when the view pans', () => {
    // Buckets cut from the visible window would regroup here and shimmer.
    const peaks = makePeaks(4000, 1234)
    const shape = (pan) => {
      const ctx = recordingCtx()
      const win = visibleColumnWindow(-pan, 500, 0, 4000, 0, 300)
      drawEnvelope(ctx, peaks, win.x, 0, win.w, 40, win.startCol, win.endCol, '#fff')
      const top = ctx.points.reduce((a, b) => (b[1] < a[1] ? b : a))
      return [top[0] + pan, top[1]]
    }
    const [x0, y0] = shape(0)
    for (const pan of [0.3, 1, 7.7, 50]) {
      const [x, y] = shape(pan)
      expect(x).toBeCloseTo(x0, 2)
      expect(y).toBeCloseTo(y0, 4)
    }
  })
})

describe('visibleColumnWindow', () => {
  it('returns null when nothing is on screen', () => {
    // Clip sits entirely left of the viewport.
    expect(visibleColumnWindow(-500, 200, 0, 100, 0, 1600)).toBe(null)
  })

  it('keeps the whole span when the clip fits on screen', () => {
    const win = visibleColumnWindow(100, 400, 0, 1000, 100, 500)
    expect(win.startCol).toBe(0)
    expect(win.endCol).toBe(1000)
    expect(win.x).toBe(100)
    expect(win.w).toBe(400)
  })

  it('narrows a clip far wider than the viewport', () => {
    // 14,000px clip, 1600px viewport showing its left edge.
    const win = visibleColumnWindow(0, 14000, 0, 5000, 0, 1600)
    expect(win.endCol - win.startCol).toBeLessThan(600)
    expect(win.w).toBeLessThan(1700)
  })

  it('is exact: retained columns keep their full-draw pixel positions', () => {
    // The whole point — this must be a pure cull, not a re-fit. Column c in
    // the full draw sits at x + (c - startCol) * (w / cols); the windowed
    // draw must place it identically.
    const x = -3000, w = 14000, startCol = 0, endCol = 5000
    const fullStep = w / (endCol - startCol)
    const win = visibleColumnWindow(x, w, startCol, endCol, 0, 1600)
    const winStep = win.w / (win.endCol - win.startCol)

    expect(winStep).toBeCloseTo(fullStep, 9)
    for (const c of [win.startCol, win.startCol + 10, win.endCol - 1]) {
      const fullPx = x + (c - startCol) * fullStep
      const winPx  = win.x + (c - win.startCol) * winStep
      expect(winPx).toBeCloseTo(fullPx, 6)
    }
  })

  it('covers the visible range it was asked for', () => {
    const win = visibleColumnWindow(-3000, 14000, 0, 5000, 0, 1600)
    // Column-aligned, so it may extend slightly past — never fall short.
    expect(win.x).toBeLessThanOrEqual(0)
    expect(win.x + win.w).toBeGreaterThanOrEqual(1600)
  })

  it('handles a degenerate width without dividing by zero', () => {
    expect(visibleColumnWindow(0, 0, 0, 100, 0, 100)).toBe(null)
  })
})
