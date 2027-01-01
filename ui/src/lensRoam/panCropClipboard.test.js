// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import {
  applyPanCropPresetToClips, copyClipPanCrop, pasteClipPanCrop, pasteSourcePanCrop,
  resetClipsPanCrop, usePanCropClipboard,
} from './panCropClipboard.js'
import { PANCROP_PRESETS, panCropPreset } from './panCropPresets.js'
import { LENS_FIELDS } from './lensRoamApi.js'
import { resetSharedUndoGrouper } from '../components/timeline/undoGroup.js'

const LENS = { fit: 'Cover', centerX: 0.3, centerY: 0.6, zoom: 1.8, rotationDeg: 5, flip: 'None', extra: 'x' }
const KEYS = [{ channel: 'Zoom', anchor: 'Origin', pos: 0, value: 1, interp: 'Linear', id: 9 }]

describe('PanCrop clipboard', () => {
  let tl, undo
  beforeEach(() => {
    resetSharedUndoGrouper()
    usePanCropClipboard.setState({ copied: null })
    tl = {
      getLensRoam: vi.fn(async () => ({ clips: [{ clipId: 1, lens: LENS, keys: KEYS }] })),
      setClipLens: vi.fn(async (id) => ({ clipId: id, changed: true })),
      setClipLensKeys: vi.fn(async (id) => ({ clipId: id, changed: true })),
      resetClipLens: vi.fn(async (id) => ({ clipId: id, changed: true })),
      setTrackLens: vi.fn(async () => ({ changed: true })),
    }
    undo = { beginGroup: vi.fn(async () => 7), endGroup: vi.fn(async () => true) }
    window.xleth = { timeline: tl, undo }
    vi.spyOn(console, 'log').mockImplementation(() => {})
  })
  afterEach(() => { delete window.xleth; vi.restoreAllMocks() })

  it('copies the framing and the keys, without fields the engine would refuse', async () => {
    const c = await copyClipPanCrop(1, 'Hit')
    expect(Object.keys(c.lens).sort()).toEqual([...LENS_FIELDS].sort())
    expect(c.keys).toEqual([{ channel: 'Zoom', anchor: 'Origin', pos: 0, value: 1, interp: 'Linear' }])
    expect(usePanCropClipboard.getState().copied.label).toBe('Hit')
  })

  it('an Elastic key keeps its amplitude and period', async () => {
    const elastic = { channel: 'zoom', anchor: 'Origin', pos: 0, value: 1, interp: 'Elastic', elastic: [2.5, 0.45] }
    tl.getLensRoam.mockResolvedValue({ clips: [{ clipId: 1, lens: LENS, keys: [elastic] }] })
    await copyClipPanCrop(1, 'Hit')
    await pasteClipPanCrop([4])
    expect(tl.setClipLensKeys.mock.calls[0][1]).toEqual([elastic])
  })

  it('pastes onto every clip in ONE undo group', async () => {
    await copyClipPanCrop(1, 'Hit')
    const n = await pasteClipPanCrop([4, 5, 5, 6])
    expect(n).toBe(3)
    expect(tl.setClipLens.mock.calls.map((c) => c[0])).toEqual([4, 5, 6])
    expect(tl.setClipLensKeys).toHaveBeenCalledTimes(3)
    expect(undo.beginGroup).toHaveBeenCalledTimes(1)
    expect(undo.beginGroup.mock.calls[0][0]).toMatch(/Paste PanCrop \(3 clips\)/)
    expect(undo.endGroup).toHaveBeenCalledWith(7)
  })

  it('a source gets the framing only; nothing copied pastes nothing', async () => {
    expect(await pasteClipPanCrop([4])).toBe(0)
    await copyClipPanCrop(1, 'Hit')
    await pasteSourcePanCrop(2, 3)
    expect(tl.setTrackLens).toHaveBeenCalledWith(2, 3, expect.objectContaining({ zoom: 1.8 }))
  })

  it('presets and reset reach every clip', async () => {
    await applyPanCropPresetToClips([4, 5], panCropPreset('face'))
    expect(tl.setClipLens).toHaveBeenCalledWith(4, expect.objectContaining({ zoom: 1.8, centerY: 0.38 }))
    await resetClipsPanCrop([4])
    expect(tl.resetClipLens).toHaveBeenCalledWith(4)
    expect(tl.setClipLensKeys).toHaveBeenCalledWith(4, [])
  })

  it('every preset is a whole, valid look', () => {
    for (const p of PANCROP_PRESETS) {
      // A framing look: it leaves how solid the picture is alone.
      expect(Object.keys(p.lens).sort(), p.id).toEqual(LENS_FIELDS.filter((f) => f !== 'opacity').sort())
      expect(['Stretch', 'Cover', 'Contain']).toContain(p.lens.fit)
      expect(p.lens.centerX).toBeGreaterThanOrEqual(0); expect(p.lens.centerX).toBeLessThanOrEqual(1)
      expect(p.lens.zoom).toBeGreaterThan(0)
      expect(p.hint).toBeTruthy()
    }
  })
})
