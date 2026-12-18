// @vitest-environment jsdom
//
// Component tests for the Video-tab flat track list: it renders every track
// sorted by real compositing zOrder (frontmost at top), separates unplaced
// tracks, selects a layer on click, and adds / removes tracks from the video.
// The reorder-commit math is unit-tested in trackPlacement.test.js; here we
// verify the list wiring + the context-menu actions fire the right IPC and
// NEVER call setTrackOrder.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import VideoTrackList from './VideoTrackList.jsx'
import useInspectorStore from '../../stores/useInspectorStore.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LAYOUT = {
  columns: 2, rows: 2, slots: [],
  fullscreenLayers: [
    { trackId: 1, placement: 'behind', opacity: 1, zOrder: 0 },
    { trackId: 2, placement: 'behind', opacity: 1, zOrder: 10 },
    { trackId: 3, placement: 'behind', opacity: 1, zOrder: -1 },
    { trackId: 4, placement: 'front',  opacity: 1, zOrder: 11 },
  ],
}
const TRACKS = [1, 2, 3, 4, 5].map(id => ({ id, name: `T${id}` }))

let container, root, timeline

async function flush() { await act(async () => { await Promise.resolve() }) }

async function render(tracks = TRACKS, layout = LAYOUT) {
  await act(async () => { root.render(<VideoTrackList tracks={tracks} layout={layout} />) })
  await flush()
}

function rows(scope = container) {
  return Array.from(scope.querySelectorAll('.vtl-row'))
}

function menuItemByLabel(label) {
  return Array.from(document.querySelectorAll('.track-context-menu [role^="menuitem"]'))
    .find(b => b.textContent.includes(label))
}

describe('VideoTrackList', () => {
  beforeEach(() => {
    container = document.createElement('div'); document.body.appendChild(container)
    root = createRoot(container)
    timeline = {
      setFullscreenLayers: vi.fn().mockResolvedValue(true),
      setTrackRoam: vi.fn().mockResolvedValue({ trackId: 5, changed: true }),
      setPlacementZOrder: vi.fn().mockResolvedValue(true),
      setVideoHoldLastFrame: vi.fn().mockResolvedValue(true),
      removeTrack: vi.fn().mockResolvedValue(true),
      setTrackOrder: vi.fn().mockResolvedValue(true),
    }
    window.xleth = { timeline }
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); vi.restoreAllMocks(); delete window.xleth })

  it('renders placed tracks sorted by zOrder DESC and an Unplaced section', async () => {
    await render()
    const placedList = container.querySelector('.vtl-list:not(.vtl-list--unplaced)')
    const names = rows(placedList).map(r => r.querySelector('.vtl-row-name').textContent)
    expect(names).toEqual(['T4', 'T2', 'T1', 'T3']) // z 11, 10, 0, -1

    const unplacedList = container.querySelector('.vtl-list--unplaced')
    expect(rows(unplacedList).map(r => r.querySelector('.vtl-row-name').textContent)).toEqual(['T5'])
  })

  it('a click selects the layer; the selected row is marked', async () => {
    await render()
    const row2 = rows().find(r => r.querySelector('.vtl-row-name').textContent === 'T2')
    await act(async () => { row2.click() })
    await flush()
    expect(useInspectorStore.getState().selection).toEqual({ kind: 'track', trackId: 2 })
    expect(row2.getAttribute('aria-current')).toBe('true')
  })

  it('right-click a layer → Remove from Video drops only that layer, never setTrackOrder', async () => {
    await render()
    const row1 = rows().find(r => r.querySelector('.vtl-row-name').textContent === 'T1')
    await act(async () => {
      row1.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, clientX: 20, clientY: 20 }))
    })
    await flush()
    const remove = menuItemByLabel('Remove from Video')
    expect(remove).toBeTruthy()
    await act(async () => { remove.click() })
    await flush()
    expect(timeline.setFullscreenLayers.mock.calls.at(-1)[0].map(l => l.trackId)).toEqual([2, 3, 4])
    expect(timeline.setTrackOrder).not.toHaveBeenCalled()
  })

  it('the + on an unplaced row adds it as a floating layer on top, filling the canvas', async () => {
    await render()
    const row5 = rows().find(r => r.querySelector('.vtl-row-name').textContent === 'T5')
    expect(rows().filter(r => r.querySelector('.vtl-row-add'))).toEqual([row5])   // only unplaced rows have it
    await act(async () => { row5.querySelector('.vtl-row-add').click() })
    await flush()
    const layers = timeline.setFullscreenLayers.mock.calls.at(-1)[0]
    expect(layers.find(l => l.trackId === 5)).toMatchObject({ zOrder: 12, box: { x: 0, y: 0, w: 1, h: 1 } })
    expect(timeline.setTrackRoam).toHaveBeenCalledWith(5, { bounds: 'Float' })
    expect(menuItemByLabel('Add to Video')).toBeFalsy()                           // no menu was opened
    expect(timeline.setTrackOrder).not.toHaveBeenCalled()
  })

  it('drag row 0 down past two rows reorders the DOM and commits new zOrders via setPlacementZOrder (no setTrackOrder)', async () => {
    await render()
    const placedSel = () => container.querySelector('.vtl-list:not(.vtl-list--unplaced)')
    const placedNames = () => rows(placedSel()).map(r => r.querySelector('.vtl-row-name').textContent)
    const placedRows = rows(placedSel()) // [T4, T2, T1, T3]
    const handle = placedRows[0].querySelector('.vtl-row-handle')

    // Start dragging T4 (top), hover over the 3rd row (T1, index 2), then release.
    await act(async () => { handle.dispatchEvent(new MouseEvent('mousedown', { bubbles: true })) })
    await flush()
    await act(async () => {
      // React derives onMouseEnter from a bubbling 'mouseover' whose relatedTarget
      // lies outside the entered element.
      placedRows[2].dispatchEvent(new MouseEvent('mouseover', { bubbles: true, relatedTarget: document.body }))
    })
    await flush()

    // Mid-drag: the local preview must have moved T4 into the 3rd slot.
    expect(placedNames()).toEqual(['T2', 'T1', 'T4', 'T3'])

    await act(async () => { document.dispatchEvent(new MouseEvent('mouseup', { bubbles: true })) })
    await flush()

    // New top→bottom order [T2, T1, T4, T3] → dense z [3, 2, 1, 0].
    expect(timeline.setTrackOrder).not.toHaveBeenCalled()
    const seen = Object.fromEntries(timeline.setPlacementZOrder.mock.calls.map(([id, z]) => [id, z]))
    expect(seen[2]).toBe(3)
    expect(seen[1]).toBe(2)
    expect(seen[4]).toBe(1)
    expect(seen[3]).toBe(0)
  })
})
