/**
 * @vitest-environment jsdom
 *
 * The viewport's stage takes the layer's shape (its box, else the canvas), and
 * the video in it is framed by the clip's PanCrop. Read off the canvas calls:
 * where the whole source lands, in stage units (0..1 = the layer).
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it } from 'vitest'
import { timelineEvents } from '../../../timelineEvents.js'
import ZprTimelineCard from './ZprTimelineCard.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

// A 2D context that tracks the transform and keeps the last draw's stage frame and image.
let drawn
function recordingCtx() {
  let m = [1, 0, 0, 1, 0, 0]
  const stack = []
  const mul = ([a, b, c, d, e, f]) => {
    const [A, B, C, D, E, F] = m
    m = [A * a + C * b, B * a + D * b, A * c + C * d, B * c + D * d, A * e + C * f + E, B * e + D * f + F]
  }
  const api = {
    save: () => stack.push(m),
    restore: () => { m = stack.pop() },
    setTransform: (...t) => { m = t },
    transform: (...t) => mul(t),
    translate: (x, y) => mul([1, 0, 0, 1, x, y]),
    scale: (x, y) => mul([x, 0, 0, y, 0, 0]),
    measureText: () => ({ width: 0 }),
    fillRect: (x, y) => { if (x === 0 && y === 0) drawn = {} },
    strokeRect: (x, y, w, h) => { drawn.stage ??= { x: x - 0.5, y: y - 0.5, w: w + 1, h: h + 1 } },
    drawImage: (_img, x, y, w, h) => {
      const at = (px, py) => [m[0] * px + m[2] * py + m[4], m[1] * px + m[3] * py + m[5]]
      drawn.image = [at(x, y), at(x + w, y + h)]
    },
  }
  return new Proxy(api, { get: (t, prop) => t[prop] ?? (() => {}), set: () => true })
}

/** The source's rect in stage units: [left, top, right, bottom]. */
function sourceRect() {
  const { stage, image: [a, b] } = drawn
  return [(a[0] - stage.x) / stage.w, (a[1] - stage.y) / stage.h,
    (b[0] - stage.x) / stage.w, (b[1] - stage.y) / stage.h]
}
const expectSource = (rect) => sourceRect().forEach((v, i) => expect(v).toBeCloseTo(rect[i], 6))
const stageAspect = () => drawn.stage.w / drawn.stage.h

// A quarter of a 16:9 canvas's width, full height: 4:9.
const BOX = { x: 0, y: 0, w: 0.25, h: 1 }

const RealImage = globalThis.Image
let container, root, boxes, lens, source

beforeEach(() => {
  // Only the viewport is recorded; the keyframe lanes' canvas draws into nothing.
  globalThis.HTMLCanvasElement.prototype.getContext = function () {
    if (this.dataset.testid === 'zpr-viewport') return recordingCtx()
    return new Proxy({}, { get: (_t, prop) => (prop === 'measureText' ? () => ({ width: 0 }) : () => ({ addColorStop: () => {} })) })
  }
  drawn = {}
  boxes = { 1: null, 2: BOX }
  lens = undefined
  source = { w: 1280, h: 720 }
  globalThis.Image = class {
    get naturalWidth() { return source.w }
    get naturalHeight() { return source.h }
    set src(_) { queueMicrotask(() => this.onload?.()) }
  }
  window.xleth = {
    timeline: {
      getGridLayout: async () => ({
        canvasWidth: 1920,
        canvasHeight: 1080,
        fullscreenLayers: Object.entries(boxes).map(([id, box]) => ({ trackId: Number(id), box })),
      }),
      getTracks: async () => [{ id: 1 }, { id: 2 }],
      getClipsOnTrack: async () => [{ regionId: 5, positionTicks: 0, durationTicks: 960, lens }],
      getRegions: async () => [{ id: 5, sourceId: 9, startTime: 0, endTime: 1 }],
      getSources: async () => [{ id: 9, hasVideo: true }],
    },
    video: { getFrameAtTime: async () => 'data:image/jpeg;base64,' },
  }
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})

afterEach(() => {
  act(() => root.unmount())
  container.remove()
  globalThis.Image = RealImage
  delete window.xleth
})

const settle = () => act(async () => { await new Promise((r) => setTimeout(r, 200)) })

async function mount(trackId, layout = 'window') {
  await act(async () => {
    root.render(
      <ZprTimelineCard trackId={trackId} layout={layout} zpr={{ enabled: true }}
        onApplyScalar={() => {}} onApplyTracks={() => {}} />)
  })
  await settle() // the source frame resolves after a 120ms debounce
}

const emit = async (name) => {
  await act(async () => { timelineEvents.dispatchEvent(new Event(name)) })
  await settle()
}

describe('ZprTimelineCard viewport framing, boxed layer', () => {
  it('no saved PanCrop is Stretch: the source fills the layer', async () => {
    await mount(2)
    expect(stageAspect()).toBeCloseTo(4 / 9, 6)
    expectSource([0, 0, 1, 1])
  })

  it('Cover fills the height and crops the sides', async () => {
    lens = { base: { fit: 'Cover' }, keys: [] }
    await mount(2)
    expectSource([-1.5, 0, 2.5, 1])
  })

  it('Contain letterboxes, leaving the checkerboard above and below', async () => {
    lens = { base: { fit: 'Contain' }, keys: [] }
    await mount(2)
    expectSource([0, 0.375, 1, 0.625])
  })

  it('follows PanCrop keys and edits made while the panel is open', async () => {
    await mount(2)
    lens = { base: { fit: 'Stretch' }, keys: [{ channel: 'zoom', anchor: 'Origin', pos: 0, value: 2 }] }
    await emit('lens-roam-changed')
    expectSource([-0.5, -0.5, 1.5, 1.5])
  })
})

describe('ZprTimelineCard viewport framing, layer shape', () => {
  it('a whole-canvas layer takes the canvas shape and frames in it', async () => {
    source = { w: 960, h: 720 } // 4:3 in 16:9: Cover crops top and bottom
    lens = { base: { fit: 'Cover' }, keys: [] }
    await mount(1)
    expect(stageAspect()).toBeCloseTo(16 / 9, 6)
    expectSource([0, -1 / 6, 1, 7 / 6])
  })

  it('follows the box while the panel is open, and the selected track', async () => {
    await mount(1)
    boxes[1] = BOX
    await emit('timeline-grid-changed')
    expect(stageAspect()).toBeCloseTo(4 / 9, 6)
    boxes[1] = null
    await emit('timeline-grid-changed')
    expect(stageAspect()).toBeCloseTo(16 / 9, 6)
    await mount(2)
    expect(stageAspect()).toBeCloseTo(4 / 9, 6)
  })

  it('keeps a tall layer inside the device well', async () => {
    await mount(2, 'device')
    expect(document.querySelector('[data-testid="zpr-viewport"]').style.height).toBe('190px')
  })
})
