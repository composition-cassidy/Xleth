// @vitest-environment jsdom
//
// A clip drag through the real TimelineView, canvas and Select tool: what each
// canvas layer is handed to paint, before and after the release. jsdom lays
// nothing out, so the canvas sits at 0,0 and is given a size here.
import { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TimelineView from './TimelineView.jsx'
import { ToastProvider } from './Toast.jsx'
import { createInitialPanelStates, usePanelRegistry } from '../windowing/registry/PanelRegistry'
import { ticksToBeats } from '../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const paint = vi.hoisted(() => ({ content: vi.fn(), overlay: vi.fn(), ppb: 0 }))
vi.mock('./timeline/timelineDrawing.js', async (importOriginal) => ({
  ...await importOriginal(),
  drawClips: (view, data) => { paint.ppb = view.ppb; paint.content(data.clips) },
  drawLiveClips: (view, data, removed) => paint.overlay(data.clips, removed),
}))

const TRACK = { id: 5, name: 'Video', type: 'Clip', muted: false, solo: false }
const clip = (id, start, end) => ({
  id, trackId: 5, regionId: 1, positionTicks: start, durationTicks: end - start, regionOffsetTicks: 0,
})

// Every other bridge call answers null.
function api(over = null) {
  return new Proxy(async () => null, {
    get: (t, k) => {
      if (k === 'then') return undefined
      if (over && Object.prototype.hasOwnProperty.call(over, k)) {
        return typeof over[k] === 'function' ? over[k] : api(over[k])
      }
      return /^on[A-Z]/.test(String(k)) ? () => () => {} : api()
    },
    apply: async () => null,
  })
}

let container, root, reply
const edits = vi.fn()
// Each edit waits for `reply`, so a test can look at the moment in between.
const edit = (name) => (...args) => {
  edits(name, ...args)
  return new Promise((resolve, reject) => { reply = { resolve, reject } })
}

async function mount(clips, over = {}) {
  window.xleth = api({
    timeline: {
      getTracks: async () => [TRACK],
      getClips: async () => clips,
      moveClipsBatch: edit('move'), resizeClip: edit('resize'), resizeClipLeft: edit('resizeLeft'),
      stretchClip: edit('stretch'), stretchClipLeft: edit('stretchLeft'), pasteClipsBatch: edit('paste'),
      ...over.timeline,
    },
    video: over.video ?? {},
  })
  await act(async () => { root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>) })
}
const run = (fn) => act(async () => { await fn() })
const xOf = (tick) => ticksToBeats(tick) * paint.ppb
const fire = (target, type, x, mods) => target.dispatchEvent(
  new MouseEvent(type, { bubbles: true, cancelable: true, button: 0, clientX: x, clientY: 8, ...mods }))
const down = (tick, mods) => run(() => fire(container.querySelector('.timeline-canvas-container'), 'mousedown', xOf(tick), mods))
// Alt = no snapping: the drags land on the tick they name.
const move = (tick, mods) => run(async () => {
  fire(window, 'mousemove', xOf(tick), { altKey: true, ...mods })
  await new Promise((r) => requestAnimationFrame(r))
})
const up = (tick, mods) => run(() => fire(window, 'mouseup', xOf(tick), { altKey: true, ...mods }))
// jsdom decodes no pictures.
class FakeImage { set src(url) { this.url = url; this.width = 160; this.height = 90; queueMicrotask(() => this.onload()) } }
const last = (layer) => layer.mock.lastCall[0].map((c) => [c.id, c.positionTicks, c.durationTicks])

beforeEach(() => {
  paint.content.mockClear(); paint.overlay.mockClear(); edits.mockClear()
  HTMLCanvasElement.prototype.getContext = () => new Proxy({}, {
    get: (t, k) => (k in t ? t[k] : k === 'measureText' ? () => ({ width: 1 }) : () => {}),
    set: (t, k, v) => { t[k] = v; return true },
  })
  vi.spyOn(HTMLElement.prototype, 'clientWidth', 'get').mockReturnValue(1600)
  vi.spyOn(HTMLElement.prototype, 'clientHeight', 'get').mockReturnValue(400)
  globalThis.ResizeObserver ??= class { observe() {} unobserve() {} disconnect() {} }
  usePanelRegistry.setState({ panels: createInitialPanelStates() })
  usePanelRegistry.getState().focusPanel('timeline')
  vi.spyOn(console, 'log').mockImplementation(() => {})
  vi.spyOn(console, 'error').mockImplementation(() => {})
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})
afterEach(async () => {
  await act(async () => { root.unmount() })
  container.remove()
  delete window.xleth
  vi.restoreAllMocks()
})

const CLIPS = [clip(1, 0, 3840), clip(2, 7680, 11520), clip(3, 11520, 15360)]

