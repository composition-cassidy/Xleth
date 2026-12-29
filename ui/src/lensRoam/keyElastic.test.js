// Elastic segments: the JS port of KeyCurve.h's elasticEase, pinned to the same six
// numbers as engine/test/test_key_curve.cpp [11] so preview math and UI cannot drift.
import { describe, expect, it } from 'vitest'
import {
  INTERPS, applyKeyOp, curvePatch, curveSamples, elasticEase, elasticReach, interpOp, keyEquals, makeKey,
  noteSpan, sanitizeElastic, segmentEase, valueAtEvent, valueAtNote, walkCurve,
} from './lensKeyModel.js'
import { resolveRoamAt, setInterpForRefs } from './roamKeyModel.js'

const K = (channel, pos, value, interp = 'Linear', elastic) => makeKey({ channel, anchor: 'Origin', pos, value, interp, elastic })

describe('elasticEase: the JS port of KeyCurve.h elasticEase', () => {
  it.each([
    [1, 0.3, 0.1, 1.249756], [1, 0.3, 0.25, 0.912014], [1, 0.3, 0.5, 1.015152],
    [2, 0.5, 0.1, 1.668477], [2, 0.5, 0.25, 1.175972], [2, 0.5, 0.5, 0.969697],
  ])('A=%f P=%f at u=%f is %f', (a, p, u, want) => {
    expect(elasticEase([a, p], u)).toBeCloseTo(want, 6)
    expect(segmentEase({ interp: 'Elastic', elastic: [a, p] }, u)).toBeCloseTo(want, 6)
  })
  it('is exactly 0 and 1 at the ends and arrives there without a jump, at every extreme', () => {
    for (const s of [[1, 0.1], [1, 1], [4, 0.1], [4, 1]]) {
      expect(elasticEase(s, 0)).toBe(0)
      expect(elasticEase(s, -1)).toBe(0)
      expect(elasticEase(s, 1)).toBe(1)
      expect(elasticEase(s, 2)).toBe(1)
      expect(Math.abs(elasticEase(s, 1e-9))).toBeLessThan(1e-6)
      expect(Math.abs(elasticEase(s, 1 - 1e-9) - 1)).toBeLessThan(1e-6)
    }
  })
  it('settings are clamped; non-finite or missing ones become the default', () => {
    expect(sanitizeElastic([0, 5])).toEqual([1, 1])
    expect(sanitizeElastic([99, 0])).toEqual([4, 0.1])
    expect(sanitizeElastic([Number.NaN, Infinity])).toEqual([1, 0.3])
    expect(sanitizeElastic(undefined)).toEqual([1, 0.3])
  })
  it('plays on event keys and on note-anchored keys, exact at the keys', () => {
    const event = [K('scale', 0, 2, 'Elastic', [2, 0.5]), K('scale', 100, 10)]
    expect(valueAtEvent(event, 10, 0)).toBeCloseTo(2 + 8 * 1.668477, 5)
    expect(valueAtEvent(event, 100, 0)).toBe(10)
    const note = event.map((k, i) => ({ ...k, anchor: i ? 'Tail' : 'Head', pos: 0 }))
    const span = noteSpan(960, { headTicks: 120, tailTicks: 240, shortNote: 'Squash' })
    expect(valueAtNote(note, span, 96, 0)).toBeCloseTo(2 + 8 * 1.668477, 5)
  })
  it('limited properties stay in range at the wildest setting', () => {
    const keys = [
      K('scale', 0, 0.1, 'Elastic', [4, 0.1]), K('scale', 960, 2),
      K('opacity', 0, 0, 'Elastic', [4, 0.1]), K('opacity', 960, 1),
      K('offsetX', 0, 0, 'Elastic', [4, 0.1]), K('offsetX', 960, 1),
    ]
    let dipped = false
    for (let t = 0; t <= 960; t++) {
      const r = resolveRoamAt({}, keys, t)
      expect(r.scale).toBeGreaterThan(0)
      expect(r.opacity).toBeGreaterThanOrEqual(0)
      expect(r.opacity).toBeLessThanOrEqual(1)
      if (r.offsetX < -1) dipped = true
    }
    expect(dipped).toBe(true)
  })
})

