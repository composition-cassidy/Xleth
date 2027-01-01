/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { timelineEvents } from '../../../timelineEvents.js'
import { useRoamDraftStore } from '../../../lensRoam/useLensRoam.js'
import LensPanel from '../LensPanel.jsx'
import RoamPanel from '../RoamPanel.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LENS = { fit: 'Cover', centerX: 0.5, centerY: 0.5, zoom: 1, rotationDeg: 0, flip: 'FollowTrack' }
const ROAM = { offsetX: 0, offsetY: 0, scale: 1, rotationDeg: 0, bounds: 'Clip', layer: 'GridOrder' }
const LAYOUT = {
  columns: 3, rows: 3, canvasWidth: 1920, canvasHeight: 1080, gapScale: 0,
  fullscreenLayers: [{ trackId: 7, placement: 'behind', opacity: 1, zOrder: 0, box: { x: 0, y: 0, w: 1, h: 1 } }],
}

let container
let root
let timeline
let store // the engine's current values, so a refetch after undo sees them

// The hooks chain several awaits (engine fetch, then geometry); let them all settle.
const flush = async () => {
  for (let i = 0; i < 4; i++) await act(async () => { await new Promise((r) => setTimeout(r, 0)) })
}

beforeEach(() => {
  vi.spyOn(console, 'log').mockImplementation(() => {})
  vi.spyOn(console, 'warn').mockImplementation(() => {})
  vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockReturnValue(null)   // jsdom has no 2D context; the draw effects bail on null
  store = { lens: { ...LENS }, roam: { ...ROAM } }
  timeline = {
    getLensRoam: vi.fn(async () => ({
      clips: [{ clipId: 5, lens: store.lens }],
      sources: [{ trackId: 7, regionId: 3, explicit: false, lens: store.lens }],
      tracks: [{ trackId: 7, roam: store.roam }],
      missing: { clipIds: [], sources: [], trackIds: [] },
    })),
    setClipLens: vi.fn(async (clipId, p) => { store.lens = { ...store.lens, ...p }; return { clipId, changed: true, lens: store.lens } }),
    resetClipLens: vi.fn(async (clipId) => { store.lens = { ...LENS, fit: store.lens.fit }; return { clipId, changed: true, lens: store.lens } }),
    setTrackLens: vi.fn(async (trackId, regionId, p) => { store.lens = { ...store.lens, ...p }; return { trackId, regionId, changed: true, explicit: true, lens: store.lens } }),
    resetTrackLens: vi.fn(),
    setTrackRoam: vi.fn(async (trackId, p) => { store.roam = { ...store.roam, ...p }; return { trackId, changed: true, roam: store.roam } }),
    resetTrackRoam: vi.fn(async (trackId) => { store.roam = { ...ROAM }; return { trackId, changed: true, roam: store.roam } }),
    getGridLayout: vi.fn(async () => LAYOUT),
    getTracks: vi.fn(async () => [{ id: 7, name: 'Chorus', gapScaleOverride: -1 }]),
  }
  window.xleth = { timeline, video: { getFrameAtTime: vi.fn(async () => null) } }
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
  useRoamDraftStore.getState().clearDraft()
})

afterEach(() => {
  act(() => root.unmount())
  container.remove()
  delete window.xleth
  vi.restoreAllMocks()
})

const hintOf = (el) => el.closest('[data-hint], [aria-label]')?.getAttribute('data-hint')
const byLabel = (label) => container.querySelector(`[aria-label="${label}"]`)

