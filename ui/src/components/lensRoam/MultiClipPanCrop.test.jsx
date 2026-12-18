// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import MultiClipPanCrop from './MultiClipPanCrop.jsx'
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
    }
    window.xleth = { timeline: tl, undo: { beginGroup: vi.fn(async () => 1), endGroup: vi.fn(async () => true) } }
    vi.spyOn(console, 'log').mockImplementation(() => {})
    usePanCropClipboard.setState({ copied: { lens: { zoom: 2 }, keys: [], label: 'Hit' } })
    container = document.createElement('div')
    document.body.appendChild(container)
    root = createRoot(container)
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); delete window.xleth; vi.restoreAllMocks() })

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
