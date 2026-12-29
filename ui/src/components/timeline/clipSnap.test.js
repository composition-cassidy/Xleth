import { describe, expect, it } from 'vitest'
import { PPQ, beatsToTicks } from '../../constants/timeline.js'
import { snapClipTick } from './clipSnap.js'

const clip = (id, start, beats, trackId = 't') => ({
  id, trackId, positionTicks: beatsToTicks(start), durationTicks: beatsToTicks(beats),
})
// Beat snap at 96px a beat: one pixel is 10 ticks and the grid is magnetic.
const PPB = 96
const px = (n) => n * 10
const snap = (over) => snapClipTick({ granularity: 'Beat', ppb: PPB, trackId: 't', ...over })

describe('grid lines far apart: the nearest target in reach catches', () => {
  it('catches at 7px and is free at 9px, on whole ticks', () => {
    expect(snap({ tick: PPQ + px(7) })).toEqual({ tick: PPQ, line: { tick: PPQ, kind: 'grid', trackId: null } })
    expect(snap({ tick: PPQ + px(9) + 0.4 })).toEqual({ tick: PPQ + px(9), line: null })
  })

  it('a clip edge beats a farther grid line, and a nearer grid line beats it', () => {
    const clips = [clip('a', 0, 1.05)]           // ends 48 ticks (4.8px) after beat 1
    expect(snap({ tick: PPQ + 40, clips })).toEqual({ tick: 1008, line: { tick: 1008, kind: 'clip', trackId: 't' } })
    expect(snap({ tick: PPQ + 10, clips }).line.kind).toBe('grid')
  })

  it('only edges on the destination track count, and never a dragged clip', () => {
    const at = beatsToTicks(2.5)
    expect(snap({ tick: at + 20, clips: [clip('a', 2.5, 1, 'other')] }).line).toBeNull()
    expect(snap({ tick: at + 20, clips: [clip('a', 2.5, 1)], ignoreIds: new Set(['a']) }).line).toBeNull()
    expect(snap({ tick: at + 20, clips: [clip('a', 2.5, 1)] }).tick).toBe(at)
  })

  it('the playhead catches', () => {
    expect(snap({ tick: 1500, playheadTick: 1450 })).toEqual({
      tick: 1450, line: { tick: 1450, kind: 'playhead', trackId: null },
    })
  })

  it('a move tests its end too, and the closer catch wins', () => {
    const clips = [clip('a', 5.3, 1)]
    const length = beatsToTicks(0.7)
    const target = beatsToTicks(5.3)
    // Only the end is in reach.
    expect(snap({ tick: target - length + 30, length, clips }))
      .toEqual({ tick: target - length, line: { tick: target, kind: 'clip', trackId: 't' } })
    // Start 50 ticks past beat 1, end 20 past beat 2: the end is closer.
    expect(snap({ tick: PPQ + 50, length: 930 })).toMatchObject({ tick: PPQ + 30, line: { tick: beatsToTicks(2) } })
  })
})

describe('grid lines under 32px apart: the grid, or a real target', () => {
  const dense = (over) => snapClipTick({ granularity: '1/16', ppb: 40, trackId: 't', ...over })

  it('never leaves a position between the lines', () => {
    const clips = [clip('a', 3.1, 2.03)]
    const real = new Set([beatsToTicks(3.1), beatsToTicks(5.13)])
    for (let tick = 0; tick < beatsToTicks(8); tick += 7.3) {
      const got = dense({ tick, clips }).tick
      expect(got % 240 === 0 || real.has(got), `${tick} -> ${got}`).toBe(true)
    }
  })

  it('draws no line for plain rounding, and one for a clip edge', () => {
    expect(dense({ tick: 250 })).toEqual({ tick: 240, line: null })
    expect(dense({ tick: beatsToTicks(3.1) + 30, clips: [clip('a', 3.1, 2)] }).line.kind).toBe('clip')
  })

  it('switches at exactly 32px', () => {
    expect(snapClipTick({ tick: 300, granularity: 'Beat', ppb: 32 }).tick).toBe(300)
    expect(snapClipTick({ tick: 300, granularity: 'Beat', ppb: 31 }).tick).toBe(0)
  })
})

describe('modifiers', () => {
  const clips = [clip('a', 1.01, 1)]
  it('Alt is free, whatever is near', () => {
    expect(snap({ tick: PPQ + 3.4, clips, modifiers: { alt: true } })).toEqual({ tick: PPQ + 3, line: null })
  })
  it('Ctrl is the 1/8 grid', () => {
    expect(snap({ tick: PPQ + 300, clips, modifiers: { ctrl: true } })).toEqual({ tick: beatsToTicks(1.5), line: null })
  })
})

it('`inside` keeps the clip\'s own edges, and everything outside it, from catching', () => {
  const inside = clip('a', 1, 2)
  const near = clip('b', 1.02, 3)
  expect(snap({ tick: PPQ + 30, inside, clips: [inside] })).toEqual({ tick: PPQ + 30, line: null })
  expect(snap({ tick: PPQ + 5, inside, clips: [inside, near] }).tick).toBe(near.positionTicks)
})