describe('LensPanel', () => {
  const mount = async (target = { kind: 'clip', clipId: 5 }, name = 'Take 1') => {
    await act(async () => { root.render(<LensPanel target={target} cellTrackId={7} name={name} frameRef={null} />) })
    await flush()
  }

  it('Opacity reads Follows until it is set, and Ctrl+click goes back to following', async () => {
    await mount()
    const box = () => container.querySelector('[role="slider"][aria-label="Opacity"]')
    expect(box().textContent).toContain('Follows')
    act(() => { box().dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true })) })
    await flush()
    const [, patch] = timeline.setClipLens.mock.calls.at(-1)
    expect(patch.opacity).toBeLessThan(1)
    expect(box().textContent).not.toContain('Follows')
    const ev = new MouseEvent('pointerdown', { bubbles: true, cancelable: true, button: 0, ctrlKey: true })
    Object.defineProperty(ev, 'pointerId', { value: 1 })
    act(() => { box().dispatchEvent(ev) })
    await flush()
    expect(timeline.setClipLens).toHaveBeenLastCalledWith(5, { opacity: null })
    expect(box().textContent).toContain('Follows')
  })

  it('asks the engine for the target', async () => {
    await mount({ kind: 'source', trackId: 7, regionId: 3 }, 'Chorus')
    expect(timeline.getLensRoam).toHaveBeenCalledWith({ sources: [{ trackId: 7, regionId: 3 }] })
  })

  it('has every control the spec lists, each with hint text for the info bar', async () => {
    await mount()
    for (const name of ['Zoom', 'Center X', 'Center Y', 'Rotate', 'PanCrop fit', 'PanCrop flip']) {
      const el = byLabel(name)
      expect(el, name).not.toBeNull()
      expect(hintOf(el), `${name} hint`).toBeTruthy()
    }
    expect(container.querySelector('[data-testid="lens-frame-canvas"]').getAttribute('data-hint')).toBeTruthy()
    expect([...container.querySelectorAll('button')].some((b) => b.textContent === 'Reset')).toBe(true)
    // A clip has one scope, and its keyframes are folded until asked for.
    expect(byLabel('PanCrop scope')).toBeNull()
    expect(container.querySelector('[data-testid="lens-keyframes"]')).toBeNull()
  })

  it('a Fit change is one setClipLens with only that field', async () => {
    await mount()
    const contain = [...container.querySelectorAll('[role="radio"]')].find((r) => r.textContent === 'Contain')
    await act(async () => { contain.click() })
    await flush()
    expect(timeline.setClipLens).toHaveBeenCalledTimes(1)
    expect(timeline.setClipLens).toHaveBeenCalledWith(5, { fit: 'Contain' })
  })

  it('a source target writes through setTrackLens with the {trackId, regionId} key', async () => {
    await mount({ kind: 'source', trackId: 7, regionId: 3 })
    const contain = [...container.querySelectorAll('[role="radio"]')].find((r) => r.textContent === 'Stretch')
    await act(async () => { contain.click() })
    await flush()
    expect(timeline.setTrackLens).toHaveBeenCalledWith(7, 3, { fit: 'Stretch' })
  })

  it('Reset is disabled while the framing is neutral and calls resetClipLens otherwise', async () => {
    await mount()
    const reset = () => [...container.querySelectorAll('button')].find((b) => b.textContent === 'Reset')
    expect(reset().disabled).toBe(true)
    store.lens = { ...store.lens, zoom: 2 }
    await act(async () => { timelineEvents.dispatchEvent(new Event('timeline-track-layout-changed')) })
    await flush()
    expect(reset().disabled).toBe(false)
    await act(async () => { reset().click() })
    await flush()
    expect(timeline.resetClipLens).toHaveBeenCalledWith(5)
  })

  it('follows an undo: the keyboard path refreshes through the arrangement events', async () => {
    await mount()
    store.lens = { ...store.lens, zoom: 2.5 }                       // the engine undid or redid something
    await act(async () => { timelineEvents.dispatchEvent(new Event('timeline-track-layout-changed')) })
    await flush()
    expect(byLabel('Zoom').getAttribute('aria-valuetext')).toContain('2.50')
  })

  it('never sends anything while a value is only previewed', async () => {
    await mount()
    expect(timeline.setClipLens).not.toHaveBeenCalled()
  })
})

