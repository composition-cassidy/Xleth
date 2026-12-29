// @vitest-environment jsdom
//
// The clip menu's Pan, through the real TimelineView, canvas and Select tool:
// a whole selection is panned in one undo group. jsdom lays nothing out, so the
// canvas sits at 0,0 and is given a size here.
import { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TimelineView from './TimelineView.jsx'
import { ToastProvider } from './Toast.jsx'
import { resetSharedUndoGrouper } from './timeline/undoGroup.js'
import { createInitialPanelStates, usePanelRegistry } from '../windowing/registry/PanelRegistry'
import { ticksToBeats } from '../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const paint = vi.hoisted(() => ({ clips: [], ppb: 0 }))
vi.mock('./timeline/timelineDrawing.js', async (importOriginal) => ({
  ...await importOriginal(),
  drawClips: (view, data) => { paint.ppb = view.ppb; paint.clips = data.clips },
}))

const clip = (id, start, over) => ({
  id, trackId: 5, regionId: 1, positionTicks: start, durationTicks: 1920, regionOffsetTicks: 0, pan: 0, ...over,
})
const CLIPS = [clip(1, 0), clip(2, 3840), clip(3, 7680)]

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

let container, root, calls
const run = (fn) => act(async () => { await fn() })
const fire = (target, type, tick, mods) => target.dispatchEvent(new MouseEvent(type, {
  bubbles: true, cancelable: true, clientX: ticksToBeats(tick) * paint.ppb, clientY: 8, ...mods }))
const canvas = () => container.querySelector('.timeline-canvas-container')
const click = (tick, mods) => run(() => { fire(canvas(), 'mousedown', tick, mods); fire(window, 'mouseup', tick, mods) })
// All three events Windows sends: the release used to clear the selection.
const rightClick = (tick) => run(() => {
  fire(canvas(), 'mousedown', tick, { button: 2 })
  fire(window, 'mouseup', tick, { button: 2 })
  fire(canvas(), 'contextmenu', tick, { button: 2 })
})
const items = () => [...document.querySelectorAll('[role^="menuitem"]')]
const item = (text) => items().find((b) => b.textContent === text)

beforeEach(async () => {
  calls = []
  resetSharedUndoGrouper()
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
  window.xleth = api({
    timeline: {
      getTracks: async () => [{ id: 5, name: 'Audio', type: 'Clip', muted: false, solo: false }],
      getClips: async () => CLIPS,
      setClipParams: async (id, params) => {
        calls.push(['setClipParams', id, params])
        return { ...CLIPS.find((c) => c.id === id), ...params }
      },
    },
    undo: {
      beginGroup: async (label) => { calls.push(['beginGroup', label]); return 1 },
      endGroup: async () => { calls.push(['endGroup']) },
    },
  })
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
  await act(async () => { root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>) })
})
afterEach(async () => {
  await act(async () => { root.unmount() })
  container.remove()
  delete window.xleth
  vi.restoreAllMocks()
})

describe('Pan in the clip menu', () => {
  it('pans every selected clip, and only those, as one undo step', async () => {
    await click(960)
    await click(4800, { ctrlKey: true })
    await rightClick(960)
    await run(() => item('Pan 2 clips').click())
    expect(items().map((b) => b.textContent)).toEqual(
      expect.arrayContaining(['Left 100%', 'Left 50%', 'Centre', 'Right 50%', 'Right 100%']))
    await run(() => item('Left 50%').click())

    expect(calls).toEqual([
      ['beginGroup', 'Pan clips'],
      ['setClipParams', 1, { pan: -0.5 }], ['setClipParams', 2, { pan: -0.5 }],
      ['endGroup'],
    ])
    expect(paint.clips.map((c) => c.pan)).toEqual([-0.5, -0.5, 0])
  })

  it('is not there for one clip: that is the Inspector', async () => {
    await click(960)
    await rightClick(960)
    expect(item('Reverse')).toBeTruthy()
    expect(items().some((b) => /^Pan /.test(b.textContent))).toBe(false)
  })
})
