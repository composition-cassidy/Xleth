// @vitest-environment jsdom
//
// The Preview header's View menu is PREVIEW quality only, and says so beside the
// project's output: the preview's real pixel size next to the output size and
// frame rate, why the preview is reduced (in words), and a one-click way to the
// project output popover and back. (The header at rest is PreviewHeader.test.jsx.)
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import PreviewHeader, { PREVIEW_ONLY_NOTE, fpsHint, previewStatusLines } from './PreviewHeader.jsx'
import { OPEN_PREVIEW_QUALITY_EVENT } from './timeline/VideoCanvasSettingsPopover.jsx'
import { playheadClock } from '../services/PlayheadClock.js'
import { THIN_SPACE } from '../ui-kit'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LAYOUT = {
  columns: 3, rows: 3, slots: [], fullscreenLayers: [],
  previewFps: 60, gapScale: 0,
  canvasWidth: 1920, canvasHeight: 1080, canvasAspectRatio: '16:9',
}

const base = {
  fps: 31,
  mode: 'webgl',
  outputDims: { w: 480, h: 270 },
  resolutionScale: 0.5,
  autoResolution: true,
  onResolutionChange: () => {},
  effectsBypass: false,
  onEffectsToggle: () => {},
  posterMode: true,
  onPosterToggle: () => {},
  railsOpen: false,
  onRailsChange: () => {},
  importing: false,
  onImport: () => {},
}

let container, root, timeline
const flush = async () => { for (let i = 0; i < 4; i++) await act(async () => { await Promise.resolve() }) }
const render = async (props = {}) => {
  await act(async () => { root.render(<PreviewHeader {...base} {...props} />) })
  await flush()
}
const viewButton = () => container.querySelector('button[aria-label="View"]')
const menu = () => document.querySelector('[role="menu"][aria-label="Preview quality"]')
const outputPopover = () => document.querySelector('[role="group"][aria-label="Project output"]')
const item = (re) => [...document.querySelectorAll('[role^="menuitem"]')].find((b) => re.test(b.textContent))
const press = async (el) => {
  await act(async () => { el.dispatchEvent(new MouseEvent('mousedown', { bubbles: true })) })
  await act(async () => { el.click() })
  await flush()
}

describe('Preview header: preview quality vs project output', () => {
  beforeEach(() => {
    container = document.createElement('div'); document.body.appendChild(container)
    root = createRoot(container)
    timeline = {
      getGridLayout: vi.fn(async () => LAYOUT),
      setGridLayout: vi.fn(async () => true),
      setPreviewFps: vi.fn(async () => true),
    }
    window.xleth = { timeline }
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); vi.restoreAllMocks(); delete window.xleth })

  it('the View menu says it is preview only and sets the real preview size beside the project output', async () => {
    await render()
    expect(viewButton().getAttribute('data-hint')).toMatch(/Preview only: it does not change the export/)
    await press(viewButton())
    expect(menu().textContent).toContain(PREVIEW_ONLY_NOTE)
    expect(menu().querySelector('[data-testid="preview-sizes"]').textContent)
      .toBe(`Preview 480×270 · Output 1920×1080 @ 60${THIN_SPACE}fps`)
    expect(menu().textContent).toContain('Preview resolution · 480×270 (auto)')
  })

  it('a reduced preview is explained in words in the same menu, and a full one is not', async () => {
    await render()
    await press(viewButton())
    const status = [...menu().querySelectorAll('[role="status"]')].map((n) => n.textContent)
    expect(status).toEqual([
      'Auto lowered the preview to 50% to keep playback smooth. It steps back up when there is headroom.',
      'Poster frames are on: each layer shows one still per sample, not every frame.',
    ])
    await press(viewButton())                    // closes
    await render({ resolutionScale: 1, outputDims: { w: 960, h: 540 }, posterMode: false })
    await press(viewButton())
    expect(menu().querySelectorAll('[role="status"]').length).toBe(0)
  })

  it('previewStatusLines: manual scale, software renderer and a missing surface each get a sentence', () => {
    const full = { mode: 'webgl', autoResolution: true, resolutionScale: 1, posterMode: false }
    expect(previewStatusLines(full)).toEqual([])
    expect(previewStatusLines({ ...full, autoResolution: false, resolutionScale: 0.25 }))
      .toEqual(['The preview is set to 25%, so the picture is softer here.'])
    expect(previewStatusLines({ ...full, effectsBypass: true })).toEqual(['FX is off: the Preview skips most video effects. The export still renders them.'])
    expect(previewStatusLines({ ...full, mode: 'canvas2d' })[0]).toMatch(/drawn in software/)
    expect(previewStatusLines({ ...full, mode: 'no-shm' })[0]).toMatch(/no picture/)
  })

  it('clicking View while its menu is open closes it instead of reopening it', async () => {
    await render()
    await press(viewButton())
    expect(menu()).toBeTruthy()
    await press(viewButton())
    expect(menu()).toBeNull()
    await press(viewButton())
    expect(menu()).toBeTruthy()
  })

  it('"Output settings…" opens the project output popover under View without changing anything', async () => {
    const onResolutionChange = vi.fn()
    const onPosterToggle = vi.fn()
    await render({ onResolutionChange, onPosterToggle })
    await press(viewButton())
    await act(async () => { item(/^Output settings…$/).click() })
    await flush()
    expect(menu()).toBeNull()
    expect(outputPopover()).toBeTruthy()
    expect(outputPopover().textContent).toMatch(/Saved with the project/)
    expect(onResolutionChange).not.toHaveBeenCalled()
    expect(onPosterToggle).not.toHaveBeenCalled()
    expect(timeline.setGridLayout).not.toHaveBeenCalled()
    expect(timeline.setPreviewFps).not.toHaveBeenCalled()
  })

  it('the popover\'s "Preview quality…" link comes back to the View menu', async () => {
    await render()
    await press(viewButton())
    await act(async () => { item(/^Output settings…$/).click() })
    await flush()
    const link = [...outputPopover().querySelectorAll('button')].find((b) => /^Preview quality…$/.test(b.textContent))
    await act(async () => { link.click() })
    await flush()
    expect(outputPopover()).toBeNull()
    expect(menu()).toBeTruthy()
  })

  it('answers the link from the Layers rail too (the event), by opening the View menu', async () => {
    await render()
    expect(menu()).toBeNull()
    await act(async () => { window.dispatchEvent(new Event(OPEN_PREVIEW_QUALITY_EVENT)) })
    await flush()
    expect(menu()).toBeTruthy()
  })

  it('the FPS readout is the measured preview rate and names the project rate', async () => {
    vi.spyOn(playheadClock, 'isPlaying', 'get').mockReturnValue(true)
    await render()
    const fps = [...container.querySelectorAll('span')].find((s) => s.textContent === '31 FPS')
    expect(fps.getAttribute('data-hint')).toBe(fpsHint(60))
    expect(fpsHint(60)).toMatch(/^Measured preview rate/)
    expect(fpsHint(60)).toMatch(/project frame rate, 60 fps/)
    expect(fpsHint(60)).toMatch(/the export renders every frame/)
    expect(fpsHint(null)).not.toMatch(/project frame rate/)
  })
})
