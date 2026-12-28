// @vitest-environment jsdom
//
// Ported from the deleted components/grid/GridSettingsPanel.conversion.test.jsx.
//
// Regression: canvas aspect/resolution/FPS changes and grid resize must never
// silently lose user-authored grid placements or fullscreen layers.
//
// Canvas (aspect/resolution/FPS) lives in VideoCanvasSettingsPopover; grid size
// lives in the Preview's Edit Grid row (see grid/GridEditToolbar.test.jsx for the
// grid-shrink regressions). The
// layer-preservation logic (confirmGridResize keeps out-of-bounds placements;
// persistCanvas re-reads the engine layout as its base) moved verbatim, so the
// same regression assertions apply.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import VideoCanvasSettingsPopover from './VideoCanvasSettingsPopover.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

// Mirrors a real project: boxed layers over a whole-canvas one. trackId 346
// touches the right edge — the exact placement that used to vanish.
const REAL_LAYOUT = {
  columns: 3, rows: 3, previewFps: 30, gapScale: 0,
  canvasWidth: 1024, canvasHeight: 768, canvasAspectRatio: '4:3',
  fullscreenLayers: [
    { trackId: 700, placement: 'behind', opacity: 1 },
    { trackId: 106, placement: 'behind', opacity: 1, zOrder: 0, box: { x: 1 / 3, y: 1 / 3, w: 1 / 3, h: 1 / 3 } },
    { trackId: 195, placement: 'behind', opacity: 1, zOrder: 1, box: { x: 0, y: 1 / 3, w: 1 / 3, h: 1 / 3 } },
    { trackId: 346, placement: 'behind', opacity: 1, zOrder: 2, box: { x: 2 / 3, y: 1 / 3, w: 1 / 3, h: 1 / 3 } },
    { trackId: 668, placement: 'behind', opacity: 1, zOrder: 3, box: { x: 1 / 6, y: 1 / 6, w: 1 / 6, h: 1 / 6 } },
    { trackId: 972, placement: 'behind', opacity: 1, zOrder: 4, box: { x: 0.5, y: 1 / 6, w: 1 / 6, h: 1 / 6 } },
  ],
}

const SIXTEEN_NINE = {
  columns: 3, rows: 3, previewFps: 30, gapScale: 0,
  canvasWidth: 1920, canvasHeight: 1080, canvasAspectRatio: '16:9',
  fullscreenLayers: [
    { trackId: 700, placement: 'behind', opacity: 0.7 },
    { trackId: 10, placement: 'behind', opacity: 1, zOrder: 0, box: { x: 0, y: 0, w: 1 / 3, h: 1 / 3 } },
    { trackId: 11, placement: 'behind', opacity: 1, zOrder: 1, box: { x: 2 / 3, y: 1 / 3, w: 1 / 3, h: 1 / 3 } },
  ],
}

const trackList = (layout) => [
  ...(layout.fullscreenLayers ?? []).map(l => ({ id: l.trackId, name: 'T' + l.trackId })),
]

let container, root, setGridLayout, setFullscreenLayers, setPreviewFps, getGridLayout, getTracks

async function flush() { await act(async () => { await Promise.resolve() }) }

// VideoCanvasSettingsPopover hosts aspect/resolution/FPS. persistCanvas re-reads
// getGridLayout() as its base — the engine layout, not the React prop.
async function renderPopover(propLayout, engineLayout = propLayout) {
  getGridLayout.mockResolvedValue(engineLayout)
  const setLayout = vi.fn()
  await act(async () => {
    root.render(
      <VideoCanvasSettingsPopover
        layout={propLayout}
        setLayout={setLayout}
        onClose={() => {}}
        triggerRef={{ current: null }}
      />
    )
  })
  await flush()
}

async function changeSelect(trigger, value) {
  await act(async () => { trigger.click() })
  await flush()
  const option = Array.from(document.querySelectorAll('[data-value]'))
    .find(el => el.dataset.value === String(value))
  if (!option) throw new Error(`XlethSelect option with data-value="${value}" not found`)
  await act(async () => { option.click() })
  await flush()
}

async function changeInput(input, value) {
  const setter = Object.getOwnPropertyDescriptor(window.HTMLInputElement.prototype, 'value').set
  await act(async () => { setter.call(input, String(value)); input.dispatchEvent(new Event('input', { bubbles: true })) })
  await flush()
}

