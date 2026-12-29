import { describe, expect, it, vi } from 'vitest'
import {
  CLIP_EDGE_KEEP_TICKS, applyClipCarves, carvedPieces, clipCrossfades, clipEdgeRange, planClipOverlap,
} from './clipOverlap.js'

const clip = (id, start, end, trackId = 1) => ({
  id, trackId, positionTicks: start, durationTicks: end - start, regionOffsetTicks: 0,
})
const plan = (existing, placed, moving = null) => {
  const { removeIds, carves } = planClipOverlap({
    existingClips: existing, placements: placed, movingClipIds: moving && new Set(moving),
  })
  return { removeIds, keep: Object.fromEntries(carves.map((c) => [c.clip.id, c.keep])) }
}
const UNCHANGED = { removeIds: [], keep: {} }

describe('planClipOverlap', () => {
  it('rule 1: a partial overlap keeps both clips unchanged', () => {
    expect(plan([clip(1, 0, 960)], [clip('n', 940, 1900)])).toEqual(UNCHANGED)
    expect(plan([clip(1, 1000, 2000)], [clip('n', 0, 1100)])).toEqual(UNCHANGED)
    // One placement may reach into a neighbour on each side.
    expect(plan([clip(1, 0, 960), clip(2, 960, 1920)], [clip('n', 900, 1000)])).toEqual(UNCHANGED)
  })

  it('leaves clips that only touch, and other tracks, alone', () => {
    expect(plan([clip(1, 0, 960), clip(2, 0, 960, 2)], [clip('n', 960, 1920)])).toEqual(UNCHANGED)
  })

  it('rule 2: a clip that is fully covered goes, also by several placements together', () => {
    expect(plan([clip(1, 100, 200)], [clip('n', 0, 960)])).toEqual({ removeIds: [1], keep: {} })
    expect(plan([clip(1, 0, 960)], [clip('n', 0, 960)])).toEqual({ removeIds: [1], keep: {} })
    expect(plan([clip(1, 100, 900)], [clip('n', 0, 500), clip('m', 500, 1000)])).toEqual({ removeIds: [1], keep: {} })
  })

  it('rule 3: a placement inside a longer clip cuts it around the placement', () => {
    expect(plan([clip(1, 0, 4000)], [clip('n', 1000, 2000)]).keep).toEqual({ 1: [[0, 1000], [2000, 4000]] })
    expect(plan([clip(1, 0, 4000)], [clip('n', 0, 1000)]).keep).toEqual({ 1: [[1000, 4000]] })
    expect(plan([clip(1, 0, 4000)], [clip('n', 3000, 4000)]).keep).toEqual({ 1: [[0, 3000]] })
    expect(plan([clip(1, 0, 4000)], [clip('n', 500, 1000), clip('m', 2000, 3000)]).keep)
      .toEqual({ 1: [[0, 500], [1000, 2000], [3000, 4000]] })
  })

  it('rule 4: never more than two clips at once', () => {
    // 1 and 2 crossfade on [800, 1000); a clip over that is the third.
    expect(plan([clip(1, 0, 1000), clip(2, 800, 3000)], [clip('n', 700, 1500)]))
      .toEqual({ removeIds: [], keep: { 1: [[0, 800]] } })
    // Two placements that crossfade each other, onto a third clip's end.
    expect(plan([clip(1, 0, 1000)], [clip('n', 700, 1500), clip('m', 900, 3000)]))
      .toEqual({ removeIds: [], keep: { 1: [[0, 900]] } })
  })

  it('rule 4 holds on random tracks, without touching the placements', () => {
    let seed = 7
    const rnd = (n) => { seed = (seed * 48271) % 2147483647; return seed % n }
    const depthOk = (spans, placed) => {
      const ticks = [...spans, ...placed].map(([s]) => s)
      const at = (list, t) => list.filter(([s, e]) => s <= t && t < e).length
      return ticks.every((t) => at(placed, t) === 0 || at(spans, t) === 0 || at(spans, t) + at(placed, t) <= 2)
    }
    for (let round = 0; round < 500; round++) {
      const existing = Array.from({ length: 6 }, (_, i) => { const s = rnd(900); return clip(i, s, s + 1 + rnd(300)) })
      const placed = Array.from({ length: 1 + rnd(3) }, (_, i) => { const s = rnd(900); return clip(`n${i}`, s, s + 1 + rnd(300)) })
      const { removeIds, keep } = plan(existing, placed)
      const left = existing.filter((c) => !removeIds.includes(c.id))
        .flatMap((c) => keep[c.id] ?? [[c.positionTicks, c.positionTicks + c.durationTicks]])
      expect(left.every(([s, e]) => e > s)).toBe(true)
      expect(depthOk(left, placed.map((c) => [c.positionTicks, c.positionTicks + c.durationTicks]))).toBe(true)
    }
  })

  it("ignores where the gesture's own clips were", () => {
    const [a, b, c] = [clip(1, 0, 960), clip(2, 960, 1920), clip(3, 1920, 2880)]
    expect(plan([a, b, c], [clip(2, 940, 1900), clip(3, 1900, 2860)], [2, 3])).toEqual(UNCHANGED)
  })
})

