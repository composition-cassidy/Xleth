import { describe, expect, it } from 'vitest'
import {
  MASTER_TRACK_ID, masterFxFromWire, masterFxIntensityAt, masterFxToWire, newMasterFx, patchMasterFx,
} from './masterFxModel.js'
import { masterFxProvider } from '../motion/providers/masterFxProvider.js'
import { buildMotionRows, rowKeys } from '../motion/rowRegistry.js'
import { collapsePlan } from '../motion/motionPlan.js'
import { planKeyEdits } from '../motion/motionGestureModel.js'

const wire = [
  { id: 3, enabled: true, type: 'pixelate', intensity: 0, pixelateMaxBlockPx: 48,
    keys: [{ pos: 0, value: 0, interp: 'Linear' }, { pos: 960, value: 1, interp: 'Hold' }] },
  { id: 4, enabled: false, type: 'blurThrough', intensity: 0.5, blurRadiusPx: 500, keys: [] },
  { id: 5, type: 'crossfade', intensity: 1 },
]

describe('master effects model', () => {
  it('reads the wire list: unknown types dropped, settings held to their range', () => {
    const list = masterFxFromWire(wire)
    expect(list.map((f) => f.id)).toEqual([3, 4])
    expect(list[0].pixelateMaxBlockPx).toBe(48)
    expect(list[1].blurRadiusPx).toBe(48)
    expect(list[1].geomAngleDeg).toBe(0)
  })

  it('evaluates Intensity from the keys, or the base when unkeyed', () => {
    const [pix, blur] = masterFxFromWire(wire)
    expect(masterFxIntensityAt(pix, 480)).toBeCloseTo(0.5)
    expect(masterFxIntensityAt(pix, 5000)).toBe(1)
    expect(masterFxIntensityAt(blur, 5000)).toBe(0.5)
  })

  it('round-trips to the wire; a new effect goes without an id', () => {
    const back = masterFxToWire([...masterFxFromWire(wire), newMasterFx('glitch')])
    expect(back[0]).toMatchObject({ id: 3, type: 'pixelate', pixelateMaxBlockPx: 48 })
    expect(back[0].keys).toEqual([{ pos: 0, value: 0, interp: 'Linear' }, { pos: 960, value: 1, interp: 'Hold' }])
    expect(back[2]).toMatchObject({ type: 'glitch', intensity: 1, glitchBlockPx: 24 })
    expect('id' in back[2]).toBe(false)
  })
})

describe('master effects in Motion view', () => {
  const data = { tracks: [], masterFx: masterFxFromWire(wire) }
  const open = new Set([`t:${MASTER_TRACK_ID}`, `t:${MASTER_TRACK_ID}/fx3`])

  it('adds one Master video row with a group and an Intensity row per effect', () => {
    const layout = buildMotionRows({ tracks: [], data, expanded: open })
    expect(layout.rows.map((r) => r.label)).toEqual(['Master video', 'Pixelate', 'Intensity', 'Blur (off)'])
    expect(buildMotionRows({ tracks: [], data: { tracks: [] }, expanded: open }).rows).toEqual([])
  })

  it('lists the keys and plans edits as one masterFx write', () => {
    const layout = buildMotionRows({ tracks: [], data, expanded: open })
    const row = layout.rows[2]
    const keys = rowKeys(row, data)
    expect(keys.map((k) => k.id)).toEqual(['mx:3:0', 'mx:3:960'])
    expect(masterFxProvider.valueAt(row, data, 480)).toBeCloseTo(0.5)

    const [w] = collapsePlan(masterFxProvider.valuePlan(row, data, 480, 0.25))
    expect(w.kind).toBe('masterFx')
    const next = patchMasterFx(data.masterFx, w.patches)
    expect(masterFxToWire(next)[0].keys.map((k) => [k.pos, k.value])).toEqual([[0, 0], [480, 0.25], [960, 1]])
    expect(next[1]).toBe(data.masterFx[1])

    // Stopwatch off folds the keys into the base at the playhead.
    const [off] = masterFxProvider.stopwatchPlan(row, data, 480, false)
    expect(off.patches[3]).toEqual({ intensity: 0.5, keys: [] })

    // Dragging a key (the gesture model) writes the same kind.
    const plan = planKeyEdits(data, [{ ref: keys[1].ref, key: keys[1].key, pos: 1200 }])
    expect(plan).toHaveLength(1)
    expect(plan[0].kind).toBe('masterFx')
    expect(plan[0].patches[3].keys.map((k) => k.pos)).toEqual([0, 1200])
  })
})
