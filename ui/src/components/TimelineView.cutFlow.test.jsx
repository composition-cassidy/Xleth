// @vitest-environment jsdom
//
// Selecting and cutting in the arrangement, through the real TimelineView, the
// real canvas and Select tool, and real key commands. jsdom lays nothing out, so
// the canvas sits at 0,0 and a client position is a canvas position.
import { act, forwardRef } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TimelineView from './TimelineView.jsx'
import { ToastProvider } from './Toast.jsx'
import { handleKeyEvent } from '../windowing/managers/KeyboardManager'
import { createInitialPanelStates, usePanelRegistry } from '../windowing/registry/PanelRegistry'
import { PPQ } from '../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const canvas = vi.hoisted(() => ({ props: null }))
vi.mock('./timeline/TimelineCanvas.jsx', async (importOriginal) => {
  const { default: Real } = await importOriginal()
  return { default: forwardRef((props, ref) => { canvas.props = props; return <Real {...props} ref={ref} /> }) }
})

const TRACK = { id: 5, name: 'Video', type: 'Clip', muted: false, solo: false }
const clip = (id, start, end) => ({
  id, trackId: 5, regionId: 1, positionTicks: start, durationTicks: end - start, regionOffsetTicks: 0,
})

function fakeEngine(initial) {
  let clips = initial
  let nextId = 100
  const patch = (id, over) => {
    clips = clips.map((c) => (c.id === id ? { ...c, ...over } : c))
    return clips.find((c) => c.id === id)
  }
  return {
    clip: (id) => clips.find((c) => c.id === id),
    ids: () => clips.map((c) => c.id),
    timeline: {
      getTracks: async () => [TRACK],
      getClips: async () => clips,
      removeClipsBatch: vi.fn(async (ids) => { clips = clips.filter((c) => !ids.includes(c.id)); return ids }),
      moveClipsBatch: vi.fn(async (moves) =>
        moves.map((m) => patch(m.clipId, { trackId: m.trackId, positionTicks: m.positionTicks }))),
      spliceClipsAtPlayhead: vi.fn(async (entries) => {
        const pairs = []
        const made = []
        const removedIds = []
        for (const { clipId, splitTick } of entries) {
          const c = clips.find((x) => x.id === clipId)
          const cut = splitTick - c.positionTicks
          const left = { ...c, id: nextId++, durationTicks: cut }
          const right = { ...c, id: nextId++, positionTicks: splitTick, durationTicks: c.durationTicks - cut }
          clips = [...clips.filter((x) => x !== c), left, right]
          pairs.push([left.id, right.id])
          made.push(left, right)
          removedIds.push(c.id)
        }
        return { pairs, clips: made, removedIds }
      }),
    },
    automation: { removeClip: vi.fn(async () => true), removePoint: vi.fn(async () => true) },
  }
}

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

let container, root, engine

async function mount(clips) {
  engine = fakeEngine(clips)
  window.xleth = api({ timeline: engine.timeline, automation: engine.automation })
  await act(async () => { root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>) })
}
const run = (fn) => act(async () => { await fn() })
const key = (k, mods = {}) => run(() => {
  handleKeyEvent(new KeyboardEvent('keydown', { key: k, cancelable: true, ...mods }))
})
const selected = () => [...canvas.props.selectedClipIds]

const ROW_Y = 8
const xOf = (tick) => (tick / PPQ) * canvas.props.pixelsPerBeat
const fire = (target, type, x, mods) => target.dispatchEvent(
  new MouseEvent(type, { bubbles: true, cancelable: true, button: 0, clientX: x, clientY: ROW_Y, ...mods }))
const canvasEl = () => container.querySelector('.timeline-canvas-container')
const click = (tick, mods) => run(() => {
  fire(canvasEl(), 'mousedown', xOf(tick), mods)
  fire(window, 'mouseup', xOf(tick), mods)
})
const drag = (fromTick, toTick) => run(() => {
  fire(canvasEl(), 'mousedown', xOf(fromTick))
  fire(window, 'mousemove', xOf(toTick))
  fire(window, 'mouseup', xOf(toTick))
})

beforeEach(() => {
  HTMLCanvasElement.prototype.getContext = () => new Proxy({}, {
    get: (t, k) => (k in t ? t[k] : k === 'measureText' ? () => ({ width: 1 }) : () => {}),
    set: (t, k, v) => { t[k] = v; return true },
  })
  globalThis.ResizeObserver ??= class { observe() {} unobserve() {} disconnect() {} }
  usePanelRegistry.setState({ panels: createInitialPanelStates() })
  usePanelRegistry.getState().focusPanel('timeline')
  vi.spyOn(console, 'log').mockImplementation(() => {})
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

const TWO = [clip(1, 0, 3840), clip(2, 7680, 11520)]

describe('a plain click replaces the whole selection', () => {
  it('select automation, click a clip, cut: only the clip goes', async () => {
    await mount(TWO)
    await run(() => canvas.props.setSelectedAutomationClipIds(new Set([7])))
    await click(960)
    expect(selected()).toEqual([1])
    expect(canvas.props.selectedAutomationClipIds.size).toBe(0)
    await key('x', { ctrlKey: true })
    expect(engine.ids()).toEqual([2])
    expect(engine.automation.removeClip).not.toHaveBeenCalled()
  })

  it('select an automation point, click a clip, Delete: only the clip goes', async () => {
    await mount(TWO)
    await run(() => canvas.props.setSelectedAutomationPoint({ envelopeId: 3, pointIndex: 0 }))
    await click(960)
    await key('Delete')
    expect(engine.ids()).toEqual([2])
    expect(engine.automation.removePoint).not.toHaveBeenCalled()
  })

  it('dragging an unselected clip and clicking empty space drop the other kinds', async () => {
    await mount(TWO)
    await run(() => canvas.props.setSelectedAutomationClipIds(new Set([7])))
    await drag(8640, 9600)
    expect(selected()).toEqual([2])
    expect(canvas.props.selectedAutomationClipIds.size).toBe(0)
    await run(() => canvas.props.setSelectedAutomationClipIds(new Set([7])))
    await click(5760)
    expect(selected()).toEqual([])
    expect(canvas.props.selectedAutomationClipIds.size).toBe(0)
  })

  it('Ctrl+A still selects every kind, and Ctrl+click keeps what was there', async () => {
    await mount(TWO)
    await run(() => canvas.props.setSelectedAutomationClipIds(new Set([7])))
    await click(960, { ctrlKey: true })
    expect([...canvas.props.selectedAutomationClipIds]).toEqual([7])
    await key('a', { ctrlKey: true })
    expect(selected()).toEqual([1, 2])
    // No automation clip or pattern block exists here: all of that kind is none.
    expect(canvas.props.selectedAutomationClipIds.size).toBe(0)
  })
})
