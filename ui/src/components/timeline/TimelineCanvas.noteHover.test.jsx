// @vitest-environment jsdom
//
// Reel lane -> Piano Roll hover (stores/useNoteHoverStore.js): the Reel block under
// the pointer publishes its { patternId, noteId } so the open Piano Roll marks that
// note; leaving the block, the lane or the canvas clears it; and the canvas
// repaints its content only when the hovered note changes.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'

// jsdom gives the canvas no size, so nothing is ever painted; record the repaint
// REQUESTS instead (each is one content or grid rebuild in the app).
const repaints = vi.hoisted(() => [])
vi.mock('./coalescedRedraw.js', () => ({
  createCoalescedRedraw: () => ({ request: (reason) => { repaints.push(reason) }, settle() {}, pending: false }),
}))

import TimelineCanvas from './TimelineCanvas.jsx'
import { buildTrackLayout } from './timelineRowLayout.js'
import { buildReelModel } from './reelLaneModel.js'
import useNoteHoverStore from '../../stores/useNoteHoverStore.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

// Pattern 7 on one track: note 1 at beats 0..1 (0..40px at 40 px per beat), note 2 at beats 2..3 (80..120px).
const n = (id, s, e) => ({ id, positionTicks: s, durationTicks: e - s, pitch: 60, velocity: 1 })
const tracks = [{ id: 1, name: 'Lead', type: 'Pattern', order: 0, cloneOf: -1, muted: false }]
const patterns = { 7: { id: 7, regionId: 100, lengthTicks: 3840, notes: [n(1, 0, 960), n(2, 1920, 2880)] } }
const patternBlocks = [{ id: 1, trackId: 1, patternId: 7, positionTicks: 0, durationTicks: 3840, offsetTicks: 0, loopEnabled: false }]
const regions = { 100: { id: 100, sourceId: 10, startTime: 0 } }
const sources = { 10: { id: 10, hasVideo: true, filePath: 'a.mp4', duration: 4 } }

let container
let root
let layout

function mount() {
  const reel = buildReelModel({ tracks, patternBlocks, patterns, regions, sources })
  layout = buildTrackLayout({ tracks, reelLanes: { 1: { collapsed: false, subRows: reel.byTrack.get(1).subRows } } })
  act(() => {
    root.render(
      <TimelineCanvas
        trackCount={tracks.length}
        pixelsPerBeatRef={{ current: 40 }}
        scrollOffsetRef={{ current: 0 }}
        playheadBeatRef={{ current: 0 }}
        clips={[]} regions={regions} tracks={tracks} selectedClipIds={new Set()}
        dropPreviewRef={{ current: null }}
        patternBlocks={patternBlocks} patterns={patterns} selectedBlockIds={new Set()} setSelectedBlockIds={vi.fn()}
        currentPatternIdByTrack={{}}
        activeTool="select"
        snapGranularity="Beat"
        setSelectedClipIds={vi.fn()}
        onFocusTrack={vi.fn()}
        timelineDisplaySettings={{}}
        trackLayout={layout}
        reel={reel}
        automationClips={[]}
        selectedAutomationClipIds={new Set()}
        setSelectedAutomationClipIds={vi.fn()}
      />,
    )
  })
  return container.querySelector('.timeline-canvas-container')
}

const hover = () => useNoteHoverStore.getState().hover
const move = (el, x, y) => act(() => {
  el.dispatchEvent(new MouseEvent('mousemove', { bubbles: true, clientX: x, clientY: y }))
})

beforeEach(() => {
  vi.spyOn(console, 'log').mockImplementation(() => {})
  vi.spyOn(console, 'warn').mockImplementation(() => {})
  vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockReturnValue(null)
  useNoteHoverStore.getState().clear()
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})

afterEach(() => {
  act(() => root.unmount())
  container.remove()
  useNoteHoverStore.getState().clear()
  vi.restoreAllMocks()
})

describe('TimelineCanvas Reel lane hover', () => {
  it('publishes the note of the Reel block under the pointer, and clears it off the block', () => {
    const el = mount()
    const lane = layout.getReelRows()[0]
    const y = lane.y + lane.height / 2
    move(el, 10, y)
    expect(hover()).toEqual({ patternId: 7, noteId: 1 })
    move(el, 100, y)
    expect(hover()).toEqual({ patternId: 7, noteId: 2 })
    move(el, 60, y)                    // the gap between the two blocks
    expect(hover()).toBeNull()
    move(el, 10, y)
    move(el, 10, lane.y - 6)           // up onto the track row: not a Reel lane
    expect(hover()).toBeNull()
  })

  it('clears the hover when the pointer leaves the canvas', () => {
    const el = mount()
    const lane = layout.getReelRows()[0]
    move(el, 10, lane.y + lane.height / 2)
    expect(hover()).not.toBeNull()
    act(() => { el.dispatchEvent(new MouseEvent('mouseout', { bubbles: true, relatedTarget: document.body })) })
    expect(hover()).toBeNull()
  })

  it('repaints when the hovered note changes (from the Piano Roll too), not on every move', () => {
    const el = mount()
    const lane = layout.getReelRows()[0]
    const y = lane.y + lane.height / 2
    const hoverRepaints = () => repaints.filter((r) => r === 'note-hover').length
    repaints.length = 0

    act(() => { useNoteHoverStore.getState().setHover(7, 2) })   // the Piano Roll hovers note 2
    expect(hoverRepaints()).toBe(1)

    move(el, 100, y)                   // the pointer lands on the same note's block here,
    move(el, 104, y)                   // and moves inside it
    expect(hover()).toEqual({ patternId: 7, noteId: 2 })
    expect(hoverRepaints()).toBe(1)

    move(el, 60, y)                    // off the block: one more, to remove the outline
    move(el, 62, y)                    // still on nothing
    expect(hoverRepaints()).toBe(2)
  })
})
