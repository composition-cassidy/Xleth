// @vitest-environment jsdom
//
// Fade handles and the volume pill against the select tool: a press released on
// one is a plain click on the clip, travel past the drag threshold edits, and the
// rest of a clip's edge trims with the cursor saying so.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'

import TimelineCanvas from './TimelineCanvas.jsx'
import { computeClipControlGeometry } from './clipControlSpec.js'
import { getClipRect } from './blockGeometry.js'
import { DEFAULT_TRACK_HEIGHT, setTimelineTrackHeight } from '../../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const PPB = 60 // 960 ticks = 60px
const tracks = [{ id: 1, name: 'Vox', type: 'Clip', order: 0, cloneOf: -1, muted: false }]
const regions = { 100: { id: 100, sourceId: 10, startTime: 0, endTime: 60, name: 'r' } }

let container, root, props, rect, canvas

function mount(rowHeight, width) {
  setTimelineTrackHeight(rowHeight)
  const clip = {
    id: 5, trackId: 1, regionId: 100, positionTicks: 960, durationTicks: width * 16,
    regionOffsetTicks: 0, velocity: 1, fadeInPercent: 0, fadeOutPercent: 0,
  }
  rect = getClipRect(clip, { 1: 0 }, 0, PPB)
  props = {
    trackCount: 1,
    pixelsPerBeatRef: { current: PPB }, scrollOffsetRef: { current: 0 }, playheadBeatRef: { current: 0 },
    bpm: 120, clips: [clip], regions, tracks, selectedClipIds: new Set(),
    dropPreviewRef: { current: null }, patternBlocks: [], patterns: {},
    selectedBlockIds: new Set(), setSelectedBlockIds: vi.fn(), currentPatternIdByTrack: {},
    activeTool: 'select', snapGranularity: 'Beat', setSelectedClipIds: vi.fn(), setStickyNoteLength: vi.fn(),
    onFocusTrack: vi.fn(), onClickSeek: vi.fn(), onResizeClip: vi.fn(), onResizeClipLeft: vi.fn(),
    onSetClipFade: vi.fn(), onSetClipVelocity: vi.fn(),
    onBeginClipControlEdit: vi.fn(async () => ({ sessionId: 's' })),
    onPreviewClipControlEdit: vi.fn(), onCommitClipControlEdit: vi.fn(), onCancelClipControlEdit: vi.fn(),
    timelineDisplaySettings: {}, automationClips: [], selectedAutomationClipIds: new Set(),
    setSelectedAutomationClipIds: vi.fn(),
  }
  act(() => { root.render(<TimelineCanvas {...props} />) })
  canvas = container.querySelector('.timeline-canvas-container')
}

const fire = (target, type, x, y, more) => act(async () => {
  target.dispatchEvent(new MouseEvent(type, { bubbles: true, clientX: x, clientY: y, button: 0, ...more }))
})
const press = async (x, y, dx = 0, dy = 0, more) => {
  await fire(canvas, 'mousedown', x, y, more)
  if (dx || dy) await fire(window, 'mousemove', x + dx, y + dy, more)
  await fire(window, 'mouseup', x + dx, y + dy, more)
}
const noEdit = () => {
  for (const fn of ['onBeginClipControlEdit', 'onCommitClipControlEdit', 'onPreviewClipControlEdit',
    'onSetClipFade', 'onSetClipVelocity']) expect(props[fn], fn).not.toHaveBeenCalled()
}

beforeEach(() => {
  vi.spyOn(console, 'log').mockImplementation(() => {})
  vi.spyOn(console, 'warn').mockImplementation(() => {})
  vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockReturnValue(null)
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})
afterEach(() => {
  act(() => root.unmount())
  container.remove()
  setTimelineTrackHeight(DEFAULT_TRACK_HEIGHT)
  vi.restoreAllMocks()
})

describe.each([[36, 60], [36, 300], [72, 60], [72, 300]])('%ipx row, %ipx clip', (rowHeight, width) => {
  beforeEach(() => mount(rowHeight, width))
  const bottom = () => rect.y + rect.h - 1
  const edges = () => [
    { x: rect.x, inward: 30, resize: 'onResizeClipLeft', cls: 'resizing-left' },
    { x: rect.x + rect.w - 1, inward: -30, resize: 'onResizeClip', cls: 'resizing-right' },
  ]

  it('trims either edge from its middle and at 60% down, with the trim cursor', async () => {
    for (const { x, inward, resize, cls } of edges()) {
      for (const y of [rect.y + rect.h / 2, rect.y + rect.h * 0.6]) {
        props[resize].mockClear()
        await fire(canvas, 'mousemove', x, y)
        expect(canvas.classList.contains(cls)).toBe(true)
        expect(canvas.style.cursor).toBe('')
        await press(x, y, inward)
        expect(props[resize]).toHaveBeenCalledTimes(1)
      }
    }
    noEdit()
  })

  it('a click on a fade handle is a click on the clip', async () => {
    for (const { x } of edges()) {
      props.onClickSeek.mockClear()
      await fire(canvas, 'mousemove', x, bottom())
      expect(canvas.style.cursor).toBe('var(--cursor-ew-resize)')
      await press(x, bottom(), 2)
      expect(props.onClickSeek).toHaveBeenCalledTimes(1)
    }
    expect(props.setSelectedClipIds).toHaveBeenCalled()
    noEdit()
  })

  it('a Ctrl or Shift click on a handle selects without seeking', async () => {
    await press(rect.x, bottom(), 0, 0, { ctrlKey: true })
    await press(rect.x, bottom(), 0, 0, { shiftKey: true })
    expect(props.setSelectedClipIds).toHaveBeenCalled()
    expect(props.onClickSeek).not.toHaveBeenCalled()
    noEdit()
  })

  it('a drag past the threshold still edits the fade', async () => {
    await press(rect.x, bottom(), 12)
    expect(props.onCommitClipControlEdit).toHaveBeenCalledTimes(1)
    expect(props.onCommitClipControlEdit.mock.calls[0][1].fadeInPercent).toBeCloseTo((12 / rect.w) * 100, 3)
    expect(props.onClickSeek).not.toHaveBeenCalled()
  })

  it('a double-click on a fade handle still resets it', async () => {
    await fire(canvas, 'dblclick', rect.x, bottom())
    expect(props.onCommitClipControlEdit).toHaveBeenCalledWith('s', { fadeInPercent: 0 })
  })

  if (width >= 120) {
    it('the pill: a click seeks, a drag sets the volume', async () => {
      const { anchor } = computeClipControlGeometry({ clip: props.clips[0], rect }).gain
      await press(anchor.x, anchor.y)
      expect(props.onClickSeek).toHaveBeenCalledTimes(1)
      noEdit()
      await press(anchor.x, anchor.y, 0, 20)
      expect(props.onCommitClipControlEdit).toHaveBeenCalledTimes(1)
      expect(props.onCommitClipControlEdit.mock.calls[0][1].velocity).toBeLessThan(1)
    })
  }
})
