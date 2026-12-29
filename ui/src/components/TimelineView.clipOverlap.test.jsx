// @vitest-environment jsdom
//
// The edit rules of overlapping clips, through the real TimelineView handlers
// and the real undo grouping, against a small in-memory engine. The canvas is
// replaced so a gesture can be handed over without pixels.
import { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TimelineView from './TimelineView.jsx'
import { ToastProvider } from './Toast.jsx'
import { runEditorCommand } from '../windowing/managers/EditorCommandRegistry'
import { handleKeyEvent } from '../windowing/managers/KeyboardManager'
import { createInitialPanelStates, usePanelRegistry } from '../windowing/registry/PanelRegistry'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const canvas = vi.hoisted(() => ({ props: null }))
vi.mock('./timeline/TimelineCanvas.jsx', () => ({
  default: (props) => { canvas.props = props; return null },
}))

const TRACK = { id: 5, name: 'Video', type: 'Clip', muted: false, solo: false }
const clip = (id, start, end) => ({
  id, trackId: 5, regionId: 1, positionTicks: start, durationTicks: end - start, regionOffsetTicks: 0,
})

/** Clips + an undo history that groups like the engine's UndoManager. */
function fakeEngine(initial) {
  let clips = initial
  let nextId = 100
  let group = null
  const history = []
  const edit = (fn) => async (...args) => {
    const before = clips
    const reply = fn(...args)
    if (group) group.before ??= before
    else history.push(before)
    return reply
  }
  const patch = (id, over) => {
    clips = clips.map((c) => (c.id === id ? { ...c, ...over } : c))
    return clips.find((c) => c.id === id)
  }
  return {
    history,
    spans: () => clips.map((c) => [c.positionTicks, c.positionTicks + c.durationTicks]).sort((a, b) => a[0] - b[0]),
    ids: () => clips.map((c) => c.id),
    timeline: {
      getTracks: async () => [TRACK],
      getClips: async () => clips,
      moveClipsBatch: edit((moves) => moves.map((m) => patch(m.clipId, { trackId: m.trackId, positionTicks: m.positionTicks }))),
      removeClipsBatch: edit((ids) => { clips = clips.filter((c) => !ids.includes(c.id)); return ids }),
      pasteClipsBatch: edit(({ removeClipIds, clips: added }) => {
        const made = added.map((c) => ({ ...c, id: nextId++ }))
        clips = [...clips.filter((c) => !removeClipIds.includes(c.id)), ...made]
        return { clips: made, removedIds: removeClipIds, newIds: made.map((c) => c.id) }
      }),
      resizeClip: edit((id, durationTicks) => patch(id, { durationTicks })),
      resizeClipLeft: edit((id, positionTicks, durationTicks, regionOffsetTicks) =>
        patch(id, { positionTicks, durationTicks, regionOffsetTicks })),
      spliceClipsAtPlayhead: edit(([{ clipId, splitTick }]) => {
        const c = clips.find((x) => x.id === clipId)
        const cut = splitTick - c.positionTicks
        const left = { ...c, id: nextId++, durationTicks: cut }
        const right = {
          ...c, id: nextId++, positionTicks: splitTick,
          durationTicks: c.durationTicks - cut, regionOffsetTicks: c.regionOffsetTicks + cut,
        }
        clips = [...clips.filter((x) => x !== c), left, right]
        return { pairs: [[left.id, right.id]], clips: [left, right], removedIds: [c.id] }
      }),
    },
    undo: {
      beginGroup: async () => { group = { before: null }; return 1 },
      endGroup: async () => { if (group?.before) history.push(group.before); group = null },
      undo: async () => { if (!history.length) return false; clips = history.pop(); return true },
    },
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
  window.xleth = api({ timeline: engine.timeline, undo: engine.undo })
  await act(async () => { root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>) })
}
const gesture = (fn) => act(async () => { await fn(canvas.props) })
const key = (k) => act(async () => { handleKeyEvent(new KeyboardEvent('keydown', { key: k, ctrlKey: true, cancelable: true })) })
const undoOnce = () => act(async () => { await runEditorCommand('undo', 'timeline') })

beforeEach(() => {
  HTMLCanvasElement.prototype.getContext = () => new Proxy({}, {
    get: (t, k) => (k in t ? t[k] : k === 'measureText' ? () => ({ width: 1 }) : () => {}),
    set: (t, k, v) => { t[k] = v; return true },
  })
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

const BUTTED = [clip(1, 0, 960), clip(2, 960, 1920), clip(3, 1920, 2880)]

describe('clips that overlap after an edit', () => {
  it('three butted clips, the last two dragged left by 20 ticks: all survive, one undo restores', async () => {
    await mount(BUTTED)
    await gesture((c) => c.onMoveClips([
      { clipId: 2, trackId: 5, positionTicks: 940 },
      { clipId: 3, trackId: 5, positionTicks: 1900 },
    ]))
    expect(engine.ids()).toEqual([1, 2, 3])
    expect(engine.spans()).toEqual([[0, 960], [940, 1900], [1900, 2860]])
    expect(canvas.props.clips.map((c) => c.id)).toEqual([1, 2, 3])
    expect(engine.history).toHaveLength(1)

    await undoOnce()
    expect(engine.spans()).toEqual([[0, 960], [960, 1920], [1920, 2880]])
    expect(canvas.props.clips.map((c) => c.positionTicks)).toEqual([0, 960, 1920])
  })

  it('a clip moved into a longer one cuts it, in one undo entry', async () => {
    await mount([clip(1, 0, 4000), clip(2, 5000, 6000)])
    await gesture((c) => c.onMoveClips([{ clipId: 2, trackId: 5, positionTicks: 1000 }]))
    expect(engine.spans()).toEqual([[0, 1000], [1000, 2000], [2000, 4000]])
    expect(canvas.props.clips).toHaveLength(3)
    expect(engine.history).toHaveLength(1)
    await undoOnce()
    expect(engine.spans()).toEqual([[0, 4000], [5000, 6000]])
  })

  it('a clip moved over a shorter one replaces it', async () => {
    await mount([clip(1, 1000, 1200), clip(2, 5000, 6000)])
    await gesture((c) => c.onMoveClips([{ clipId: 2, trackId: 5, positionTicks: 600 }]))
    expect(engine.ids()).toEqual([2])
    expect(engine.history).toHaveLength(1)
  })

  it('a third clip trims the untouched neighbour', async () => {
    await mount([clip(1, 0, 1000), clip(2, 800, 3000), clip(3, 5000, 5800)])
    await gesture((c) => c.onMoveClips([{ clipId: 3, trackId: 5, positionTicks: 700 }]))
    expect(engine.spans()).toEqual([[0, 800], [700, 1500], [800, 3000]])
    expect(engine.history).toHaveLength(1)
  })

  it('Shift+drag duplicate, the Pencil and a sample drop follow the same rules', async () => {
    await mount([clip(1, 0, 960)])
    await gesture((c) => c.onDuplicateClips([{ clip: clip(1, 0, 960), trackId: 5, positionTicks: 900 }]))
    expect(engine.spans()).toEqual([[0, 960], [900, 1860]])
    await gesture((c) => c.onCreateClip(5, 1, 1800, 960))
    expect(engine.spans()).toEqual([[0, 960], [900, 1860], [1800, 2760]])
    await gesture((c) => c.onCanvasDrop(0, 1, {
      preventDefault() {}, altKey: true, shiftKey: false,
      dataTransfer: { types: [], getData: (t) => (t === 'application/xleth-sample'
        ? JSON.stringify({ regionId: 1, name: 's', startTime: 0, endTime: 0.1, label: 'Kick' }) : '') },
    }))
    // Dropped on the start of the first clip: cut around it.
    expect(engine.spans()).toHaveLength(4)
    expect(engine.spans()[0][0]).toBe(0)
    expect(engine.spans()[1]).toEqual([engine.spans()[0][1], 960])
    expect(engine.history).toHaveLength(3)
  })

  it('Ctrl+D and paste keep what they only partly cover, one undo entry each', async () => {
    await mount([clip(1, 0, 960), clip(2, 1900, 4000)])
    await act(async () => { canvas.props.setSelectedClipIds(new Set([1])) })
    await key('c')
    await key('d')
    expect(engine.spans()).toEqual([[0, 960], [960, 1920], [1900, 4000]])
    expect(engine.history).toHaveLength(1)
    // Ctrl+D left the cursor at 1920, inside the long clip: the paste cuts it.
    // [1900, 1920) is hidden under the copy already there, but it is not lost.
    await key('v')
    expect(engine.spans()).toEqual([[0, 960], [960, 1920], [1900, 1920], [1920, 2880], [2880, 4000]])
    expect(engine.history).toHaveLength(2)
    await undoOnce()
    await undoOnce()
    expect(engine.spans()).toEqual([[0, 960], [1900, 4000]])
  })
})