describe('RoamPanel', () => {
  const mount = async () => {
    await act(async () => { root.render(<RoamPanel trackId={7} context="Chorus · moves this cell on the picture" />) })
    await flush()
  }

  it('has Units, Position X/Y, Width, Height, Rotate, Opacity, Bounds, Layer and Reset, each with a hint', async () => {
    await mount()
    for (const name of ['Track Motion units', 'Position X', 'Position Y', 'Width', 'Height', 'Lock aspect', 'Rotate', 'Opacity', 'Track Motion bounds', 'Track Motion layer']) {
      const el = byLabel(name)
      expect(el, name).not.toBeNull()
      expect(hintOf(el), `${name} hint`).toBeTruthy()
    }
    const back = [...container.querySelectorAll('button')].find((b) => b.textContent === 'Reset')
    expect(back).toBeTruthy()
    expect(back.getAttribute('data-hint')).toBeTruthy()
  })

  it('shows where the layer is on the canvas, in percent or pixels, and stores the same offset either way', async () => {
    await mount()
    store.roam = { ...ROAM, offsetX: 0.5 }
    await act(async () => { timelineEvents.dispatchEvent(new Event('timeline-grid-changed')) })
    await flush()
    // The layer rests on the whole canvas, so half a canvas right of rest is 50 % right of the middle.
    expect(byLabel('Position X').getAttribute('aria-valuetext')).toContain('50.0')
    expect(byLabel('Width').getAttribute('aria-valuetext')).toContain('100.0')
    const px = [...container.querySelectorAll('[role="radio"]')].find((r) => r.textContent === 'Pixels')
    await act(async () => { px.click() })
    await flush()
    // Half of a 1920 canvas = 960 px, display only.
    expect(byLabel('Position X').getAttribute('aria-valuetext')).toContain('960')
    expect(byLabel('Height').getAttribute('aria-valuetext')).toContain('1080')
    expect(timeline.setTrackRoam).not.toHaveBeenCalled()
  })

  it('Layer only applies when Bounds is Float', async () => {
    await mount()
    expect(byLabel('Track Motion layer').disabled).toBe(true)
    const float = [...container.querySelectorAll('[role="radio"]')].find((r) => r.textContent === 'Float')
    await act(async () => { float.click() })
    await flush()
    expect(timeline.setTrackRoam).toHaveBeenCalledWith(7, { bounds: 'Float' })
    expect(byLabel('Track Motion layer').disabled).toBe(false)
  })

  it('Reset is one setTrackRoam back to rest that keeps Bounds, enabled only once the layer has moved', async () => {
    await mount()
    const back = () => [...container.querySelectorAll('button')].find((b) => b.textContent === 'Reset')
    expect(back().disabled).toBe(true)
    store.roam = { ...ROAM, offsetX: 1, scale: 1.5 }
    await act(async () => { timelineEvents.dispatchEvent(new Event('timeline-grid-changed')) })
    await flush()
    await act(async () => { back().click() })
    await flush()
    expect(timeline.resetTrackRoam).not.toHaveBeenCalled()
    expect(timeline.setTrackRoam).toHaveBeenCalledTimes(1)
    const [, patch] = timeline.setTrackRoam.mock.calls[0]
    expect(patch).toMatchObject({ offsetX: 0, scale: 1, opacity: 1 })
    expect(patch).not.toHaveProperty('bounds')
  })

  it('a draft from the viewer overlay shows in the inspector without touching the engine', async () => {
    window.localStorage?.removeItem('xleth.roam.units')
    await mount()
    await act(async () => { useRoamDraftStore.getState().setDraft(7, { scale: 2 }) })
    expect(byLabel('Width').getAttribute('aria-valuetext')).toContain('200.0')
    expect(timeline.setTrackRoam).not.toHaveBeenCalled()
  })
})
