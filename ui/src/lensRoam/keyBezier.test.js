// Bezier segments and the multi-selection of the Roam / Lens key model: the JS port of
// KeyCurve.h's Bezier (pinned to the same numbers as engine/test/test_key_curve.cpp
// [10]), the batch op and the selection helpers.
import { describe, expect, it } from 'vitest'
import {
  DEFAULT_BEZ, applyKeyOp, bezierEase, interpOp, keyEquals, makeKey, sanitizeBez, segmentEase, valueAtEvent,
} from './lensKeyModel.js'
import {
  keysForRefs, sameKeyRef, setInterpForRefs,
} from './roamKeyModel.js'

const K = (channel, pos, value, interp = 'Linear', bez) => makeKey({ channel, anchor: 'Origin', pos, value, interp, bez })
const easeOut = (u) => 1 - (1 - u) * (1 - u)

describe('bezierEase: the JS port of KeyCurve.h bezierEase', () => {
  const us = Array.from({ length: 201 }, (_, i) => i / 200)
  it('(1/3,1/3,2/3,2/3) is a line; (1/3,2/3,2/3,1) is exactly EaseOut', () => {
    for (const u of us) {
      expect(bezierEase([1 / 3, 1 / 3, 2 / 3, 2 / 3], u)).toBeCloseTo(u, 6)
      expect(bezierEase([1 / 3, 2 / 3, 2 / 3, 1], u)).toBeCloseTo(easeOut(u), 6)
    }
  })
  it('the default (ease-in-out) is symmetric, monotone, 0.5 at the middle, and ends at 0 / 1', () => {
    let prev = -1
    for (const u of us) {
      const e = bezierEase(DEFAULT_BEZ, u)
      expect(e + bezierEase(DEFAULT_BEZ, 1 - u)).toBeCloseTo(1, 6)
      expect(e).toBeGreaterThanOrEqual(prev - 1e-12)
      prev = e
    }
    expect(bezierEase(DEFAULT_BEZ, 0.5)).toBeCloseTo(0.5, 6)
    for (const b of [DEFAULT_BEZ, [1, 0, 1, 0], [0, 1, 0, 1]]) {
      expect(bezierEase(b, 0)).toBe(0)
      expect(bezierEase(b, 1)).toBe(1)
    }
  })
  it('degenerate handles never give NaN; y above 1 overshoots', () => {
    for (const b of [[1, 0, 1, 0], [0, 1, 0, 1], [0, 0, 0, 0], [1, 1, 1, 1]]) {
      for (const u of us) expect(Number.isFinite(bezierEase(b, u))).toBe(true)
    }
    const back = [1 / 3, (1.70158 + 3) / 3, 2 / 3, 1]
    expect(Math.max(...us.map((u) => bezierEase(back, u)))).toBeGreaterThan(1.05)
  })
  it('a curve with a Bezier key: a + (b - a) * ease(u), exact at the keys; the next segment keeps its interp', () => {
    const c = [K('scale', 0, 2, 'Bezier'), K('scale', 100, 10), K('scale', 200, 4)]
    expect(valueAtEvent(c, 0, -1)).toBe(2)
    expect(valueAtEvent(c, 25, -1)).toBeCloseTo(2 + 8 * bezierEase(DEFAULT_BEZ, 0.25), 12)
    expect(valueAtEvent(c, 100, -1)).toBe(10)
    expect(valueAtEvent(c, 150, -1)).toBeCloseTo(7, 12)
    expect(segmentEase({ interp: 'Linear', bez: [1, 0, 1, 0] }, 0.3)).toBe(0.3)   // non-Bezier ignores bez
  })
  it('sanitizeBez clamps x into [0, 1], replaces non-finite with the default, leaves y free', () => {
    expect(sanitizeBez([-0.5, Number.NaN, 2, 3])).toEqual([0, 0, 1, 3])
    expect(sanitizeBez(undefined)).toEqual([...DEFAULT_BEZ])
  })
})

describe('key wire form, equality and the batch op', () => {
  it('a Bezier key always carries handles (default if none); any other key carries none', () => {
    expect(K('offsetX', 0, 1, 'Bezier').bez).toEqual([...DEFAULT_BEZ])
    expect('bez' in K('offsetX', 0, 1, 'Linear', [0, 0, 1, 1])).toBe(false)
  })
  it('keyEquals compares handles on Bezier keys only', () => {
    expect(keyEquals(K('offsetX', 0, 1, 'Bezier', [0.1, 0, 0.9, 1]), K('offsetX', 0, 1, 'Bezier', [0.2, 0, 0.9, 1]))).toBe(false)
    expect(keyEquals({ ...K('offsetX', 0, 1), bez: [1, 1, 1, 1] }, K('offsetX', 0, 1))).toBe(true)
  })
  it('a batch applies its ops in order as ONE result; null when none applied', () => {
    const keys = [K('offsetX', 0, 0), K('offsetX', 960, 1), K('scale', 0, 1)]
    const next = applyKeyOp(keys, interpOp([keys[0], keys[2]], 'Bezier', [0, 0, 0.58, 1]))
    expect(next.map((k) => k.interp)).toEqual(['Bezier', 'Linear', 'Bezier'])
    expect(next[0].bez).toEqual([0, 0, 0.58, 1])
    expect(applyKeyOp(keys, interpOp([K('rotationDeg', 5, 5)], 'Hold'))).toBeNull()
  })
  it('interpOp without a preset keeps a Bezier key\'s own handles and gives others the default', () => {
    const custom = K('offsetX', 0, 0, 'Bezier', [0.1, 0.2, 0.3, 0.4])
    const keys = [custom, K('offsetX', 960, 1)]
    const next = applyKeyOp(keys, interpOp(keys, 'Bezier'))
    expect(next[0]).toBe(custom)          // unchanged: the same object
    expect(next[1].bez).toEqual([...DEFAULT_BEZ])
    const back = applyKeyOp(next, interpOp(next, 'Linear'))
    expect(back.every((k) => k.interp === 'Linear' && !('bez' in k))).toBe(true)
  })
})

describe('multi-selection refs', () => {
  const keys = [K('offsetX', 0, 0), K('offsetX', 960, 1), K('scale', 0, 1)]
  it('refs address keys within half a tick', () => {
    const refs = [{ trackId: 1, channel: 'offsetX', pos: 0 }, { trackId: 1, channel: 'scale', pos: 0.2 }]
    expect(keysForRefs(keys, refs, 1)).toEqual([keys[0], keys[2]])
    expect(keysForRefs(keys, refs, 2)).toEqual([])
    expect(sameKeyRef(refs[1], { trackId: 1, channel: 'scale', pos: 0 })).toBe(true)
  })
  it('setInterpForRefs acts on the addressed keys of ONE track, else return the same list', () => {
    const refs = [{ trackId: 1, channel: 'offsetX', pos: 960 }, { trackId: 2, channel: 'offsetX', pos: 0 }]
    const next = setInterpForRefs(keys, refs, 1, 'Bezier')
    expect(next.map((k) => k.interp)).toEqual(['Linear', 'Bezier', 'Linear'])
    expect(setInterpForRefs(keys, refs, 3, 'Bezier')).toBe(keys)
  })
})