const lastGridLayout = () => setGridLayout.mock.calls.at(-1)?.[0]
const boxed = (layout) => (layout?.fullscreenLayers ?? []).filter(l => l.box)
const ids = (layers) => layers.map(l => l.trackId).sort((a, b) => a - b)
const canvasSelects = () => Array.from(container.querySelectorAll('.gsp-canvas-select'))

describe('Video tab — canvas conversion never loses placements', () => {
  beforeEach(() => {
    container = document.createElement('div'); document.body.appendChild(container)
    root = createRoot(container)
    setGridLayout = vi.fn().mockResolvedValue(true)
    setFullscreenLayers = vi.fn().mockResolvedValue(true)
    setPreviewFps = vi.fn().mockResolvedValue(true)
    getGridLayout = vi.fn()
    getTracks = vi.fn().mockResolvedValue([])
    window.xleth = { timeline: { setGridLayout, setFullscreenLayers, setPreviewFps, getGridLayout, getTracks } }
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); vi.restoreAllMocks() })

  // ── The reported regression ────────────────────────────────────────────────
  it('aspect 16:9 -> 9:16 preserves every layer (count, IDs, geometry)', async () => {
    await renderPopover(SIXTEEN_NINE)
    await changeSelect(canvasSelects()[0], '9:16')

    const p = lastGridLayout()
    expect(p.canvasAspectRatio).toBe('9:16')
    expect(boxed(p)).toHaveLength(2)
    expect(ids(boxed(p))).toEqual([10, 11])
    // Geometry (fine-grid coords) is canvas-independent: identical before/after.
    expect(boxed(p)).toEqual(boxed(SIXTEEN_NINE))
    expect(p.fullscreenLayers).toEqual(SIXTEEN_NINE.fullscreenLayers)
  })

  it('aspect 4:3 -> 9:16 on the real-project layout keeps all 5 boxed layers + media refs (trackIds)', async () => {
    await renderPopover(REAL_LAYOUT)
    await changeSelect(canvasSelects()[0], '9:16')

    const p = lastGridLayout()
    expect(boxed(p)).toHaveLength(5)
    expect(ids(boxed(p))).toEqual([106, 195, 346, 668, 972])
    expect(p.fullscreenLayers).toHaveLength(6)
    expect(p.columns).toBe(3)
    expect(p.rows).toBe(3)
  })

  // ── Partial / stale React state can't clobber engine truth ──────────────────
  it('canvas change uses the engine layout as base — layers survive even if the React layout prop is partial', async () => {
    // The React prop arrives WITHOUT layers (simulating a stale/partial
    // render), but the engine still holds the real placements.
    const partial = { columns: 3, rows: 3, previewFps: 30, gapScale: 0,
      canvasWidth: 1024, canvasHeight: 768, canvasAspectRatio: '4:3' }
    await renderPopover(partial, REAL_LAYOUT)
    await changeSelect(canvasSelects()[0], '16:9')

    const p = lastGridLayout()
    expect(p.canvasAspectRatio).toBe('16:9')
    expect(boxed(p)).toHaveLength(5)            // from the engine, not the partial prop
    expect(p.fullscreenLayers).toHaveLength(6)
  })

  // ── Resolution-only (same aspect) is non-geometric ──────────────────────────
  it('resolution-only change (same aspect) leaves layer geometry untouched', async () => {
    await renderPopover(REAL_LAYOUT)
    await changeSelect(canvasSelects()[1], '2048x1536') // 4:3 -> 4:3, just bigger

    const p = lastGridLayout()
    expect(p.canvasWidth).toBe(2048)
    expect(p.canvasHeight).toBe(1536)
    expect(p.canvasAspectRatio).toBe('4:3')
    expect(boxed(p)).toEqual(boxed(REAL_LAYOUT)) // geometry identical
  })

  // ── FPS is timing-only ──────────────────────────────────────────────────────
  it('FPS change never touches geometry (no setGridLayout, only setPreviewFps)', async () => {
    await renderPopover(REAL_LAYOUT)
    await changeSelect(canvasSelects()[2], '60')

    expect(setPreviewFps).toHaveBeenCalledWith(60)
    expect(setGridLayout).not.toHaveBeenCalled()
  })
})