describe('dragging a clip', () => {
  it('redraws the content layer when the hidden clips change, not on every move', async () => {
    await mount(CLIPS)
    await down(1920)
    await move(2400)
    expect(last(paint.content)).toEqual([[2, 7680, 3840], [3, 11520, 3840]])
    expect(last(paint.overlay)).toEqual([[1, 480, 3840]])
    paint.content.mockClear()
    for (let t = 2500; t < 5700; t += 100) await move(t)
    expect(paint.content).not.toHaveBeenCalled()

    await move(6720)                                      // reaches 960 ticks into clip 2
    expect(paint.content).toHaveBeenCalledTimes(1)
    expect(last(paint.content)).toEqual([[3, 11520, 3840]])
    expect(last(paint.overlay)).toEqual([[1, 4800, 3840], [2, 7680, 3840]])
    expect(edits).not.toHaveBeenCalled()
  })

  it('Esc puts it back, and releasing the mouse then commits nothing', async () => {
    await mount(CLIPS)
    await down(1920)
    await move(4000)
    const esc = new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true })
    await run(() => document.body.dispatchEvent(esc))
    expect(esc.defaultPrevented).toBe(true)
    expect(last(paint.content)).toHaveLength(3)
    paint.overlay.mockClear()
    await move(4400)
    await up(4400)
    expect(edits).not.toHaveBeenCalled()
    expect(paint.overlay).not.toHaveBeenCalled()
  })

  it('a move stays where it was dropped until the engine answers', async () => {
    await mount(CLIPS)
    await down(1920)
    await move(2920)
    await up(2920)
    expect(edits).toHaveBeenCalledWith('move', [{ clipId: 1, trackId: 5, positionTicks: 1000 }])
    expect(last(paint.overlay)).toEqual([[1, 1000, 3840]])
    expect(last(paint.content)).toHaveLength(2)
    await run(() => reply.resolve([clip(1, 1000, 4840)]))
    expect(last(paint.content)).toEqual([[1, 1000, 3840], [2, 7680, 3840], [3, 11520, 3840]])
  })

  it('a copy is on screen before it exists, and never twice', async () => {
    await mount(CLIPS)
    const shift = { shiftKey: true }
    await down(1920, shift)
    await move(5760, shift)
    await up(5760, shift)
    expect(edits.mock.calls[0][0]).toBe('paste')
    expect(last(paint.overlay)).toEqual([[1, 3840, 3840]])
    expect(last(paint.content)).toHaveLength(3)
    await run(() => reply.resolve({ clips: [clip(9, 3840, 7680)], removedIds: [], newIds: [9] }))
    expect(last(paint.content).map(([id]) => id)).toEqual([1, 9, 2, 3])
    // The held copy was last painted before the content layer first had the real one.
    const { calls, invocationCallOrder } = paint.content.mock
    const firstReal = invocationCallOrder[calls.findIndex(([clips]) => clips.some((c) => c.id === 9))]
    expect(paint.overlay.mock.invocationCallOrder.at(-1)).toBeLessThan(firstReal)
  })

  it.each([
    ['a move', 1920, 2920, {}, 'move'],
    ['a trim', 3830, 2830, {}, 'resize'],
    ['a stretch', 3830, 2830, { shiftKey: true }, 'stretch'],
  ])('%s the engine refuses goes back to what the engine has', async (_what, from, to, mods, call) => {
    await mount(CLIPS)
    if (call !== 'move') { await down(1920); await up(1920) }       // edges need a selected clip
    await down(from, mods)
    await move(to, mods)
    await up(to, mods)
    expect(edits).toHaveBeenCalledTimes(1)
    expect(edits.mock.calls[0][0]).toBe(call)
    expect(last(paint.content)).toHaveLength(2)          // held on the overlay
    paint.overlay.mockClear()
    await run(() => reply.reject(new Error('engine said no')))
    expect(last(paint.content)).toEqual(CLIPS.map((c) => [c.id, c.positionTicks, c.durationTicks]))
    expect(paint.overlay).not.toHaveBeenCalled()
  })
})

describe('the picture beside a trimmed edge', () => {
  const REGION = { id: 1, sourceId: 3, name: 'A', startTime: 2, endTime: 10, slots: [] }
  const SOURCE = { id: 3, filePath: 'a.mp4', fps: 30, hasVideo: true }
  const trim = async ({ region = REGION, source = SOURCE, mods = {} } = {}) => {
    vi.stubGlobal('Image', FakeImage)
    const video = {
      getFrameAtTime: vi.fn(async () => 'data:image/jpeg;base64,x'),
      openSource: vi.fn(async () => ({ success: true })),
    }
    await mount(CLIPS, { video, timeline: { getRegions: async () => [region], getSources: async () => [source] } })
    await down(1920); await up(1920)
    await down(3830, mods)
    await move(2880, mods)
    return video.getFrameAtTime.mock.calls
  }
  afterEach(() => vi.unstubAllGlobals())

  it('is the last frame the trimmed clip plays, asked for without any edit', async () => {
    const [id, time, w, h] = (await trim()).at(-1)
    // Three beats at 140 BPM are 38.57 frames, from frame 60.
    expect([id, Math.floor(time * 30), w, h]).toEqual([3, 98, 160, 90])
    expect(edits).not.toHaveBeenCalled()
  })

  it.each([
    ['a stretch', { mods: { shiftKey: true } }],
    ['a source without video', { source: { ...SOURCE, hasVideo: false } }],
    ['a sample with a replaced picture', { region: { ...REGION, hasSwappedVideo: true } }],
  ])('is not there for %s', async (_what, over) => expect(await trim(over)).toEqual([]))
})