describe('carvedPieces', () => {
  it('a trim keeps the fade percentages, and reads on from where it was cut', () => {
    const c = { ...clip(1, 0, 1000), regionOffsetTicks: 50, fadeInPercent: 20, fadeOutPercent: 10 }
    expect(carvedPieces(c, [[300, 800]])).toEqual([{
      ...c, positionTicks: 300, durationTicks: 500, regionOffsetTicks: 350,
    }])
  })

  it('a hole leaves two pieces, each with its own end of the source and its own fade', () => {
    const c = { ...clip(1, 0, 4000), regionOffsetTicks: 0, fadeInPercent: 10, fadeOutPercent: 20 }
    const shape = (p) => [p.positionTicks, p.durationTicks, p.regionOffsetTicks, p.fadeInPercent, p.fadeOutPercent]
    expect(carvedPieces(c, [[0, 1000], [2000, 4000]]).map(shape))
      .toEqual([[0, 1000, 0, 40, 0], [2000, 2000, 2000, 0, 40]])
    expect(carvedPieces({ ...c, reversed: true }, [[0, 1000], [2000, 4000]]).map((p) => p.regionOffsetTicks))
      .toEqual([3000, 0])
  })
})

describe('applyClipCarves', () => {
  const calls = () => {
    let id = 100
    const log = []
    return {
      log,
      api: {
        resizeClip: vi.fn(async (...a) => { log.push(['resize', ...a]) }),
        resizeClipLeft: vi.fn(async (...a) => { log.push(['resizeLeft', ...a]) }),
        splitClips: vi.fn(async (entries) => entries.map((e) => { log.push(['split', e.clipId, e.splitTick]); return [++id, ++id] })),
        removeClips: vi.fn(async (ids) => { log.push(['remove', ...ids]) }),
      },
    }
  }

  it('trims keep the clip and move its source window with its left edge', async () => {
    const { log, api } = calls()
    await applyClipCarves([{ clip: clip(1, 0, 1000), keep: [[0, 800]] }, { clip: clip(2, 0, 1000), keep: [[300, 1000]] }], api)
    expect(log).toEqual([['resize', 1, 800, 0], ['resizeLeft', 2, 300, 700, 300]])
  })

  it('a hole is two splits and the removal of the middle', async () => {
    const { log, api } = calls()
    await applyClipCarves([{ clip: clip(1, 0, 4000), keep: [[0, 1000], [2000, 4000]] }], api)
    expect(log).toEqual([['split', 1, 2000], ['split', 101, 1000], ['remove', 104]])
  })
})

describe('clipEdgeRange', () => {
  const a = clip(1, 0, 1000), b = clip(2, 1000, 2000), c = clip(3, 2000, 3000)

  it('stops short of swallowing either neighbour', () => {
    expect(clipEdgeRange(a, 'right', [a, b, c]).max).toBe(2000 - CLIP_EDGE_KEEP_TICKS)
    expect(clipEdgeRange(c, 'left', [a, b, c]).min).toBe(1000 + CLIP_EDGE_KEEP_TICKS)
    // Pulling an edge in may not hide the clip under the neighbour it fades from.
    const over = clip(2, 900, 2000)
    expect(clipEdgeRange(over, 'right', [a, over]).min).toBe(1000 + CLIP_EDGE_KEEP_TICKS)
    expect(clipEdgeRange(a, 'left', [a, over]).max).toBe(900 - CLIP_EDGE_KEEP_TICKS)
  })

  it('never reaches a third clip', () => {
    const early = clip(3, 1500, 3000)       // crossfades with b from 1500
    expect(clipEdgeRange(a, 'right', [a, b, early]).max).toBe(1500)
    expect(clipEdgeRange(clip(4, 3000, 4000), 'left', [a, b, early]).min).toBe(2000)
  })

  it('always contains the edge as it stands, and is open without neighbours', () => {
    const long = clip(1, 0, 5000)
    const range = clipEdgeRange(long, 'right', [long, b])
    expect(range.min).toBeLessThanOrEqual(5000)
    expect(range.max).toBeGreaterThanOrEqual(5000)
    expect(clipEdgeRange(a, 'right', [a])).toEqual({ min: -Infinity, max: Infinity })
  })
})

describe('clipCrossfades', () => {
  const pairs = (clips) => clipCrossfades(clips).map((p) => [p.earlier.id, p.later.id, p.startTicks, p.endTicks])

  it('follows the engine rule', () => {
    expect(pairs([clip(2, 900, 2000), clip(1, 0, 1000)])).toEqual([[1, 2, 900, 1000]])
    expect(pairs([clip(1, 0, 1000), clip(2, 900, 1900), clip(3, 1800, 2800)])).toHaveLength(2)
    expect(pairs([clip(1, 0, 1000), clip(2, 1000, 2000)])).toEqual([])                     // butted
    expect(pairs([clip(1, 0, 2000), clip(2, 500, 1000)])).toEqual([])                      // nested
    expect(pairs([clip(1, 0, 1000), clip(2, 0, 1200)])).toEqual([])                        // same start
    expect(pairs([clip(1, 0, 1000), clip(2, 400, 1400), clip(3, 800, 1800)])).toEqual([])  // pile of three
    expect(pairs([clip(1, 0, 1000), clip(2, 900, 2000, 2)])).toEqual([])                   // two tracks
  })
})
