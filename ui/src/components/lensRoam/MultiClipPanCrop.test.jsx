// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import MultiClipPanCrop, { MIXED, sharedField } from './MultiClipPanCrop.jsx'
import { loadNotePicks, setNotePicksFields } from '../../lensRoam/notePicks.js'
import { usePanCropClipboard } from '../../lensRoam/panCropClipboard.js'
import { resetSharedUndoGrouper } from '../timeline/undoGroup.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

describe('MultiClipPanCrop', () => {
  let container, root, tl
  beforeEach(() => {
    resetSharedUndoGrouper()
    tl = {
      getClips: vi.fn(async () => [{ id: 1, regionId: 10 }, { id: 2, regionId: 10 }, { id: 3, regionId: 20 }]),
      getRegions: vi.fn(async () => [{ id: 10, sourceId: 100 }, { id: 20, sourceId: 200 }]),
      getSources: vi.fn(async () => [{ id: 100, hasVideo: true }, { id: 200, hasVideo: false }]),
      setClipLens: vi.fn(async (id) => ({ clipId: id, changed: true })),
      setClipLensKeys: vi.fn(async (id) => ({ clipId: id, changed: true })),
      getLensRoam: vi.fn(async ({ clipIds }) => ({
        clips: clipIds.map((id) => ({ clipId: id, lens: { fit: 'Cover', zoom: id === 1 ? 1 : 1.5, centerX: 0.5, centerY: 0.5 } })),
      })),
    }
    window.xleth = { timeline: tl, undo: { beginGroup: vi.fn(async () => 1), endGroup: vi.fn(async () => true) } }
    vi.spyOn(console, 'log').mockImplementation(() => {})
    usePanCropClipboard.setState({ copied: { lens: { zoom: 2 }, keys: [], label: 'Hit' } })
    container = document.createElement('div')
    document.body.appendChild(container)
    root = createRoot(container)
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); delete window.xleth; vi.restoreAllMocks() })

  it('sharedField: one value when every framing agrees, mixed when they differ', () => {
    expect(sharedField([{ zoom: 1 }, { zoom: 1 }], 'zoom')).toEqual({ value: 1, mixed: false })
    expect(sharedField([{ zoom: 1 }, { zoom: 1.5 }], 'zoom')).toEqual({ value: null, mixed: true })
    expect(sharedField(null, 'zoom')).toEqual({ value: null, mixed: false })
  })

  it('shows "—" where the clips differ, and a typed value sets only that field on every clip', async () => {
    await act(async () => { root.render(<MultiClipPanCrop clipIds={[1, 2, 3]} />) })
    for (let i = 0; i < 4; i++) await act(async () => { await Promise.resolve() })
    const zoom = container.querySelector('[aria-label="Zoom for the selected clips"]')
    expect(zoom.closest('[data-mixed]')).not.toBeNull()
    expect(zoom.value ?? zoom.textContent).toContain(MIXED)
    const cx = container.querySelector('[aria-label="Center X for the selected clips"]')
    expect(cx.value ?? cx.textContent).toContain('50')
    expect(container.querySelector('[role="radio"][aria-checked="true"]').textContent).toBe('Cover')
    const cover = [...container.querySelectorAll('[role="radio"]')].find((r) => r.textContent === 'Contain')
    await act(async () => { cover.click() })
    for (let i = 0; i < 4; i++) await act(async () => { await Promise.resolve() })
    expect(tl.setClipLens.mock.calls).toEqual([[1, { fit: 'Contain' }], [2, { fit: 'Contain' }]])
  })

  it('clips and notes of two sources: a typed zoom is what each one shows, in one undo step', async () => {
    const note = { id: 1, positionTicks: 0, durationTicks: 960 }
    tl.getPattern = vi.fn(async (id) => ({ id, regionId: id === 4 ? 40 : 50, lengthTicks: 3840, notes: [note] }))
    tl.getPatternBlocks = vi.fn(async () => [
      { id: 1, trackId: 6, patternId: 4, positionTicks: 0, durationTicks: 3840 },
      { id: 2, trackId: 7, patternId: 5, positionTicks: 0, durationTicks: 3840 },
    ])
    tl.setNotesLensKeys = vi.fn(async () => ({ changed: true }))
    tl.getLensRoam = vi.fn(async ({ clipIds = [], sources = [] }) => ({
      clips: clipIds.map((id) => ({ clipId: id, lens: { zoom: 1 } })),
      sources: sources.map((s) => ({ ...s, lens: { zoom: s.regionId === 40 ? 1 : 2 }, hitCurve: [], zones: null })),
      tracks: [],
    }))
    await act(async () => { root.render(<MultiClipPanCrop clipIds={[1]} byPattern={{ 4: new Set([1]), 5: new Set([1]) }} />) })
    for (let i = 0; i < 10; i++) await act(async () => { await Promise.resolve() })
    expect(container.querySelector('h2').textContent).toBe('1 clip and 2 notes')
    const zoom = container.querySelector('[aria-label="Zoom for the selected clips and notes"]')
    expect(zoom.closest('[data-mixed]')).not.toBeNull()
    const picks = await loadNotePicks({ 4: new Set([1]), 5: new Set([1]) })
    await setNotePicksFields(picks, { zoom: 3 })
    const [writes] = tl.setNotesLensKeys.mock.calls[0]
    // The second source starts at zoom 2, so its note only needs a factor of 1.5.
    expect(writes.map((w) => [w.patternId, w.keys[0].channel, w.keys[0].value])).toEqual([[4, 'zoom', 3], [5, 'zoom', 1.5]])

    tl.revertNotesToFollow = vi.fn(async () => ({ changed: true }))
    tl.resetClipLens = vi.fn(async (id) => ({ clipId: id, changed: true }))
    const reset = [...container.querySelectorAll('button')].find((b) => b.textContent === 'Reset')
    await act(async () => { reset.click() })
    for (let i = 0; i < 20; i++) await act(async () => { await Promise.resolve() })
    expect(tl.resetClipLens).toHaveBeenCalledTimes(1)
    expect(tl.revertNotesToFollow).toHaveBeenCalledWith([{ patternId: 4, noteId: 1 }, { patternId: 5, noteId: 1 }])
    expect(window.xleth.undo.beginGroup).toHaveBeenCalledTimes(1)
  })

  it('pastes onto the selected clips that have a picture, skipping audio-only ones', async () => {
    await act(async () => { root.render(<MultiClipPanCrop clipIds={[1, 2, 3]} />) })
    await act(async () => { await Promise.resolve(); await Promise.resolve() })
    expect(container.textContent).toContain('2 of 3 clips that have a picture')
    const paste = [...container.querySelectorAll('button')].find((b) => b.textContent === 'Paste PanCrop')
    expect(paste.disabled).toBe(false)
    await act(async () => { paste.click() })
    await act(async () => { await Promise.resolve(); await Promise.resolve() })
    expect(tl.setClipLens.mock.calls.map((c) => c[0])).toEqual([1, 2])
  })
})
