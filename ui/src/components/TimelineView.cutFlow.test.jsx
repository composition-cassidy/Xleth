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
import { beatsToTicks, ticksToBeats } from '../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const canvas = vi.hoisted(() => ({ props: null }))
const transport = vi.hoisted(() => ({ listeners: new Set() }))
vi.mock('../transportStore.js', async (importOriginal) => ({
  ...await importOriginal(),
  subscribe: (fn) => { transport.listeners.add(fn); return () => transport.listeners.delete(fn) },
}))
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
      resizeClip: vi.fn(async (id, durationTicks) => patch(id, { durationTicks })),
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
    transport: { seek: vi.fn(async () => true) },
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
  window.xleth = api({ timeline: engine.timeline, automation: engine.automation, transport: engine.transport })
  await act(async () => { root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>) })
}
const run = (fn) => act(async () => { await fn() })
const key = (k, mods = {}) => run(() => {
  handleKeyEvent(new KeyboardEvent('keydown', { key: k, cancelable: true, ...mods }))
})
const selected = () => [...canvas.props.selectedClipIds]

const ROW_Y = 8
const xOf = (tick) => ticksToBeats(tick) * canvas.props.pixelsPerBeat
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

const lastSeek = () => engine.transport.seek.mock.calls.at(-1)?.[0]
const setPlaying = (isPlaying) => run(() => {
  for (const fn of transport.listeners) fn({ isPlaying, bpm: 140, positionMs: 0, rawPositionBeats: 0 })
})

describe('click, S, drag', () => {
  it('a plain click moves the playhead there, snapped; Alt is free; Ctrl+click does not', async () => {
    await mount(TWO)
    await click(beatsToTicks(1.1))
    expect(lastSeek()).toBeCloseTo(1, 5)
    await click(beatsToTicks(1.1), { altKey: true })
    expect(lastSeek()).toBeCloseTo(1.1, 2)
    engine.transport.seek.mockClear()
    await click(8640, { ctrlKey: true })
    await click(8640, { shiftKey: true })
    expect(engine.transport.seek).not.toHaveBeenCalled()
  })

  it('a click whose grid line is outside the clip keeps the exact spot', async () => {
    await mount([clip(1, 100, 900)])
    // 1/16 is 240 ticks: tick 130 would snap to 240 (inside), tick 110 to 0 (outside).
    await click(110)
    expect(beatsToTicks(lastSeek())).toBeCloseTo(110, 0)
  })

  it('a ruler seek catches the focused track\'s clip edges, and rounds to the grid elsewhere', async () => {
    await mount([clip(1, 1000, 3840)])
    const ruler = container.querySelector('.timeline-ruler-container')
    const seek = (tick) => run(() => {
      fire(ruler, 'mousedown', xOf(tick))
      fire(window, 'mouseup', xOf(tick))
    })
    await click(5760)                     // focuses the track
    await seek(1060)
    expect(beatsToTicks(lastSeek())).toBe(1000)
    await seek(5700)
    expect(beatsToTicks(lastSeek())).toBe(5760)
  })

  it('does not seek while playing', async () => {
    await mount(TWO)
    await setPlaying(true)
    engine.transport.seek.mockClear()
    await click(960)
    expect(selected()).toEqual([1])
    expect(engine.transport.seek).not.toHaveBeenCalled()
  })

  it('after S only the right half is selected, and dragging it moves only that half', async () => {
    await mount(TWO)
    await click(1920)
    await key('s')
    const [right] = selected()
    expect(selected()).toHaveLength(1)
    expect(engine.clip(right)).toMatchObject({ positionTicks: 1920, durationTicks: 1920 })
    const left = engine.ids().find((id) => id !== right && id !== 2)
    await drag(2880, 3840)
    expect(engine.clip(right).positionTicks).toBe(2880)
    expect(engine.clip(left).positionTicks).toBe(0)
    expect(engine.clip(2).positionTicks).toBe(7680)
  })

  it('S with nothing selected cuts the clip under the playhead on the focused track', async () => {
    await mount(TWO)
    await click(1920)
    await run(() => canvas.props.setSelectedClipIds(new Set()))
    await key('s')
    expect(engine.ids()).toHaveLength(3)
  })

  it('the edge of an unselected clip trims it', async () => {
    await mount(TWO)
    await drag(11520 - 40, 9600)
    expect(engine.timeline.resizeClip).toHaveBeenCalledWith(2, 1920)
  })
})
