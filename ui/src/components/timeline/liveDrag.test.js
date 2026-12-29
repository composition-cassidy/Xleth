import { describe, expect, it } from 'vitest'
import { previewDrag, sameContent } from './liveDrag.js'
import { planClipOverlap } from './clipOverlap.js'

const clip = (id, start, end, over) => ({
  id, trackId: 't', positionTicks: start, durationTicks: end - start, regionOffsetTicks: 0, ...over,
})
const at = (c, start, over) => ({ ...c, positionTicks: start, ...over })
const spans = (clips) => clips.map((c) => [c.id, c.positionTicks, c.positionTicks + c.durationTicks])
const ids = (set) => [...set].sort()

describe('previewDrag', () => {
  it('no clip is ever on both layers, or on neither', () => {
    // a-b-c is one run of crossfades; e is on its own.
    const clips = [clip('a', 0, 1000), clip('b', 800, 1800), clip('c', 1700, 2600), clip('d', 4000, 4500), clip('e', 6000, 7000)]
    for (let start = 0; start <= 7000; start += 50) {
      for (const gesture of ['move', 'duplicate']) {
        const p = previewDrag({ clips, placed: [at(clips[3], start)], gesture })
        const under = clips.filter((c) => !p.hiddenIds.has(c.id))
        const over = [...p.clips, ...p.removed]
        // Everything the drop leaves, plus what it removes, is painted exactly once.
        const painted = [...under, ...over]
        expect(spans(painted).sort()).toEqual(spans([...p.result, ...p.removed]).sort())
        // And nothing on the overlay lies over a clip of the content layer.
        for (const a of over) for (const b of under) {
          const overlap = a.positionTicks < b.positionTicks + b.durationTicks && b.positionTicks < a.positionTicks + a.durationTicks
          expect(overlap, `${gesture} ${start}: ${a.id} over ${b.id}`).toBe(false)
        }
      }
    }
  })

  it('takes the whole run of crossfades along, and leaves the rest', () => {
    const clips = [clip('a', 0, 1000), clip('b', 800, 1800), clip('d', 4000, 4500), clip('e', 6000, 7000)]
    const p = previewDrag({ clips, placed: [at(clips[2], 1700)], gesture: 'move' })
    expect(ids(p.hiddenIds)).toEqual(['a', 'b', 'd'])
    expect(p.clips.map((c) => c.id)).toEqual(['a', 'b', 'd'])
  })

  it('shows the drop: a covered clip apart, a cut one already cut', () => {
    const covered = [clip('s', 100, 200), clip('d', 5000, 6000)]
    const over = previewDrag({ clips: covered, placed: [at(covered[1], 0)], gesture: 'move' })
    expect(over.removed).toEqual([covered[0]])
    expect(spans(over.clips)).toEqual([['d', 0, 1000]])

    const long = [clip('n', 0, 4000), clip('d', 5000, 6000)]
    const cut = previewDrag({ clips: long, placed: [at(long[1], 1000)], gesture: 'move' })
    expect(spans(cut.clips)).toEqual([['n', 0, 1000], ['d', 1000, 2000], ['n', 2000, 4000]])
    expect(cut.removed).toEqual([])
  })

  it('previews the plan the commit makes, whatever order the clips come in', () => {
    // Three at once, and either neighbour could give way by the same amount.
    const clips = [clip('a', 0, 1000), clip('b', 800, 1800), clip('d', 5000, 5400)]
    const placed = [at(clips[2], 700)]
    const plan = (list) => planClipOverlap({ existingClips: list, placements: placed, movingClipIds: new Set(['d']) })
    expect(plan([...clips].reverse())).toEqual(plan(clips))
    const { clips: shown, removed } = previewDrag({ clips, placed, gesture: 'move' })
    const kept = plan(clips).carves.flatMap(({ clip: c, keep }) => keep.map(([s, e]) => [c.id, s, e]))
    expect(spans(shown)).toEqual(expect.arrayContaining(kept))
    expect(removed.map((c) => c.id)).toEqual(plan(clips).removeIds)
  })

  it('a copy keeps its source on the content layer, unless it lands on it', () => {
    const clips = [clip('a', 0, 1000)]
    expect(previewDrag({ clips, placed: [at(clips[0], 3000)], gesture: 'duplicate' }).hiddenIds.size).toBe(0)
    const onto = previewDrag({ clips, placed: [at(clips[0], 0)], gesture: 'duplicate' })
    expect(onto.removed).toEqual(clips)
    expect(ids(onto.hiddenIds)).toEqual(['a'])
    const beside = previewDrag({ clips, placed: [at(clips[0], 900)], gesture: 'duplicate' })
    expect(ids(beside.hiddenIds)).toEqual(['a'])
    expect(spans(beside.clips)).toEqual([['a', 0, 1000], ['a', 900, 1900]])
  })

  it('an edge drag makes no room', () => {
    const clips = [clip('a', 0, 1000), clip('b', 1000, 2000)]
    const p = previewDrag({ clips, placed: [{ ...clips[0], durationTicks: 1900 }], gesture: 'edge' })
    expect(spans(p.clips)).toEqual([['a', 0, 1900], ['b', 1000, 2000]])
  })
})

it('the content layer is stale only when the hidden clips or the list change', () => {
  const clips = [clip('a', 0, 1000), clip('b', 2000, 3000)]
  const drag = (start, list = clips) => previewDrag({ clips: list, placed: [at(clips[0], start)], gesture: 'move' })
  expect(sameContent(drag(10), drag(20))).toBe(true)
  expect(sameContent(drag(10), drag(1500))).toBe(false)
  expect(sameContent(drag(10), drag(10, [...clips]))).toBe(false)
  expect(sameContent(null, drag(10))).toBe(false)
  expect(sameContent(null, null)).toBe(true)
})
