// @vitest-environment jsdom
//
// Motion view graph painter's pure parts (docs/XLETH_MOTION_VIEW_DESIGN.md R21): the
// Bezier handles of a note key pair it with the key after it in the engine's
// canonical CURVE order, not in drawn order (they differ under Cut zones).
import { beforeEach, describe, expect, it } from 'vitest'
import { drawGraphLayer, graphHandles, nextInRun, graphCurvesOf, resetGraphCache } from './motionGraph.js'
import { keyGlyph } from './motionDrawing.js'
import { buildMotionRows } from '../../motion/rowRegistry.js'
import { fixtureData, fixtureLensRoam, fixturePatterns, fixtureTracks } from '../../motion/providers/__tests__/fixtures.js'

const BEZ = [0.42, 0, 0.58, 1]
const K = (channel, pos, value, interp = 'Linear', anchor = 'Origin') => ({ channel, anchor, pos, value, interp })

function cutView(keySel) {
  const lr = fixtureLensRoam()
  // Head 100 then Tail 200 in curve order; under a 200-tick Cut note the Tail is drawn
  // at note-on (tick 0) and the Head at tick 100.
  lr.sources[0].hitCurve = [{ ...K('zoom', 100, 2, 'Bezier', 'Head'), bez: BEZ }, { ...K('zoom', 200, 1, 'Bezier', 'Tail'), bez: BEZ }]
  lr.sources[0].zones = { headTicks: 120, tailTicks: 240, shortNote: 'Cut' }
  const patterns = fixturePatterns()
  patterns[10].notes = [
    { id: 1, positionTicks: 0, durationTicks: 200, pitch: 60 },
    { id: 2, positionTicks: 1920, durationTicks: 960, pitch: 62 },
  ]
  const data = fixtureData({ lensRoam: lr, patterns })
  const layout = buildMotionRows({ tracks: fixtureTracks(), data, expanded: new Set(), trackRowHeight: 28 })
  return { layout, data, selectedRows: new Set(['t:1/lens/sourceLens.zoom']), keySel: new Set(keySel), draft: null, w: 800, h: 400, scrollOffset: 0, ppb: 40 }
}

beforeEach(() => resetGraphCache())

describe('Elastic in the graph', () => {
  const view = () => {
    const lensRoam = fixtureLensRoam()
    Object.assign(lensRoam.tracks[0].keys[0], { interp: 'Elastic', elastic: [4, 0.1] })
    const data = fixtureData({ lensRoam })
    const layout = buildMotionRows({ tracks: fixtureTracks(), data, expanded: new Set(), trackRowHeight: 28 })
    return { layout, data, selectedRows: new Set(['t:1/roam/roam.offsetX']), keySel: new Set(), draft: null, w: 800, h: 400, scrollOffset: 0, ppb: 40, scrollTop: 0, colorOf: () => '#808080' }
  }
  it('the auto-fit covers the swing below the first value and above the second', () => {
    const [curve] = graphCurvesOf(view())
    expect(curve.range.min).toBeLessThan(-1.2)
    expect(curve.range.max).toBeGreaterThan(4)
  })
  it('the drawn line has at least 12 points per period', () => {
    let points = 0
    const ctx = new Proxy({}, {
      get: (t, k) => (k in t ? t[k] : k === 'measureText' ? () => ({ width: 10 }) : k === 'lineTo' ? () => { points++ } : () => {}),
      set: (t, k, v) => { t[k] = v; return true },
    })
    const v = view()
    drawGraphLayer(ctx, { ...v, ppb: 10 })   // the 4-beat segment is 40 px wide: 20 points at 2 px
    expect(points).toBeGreaterThanOrEqual(120)
  })
  it('an Elastic key has a glyph of its own', () => {
    const shape = (interp) => {
      const calls = []
      keyGlyph(new Proxy({}, { get: (_, k) => (...a) => calls.push([k, ...a]) }), interp, 0, 0, 5)
      return JSON.stringify(calls)
    }
    expect(new Set(['Hold', 'Linear', 'EaseOut', 'Bezier', 'Elastic'].map(shape)).size).toBe(5)
  })
})

describe('graph handles of note keys (Cut)', () => {
  it('the Tail key drawn first under a short Cut note is the LAST key of its curve: no handles toward the Head', () => {
    const view = cutView(['h:1:100:zoom:Tail:200@0'])
    expect(graphHandles(view)).toEqual([])
    const [curve] = graphCurvesOf(view)
    const tail = curve.runs[0].keys.find((k) => k.ref.anchor === 'Tail')
    expect(nextInRun(curve, tail)).toBeNull()
  })

  it('Head -> Tail under a short Cut note is never played: no handles; under a long note it is', () => {
    expect(graphHandles(cutView(['h:1:100:zoom:Head:100@0']))).toEqual([])
    const long = graphHandles(cutView(['h:1:100:zoom:Head:100@1920']))
    expect(long).toHaveLength(1)
    expect([long[0].a.ref.anchor, long[0].b.ref.anchor]).toEqual(['Head', 'Tail'])
    expect([long[0].A.tick, long[0].B.tick]).toEqual([2020, 2680])
  })
})
