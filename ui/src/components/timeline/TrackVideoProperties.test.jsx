// @vitest-environment jsdom
//
// The track Inspector's two hold switches and its add / remove from video row.
//
// Hold: the engine holds a gap only when BOTH the track's Hold last frame
// (videoHoldLastFrame) and the layer's own switch (its placement: 'behind' may
// hold, 'front' never does) are on. The layer's switch is therefore a row
// INSIDE the Hold last frame section, which only has a body while the track's
// is on. It edits ONLY `placement`, never zOrder (VIDEO_PREVIEW_AUDIT.txt
// Issue 9: placement no longer controls draw order, only this).
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TrackVideoProperties from './TrackVideoProperties.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LAYOUT = {
  columns: 2, rows: 2, gapScale: 0,
  slots: [],
  fullscreenLayers: [
    { trackId: 3, placement: 'behind', opacity: 1, zOrder: -1 },
    { trackId: 4, placement: 'front',  opacity: 1, zOrder: 5 },
    { trackId: 6, placement: 'behind', opacity: 1, zOrder: 2 },
  ],
}

const TRACKS = [
  { id: 1, name: 'T1', type: 'Clip', videoHoldLastFrame: true },   // not in the video
  { id: 3, name: 'T3', type: 'Clip', videoHoldLastFrame: true },   // layer, may hold
  { id: 4, name: 'T4', type: 'Clip', videoHoldLastFrame: true },   // layer, its own hold off
  { id: 6, name: 'T6', type: 'Clip' },                             // layer, track hold off
]

let container, root, timeline

async function flush() { await act(async () => { await Promise.resolve(); await Promise.resolve() }) }

async function render(trackId) {
  await act(async () => { root.render(<TrackVideoProperties trackId={trackId} />) })
  await flush()
}

const section = (name) => container.querySelector(`section[aria-label="${name}"]`)
// A label-free kit Toggle (button[aria-pressed]) named by its row.
const layerHold = () => container.querySelector('button[aria-pressed][aria-label="Hold on this layer"]')
const button = (re) => [...container.querySelectorAll('button')].find((b) => re.test(b.textContent))

describe('TrackVideoProperties', () => {
  beforeEach(() => {
    window.localStorage?.clear?.()
    container = document.createElement('div'); document.body.appendChild(container)
    root = createRoot(container)
    timeline = {
      getTracks: vi.fn().mockResolvedValue(TRACKS),
      getGridLayout: vi.fn().mockResolvedValue(LAYOUT),
      setFullscreenLayers: vi.fn().mockResolvedValue(true),
      setTrackRoam: vi.fn().mockResolvedValue({ changed: true }),
    }
    window.xleth = { timeline }
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); vi.restoreAllMocks(); delete window.xleth })

  describe('the layer hold switch lives inside Hold last frame', () => {
    it('is not offered while the track\'s Hold last frame is off, and never in the Layer section', async () => {
      await render(6)
      expect(layerHold()).toBeNull()
      expect(section('Layer').textContent).not.toMatch(/hold/i)
      expect(container.querySelector('[aria-label="Hold last frame between notes"]')).toBeNull()
    })

    it('with the track\'s hold on, it is a row of that section, checked when the layer may hold', async () => {
      await render(3)
      const toggle = layerHold()
      expect(section('Hold last frame').contains(toggle)).toBe(true)
      expect(toggle.getAttribute('aria-pressed')).toBe('true')
      expect(toggle.getAttribute('data-hint')).toMatch(/Needs Hold last frame on/)
      expect(section('Hold last frame').textContent).not.toMatch(/goes blank/)
    })

    it('says in words that nothing is held when the layer\'s own switch is off', async () => {
      await render(4)
      expect(layerHold().getAttribute('aria-pressed')).toBe('false')
      expect(section('Hold last frame').textContent).toMatch(/Off: this layer goes blank in gaps/)
    })

    it('a track that is not in the video has no layer switch, and says there is nothing to hold', async () => {
      await render(1)
      expect(layerHold()).toBeNull()
      expect(section('Hold last frame').textContent).toMatch(/not in the video, so there is nothing to hold/)
    })

    it('unchecking commits placement=front via setFullscreenLayers, zOrder untouched', async () => {
      await render(3)
      await act(async () => { layerHold().click() })
      await flush()
      const layers = timeline.setFullscreenLayers.mock.calls.at(-1)[0]
      expect(layers.find(l => l.trackId === 3)).toMatchObject({ placement: 'front', zOrder: -1 })
    })
  })

  describe('add to / remove from the video', () => {
    it('a track that is not in the video says so and offers Add to video, which adds a full-canvas layer on top', async () => {
      await render(1)
      expect(container.textContent).toMatch(/Clip track · Not in the video/)
      const add = button(/^Add to video$/)
      expect(add.getAttribute('data-hint')).toMatch(/on top of the others, filling the whole canvas/)
      await act(async () => { add.click() })
      await flush()
      const layers = timeline.setFullscreenLayers.mock.calls.at(-1)[0]
      expect(layers.map(l => l.trackId)).toEqual([3, 4, 6, 1])
      expect(layers.at(-1)).toMatchObject({ zOrder: 6, box: { x: 0, y: 0, w: 1, h: 1 } })
    })

    it('a layer offers Remove from video, which drops only that layer', async () => {
      await render(3)
      expect(button(/^Add to video$/)).toBeUndefined()
      await act(async () => { button(/^Remove from video$/).click() })
      await flush()
      expect(timeline.setFullscreenLayers.mock.calls.at(-1)[0].map(l => l.trackId)).toEqual([4, 6])
    })
  })
})
