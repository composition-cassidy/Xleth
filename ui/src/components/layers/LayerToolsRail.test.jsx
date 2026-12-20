// @vitest-environment jsdom
//
// The layer tools rail: Auto-arrange writes Track Motion (adding the tracks that
// are not in the video first, when asked), and the magnet and its settings live
// in the layer tool store the viewer overlay reads.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import LayerToolsRail from './LayerToolsRail.jsx'
import useLayerToolStore from '../../stores/useLayerToolStore.js'
import { resetSharedUndoGrouper } from '../timeline/undoGroup.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LAYOUT = {
  columns: 3, rows: 3, canvasWidth: 1920, canvasHeight: 1080, previewFps: 30, slots: [],
  fullscreenLayers: [
    { trackId: 1, placement: 'behind', opacity: 1, zOrder: 0, box: { x: 0, y: 0, w: 1, h: 1 } },
    { trackId: 2, placement: 'behind', opacity: 1, zOrder: 1, box: { x: 0, y: 0, w: 1, h: 1 } },
  ],
}
const TRACKS = [1, 2, 3].map((id) => ({ id, name: `T${id}` }))
const START = useLayerToolStore.getState()

let container, root, timeline, undo
const flush = async () => { for (let i = 0; i < 6; i++) await act(async () => { await Promise.resolve() }) }
const button = (re) => [...container.querySelectorAll('button')].find((b) => re.test(b.textContent))

describe('LayerToolsRail', () => {
  beforeEach(async () => {
    container = document.createElement('div'); document.body.appendChild(container)
    root = createRoot(container)
    timeline = {
      getGridLayout: vi.fn(async () => LAYOUT),
      getTracks: vi.fn(async () => TRACKS),
      setFullscreenLayers: vi.fn(async () => true),
      setTrackRoam: vi.fn(async (trackId) => ({ trackId, changed: true })),
      setTrackRoamKeys: vi.fn(async (trackId) => ({ trackId, changed: true })),
    }
    undo = { beginGroup: vi.fn(async () => true), endGroup: vi.fn(async () => true) }
    window.xleth = { timeline, undo }
    resetSharedUndoGrouper()
    useLayerToolStore.setState(START, true)
    await act(async () => { root.render(<LayerToolsRail />) })
    await flush()
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); delete window.xleth })

  it('Arrange adds the unplaced tracks and lays every layer out, as one undo step', async () => {
    useLayerToolStore.getState().setArrange({ columns: 3, rows: 1 })
    await flush()
    await act(async () => { button(/^Arrange 3 layers$/).click() })
    await flush()
    expect(timeline.setFullscreenLayers.mock.calls[0][0].map((l) => l.trackId)).toEqual([1, 2, 3])
    // Three columns of one row: each a third as wide, 1/3 apart.
    const placed = Object.fromEntries(timeline.setTrackRoam.mock.calls.filter(([, p]) => 'offsetX' in p))
    expect(placed[1].offsetX).toBeCloseTo(-1 / 3)
    expect(placed[3].offsetX).toBeCloseTo(1 / 3)
    expect(placed[2]).toMatchObject({ offsetY: 0, scaleY: 1, scaleLinked: false })
    expect(placed[2].scale).toBeCloseTo(1 / 3)
    expect(timeline.setTrackRoamKeys).not.toHaveBeenCalled()
    expect(undo.beginGroup).toHaveBeenCalledTimes(1)
  })

  it('without "Add unplaced tracks" it arranges only the layers; Fit sizes the collage to them', async () => {
    const add = [...container.querySelectorAll('input[type="checkbox"]')][0]
    await act(async () => { add.click() })
    expect(button(/^Arrange 2 layers$/)).toBeTruthy()
    await act(async () => { button(/^Fit$/).click() })
    expect(useLayerToolStore.getState().arrange).toMatchObject({ columns: 2, rows: 1 })
  })

  it('the Snap toggle is the store the viewer reads', async () => {
    expect(useLayerToolStore.getState().snapEnabled).toBe(true)
    await act(async () => { button(/^Snap$/).click() })
    expect(useLayerToolStore.getState().snapEnabled).toBe(false)
    expect(container.querySelector('[aria-label="Snap grid spacing"]').getAttribute('aria-disabled')).toBe('true')
  })

  it('the canvas button is labelled as the project\'s output, and opens the Project output popover', async () => {
    const section = container.querySelector('section[aria-label="Project output"]')
    expect(section.textContent).toMatch(/Saved with the project; export starts from it\./)
    const open = button(/1920×1080 · 30/)
    expect(open.getAttribute('data-hint')).toMatch(/Preview quality is separate/)
    expect(document.querySelector('[role="group"][aria-label="Project output"]')).toBeNull()
    await act(async () => { open.click() })
    const pop = document.querySelector('[role="group"][aria-label="Project output"]')
    expect(pop).toBeTruthy()
    expect([...pop.querySelectorAll('button')].some((b) => /^Preview quality…$/.test(b.textContent))).toBe(true)
  })
})