describe('key wire form and edits', () => {
  it('only an Elastic key carries elastic; leaving the curve drops it', () => {
    expect(INTERPS).toContain('Elastic')
    expect(K('zoom', 0, 1, 'Elastic')).toEqual({ channel: 'zoom', anchor: 'Origin', pos: 0, value: 1, interp: 'Elastic', elastic: [1, 0.3] })
    expect(K('zoom', 0, 1, 'Linear', [2, 0.5])).not.toHaveProperty('elastic')
    expect(makeKey({ ...K('zoom', 0, 1, 'Elastic', [2, 0.5]), interp: 'Bezier' })).not.toHaveProperty('elastic')
  })
  it('settings count for equality on Elastic keys only', () => {
    expect(keyEquals(K('zoom', 0, 1, 'Elastic', [2, 0.5]), K('zoom', 0, 1, 'Elastic', [2, 0.4]))).toBe(false)
    expect(keyEquals({ ...K('zoom', 0, 1), elastic: [2, 0.5] }, K('zoom', 0, 1))).toBe(true)
  })
  it('one box edits its own setting on several keys and leaves each key the other one', () => {
    const keys = [K('zoom', 0, 1, 'Elastic', [2, 0.5]), K('zoom', 10, 2, 'Elastic', [3, 0.2]), K('zoom', 20, 1)]
    const next = applyKeyOp(keys, interpOp(keys.slice(0, 2), 'Elastic', [1.5, null]))
    expect(next.map((k) => k.elastic)).toEqual([[1.5, 0.5], [1.5, 0.2], undefined])
    expect(curvePatch(keys[2], 'Elastic')).toEqual({ interp: 'Elastic', elastic: [1, 0.3] })
    expect(curvePatch(keys[0], 'Elastic')).toEqual({ interp: 'Elastic', elastic: [2, 0.5] })
    const refs = [{ trackId: 1, channel: 'zoom', pos: 0 }, { trackId: 1, channel: 'zoom', pos: 10 }]
    expect(setInterpForRefs(keys, refs, 1, 'Elastic', [null, 0.9]).map((k) => k.elastic)).toEqual([[2, 0.9], [3, 0.9], undefined])
  })
})

describe('drawing', () => {
  const draw = (elastic, width, len = 960) => {
    const keys = [K('zoom', 0, 0, 'Elastic', elastic), K('zoom', len, 1)]
    const pts = []
    walkCurve({ keys, times: [0, len], x0: 0, x1: width, timeAt: (x) => (x / width) * len, pxPerTick: width / len }, (x, v) => pts.push([x, v]))
    return pts
  }
  it('at least 12 samples per period, whatever the zoom', () => {
    expect(curveSamples({ interp: 'Linear' })).toBe(16)
    expect(curveSamples({ interp: 'Elastic', elastic: [1, 0.1] })).toBe(120)
    for (const width of [20, 300, 5000]) {
      for (const p of [0.1, 0.3, 1]) expect(draw([2, p], width).length).toBeGreaterThanOrEqual(12 / p)
    }
  })
  it('draws the evaluator\'s own values and reaches the last point', () => {
    const pts = draw([2, 0.5], 300)
    for (const [x, v] of pts) expect(v).toBeCloseTo(elasticEase([2, 0.5], x / 300), 9)
    expect(pts.at(-1)).toEqual([300, 1])
  })
  it('an ordinary curve keeps its 2 px step', () => {
    const pts = []
    walkCurve({ keys: [K('zoom', 0, 0), K('zoom', 100, 1)], times: [0, 100], x0: 0, x1: 100, timeAt: (x) => x, pxPerTick: 1 }, (x) => pts.push(x))
    expect(pts).toHaveLength(51)
  })
  it('elasticReach covers the whole swing, and holds a minimum for log lanes', () => {
    const keys = [K('zoom', 0, 1, 'Elastic', [4, 0.1]), K('zoom', 100, 2), K('zoom', 200, 5)]
    const [lo, hi, ...rest] = elasticReach(keys)
    expect(rest).toEqual([])
    const drawn = draw([4, 0.1], 4000).map(([, v]) => 1 + v)
    expect(lo).toBeLessThan(0)
    expect(Math.abs(lo - Math.min(...drawn))).toBeLessThan(0.05)
    expect(Math.abs(hi - Math.max(...drawn))).toBeLessThan(0.05)
    expect(elasticReach(keys, 0.05)[0]).toBe(0.05)
  })
})
