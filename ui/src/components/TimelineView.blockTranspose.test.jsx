// @vitest-environment jsdom
//
// Pattern block transpose, through the real TimelineView and real key commands: + / - on the
// selection, the block's menu, and every gesture that copies a block (the loop setting too).
import { act, forwardRef } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TimelineView from './TimelineView.jsx'
import { ToastProvider } from './Toast.jsx'
import { handleKeyEvent } from '../windowing/managers/KeyboardManager'
import { createInitialPanelStates, usePanelRegistry } from '../windowing/registry/PanelRegistry'
import useTimelineFocusStore from '../stores/timelineFocusStore.js'
import { resetSharedUndoGrouper } from './timeline/undoGroup.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const canvas = vi.hoisted(() => ({ props: null }))
vi.mock('./timeline/TimelineCanvas.jsx', () => ({
  default: forwardRef((props, _ref) => { canvas.props = props; return null }),
}))

const TRACKS = [
  { id: 5, name: 'Video', type: 'Clip', muted: false, solo: false },
  { id: 6, name: 'Lead', type: 'Pattern', muted: false, solo: false },
]
const PATTERN = { id: 3, name: 'P', regionId: 1, lengthTicks: 3840, notes: [] }
const block = (id, positionTicks, transposeSemis, loopEnabled = false) => ({
  id, trackId: 6, patternId: 3, positionTicks, durationTicks: 3840, offsetTicks: 0, loopEnabled, transposeSemis,
})

// Records history the way the engine does: one entry per command, or per group.
function fakeEngine() {
  let clips = [{ id: 1, trackId: 5, regionId: 1, positionTicks: 0, durationTicks: 3840, regionOffsetTicks: 0, pitchOffset: 0 }]
  let blocks = [block(10, 0, 2, true), block(11, 7680, 0)]
  let nextId = 100
  let group = null
  const history = []
  const record = (what) => { if (group) group.push(what); else history.push([what]) }
  const add = (b) => { const made = { loopEnabled: false, transposeSemis: 0, ...b, id: nextId++ }; blocks = [...blocks, made]; return made }
  const drop = (ids) => { blocks = blocks.filter((b) => !ids.includes(b.id)) }
  return {
    history,
    blocks: () => blocks,
    clip: () => clips[0],
    undo: {
      beginGroup: async () => { group = []; return 1 },
      endGroup: async () => { if (group?.length) history.push(group); group = null; return true },
    },
    timeline: {
      getTracks: async () => TRACKS,
      getClips: async () => clips,
      getPatternBlocks: async () => blocks,
      getAllPatterns: async () => [PATTERN],
      addPattern: async () => 4,
      pitchShiftClip: vi.fn(async (id, semis) => {
        record('clip')
        clips = clips.map((c) => (c.id === id ? { ...c, pitchOffset: c.pitchOffset + semis } : c))
        return clips.find((c) => c.id === id)
      }),
      transposePatternBlocksBatch: vi.fn(async (ids, semis) => {
        record('blocks')
        blocks = blocks.map((b) => (ids.includes(b.id) ? { ...b, transposeSemis: b.transposeSemis + semis } : b))
        return blocks.filter((b) => ids.includes(b.id))
      }),
      pastePatternBlocksBatch: async ({ removeBlockIds, blocks: incoming }) => {
        drop(removeBlockIds)
        return { blocks: incoming.map(add), removedIds: removeBlockIds }
      },
      addPatternBlock: async (b) => add(b).id,
      removePatternBlock: async (id) => drop([id]),
      resizePatternBlock: async (id, durationTicks) => {
        blocks = blocks.map((b) => (b.id === id ? { ...b, durationTicks } : b))
      },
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
const run = (fn) => act(async () => { await fn() })
const press = (k, mods = {}) => handleKeyEvent(new KeyboardEvent('keydown', { key: k, cancelable: true, ...mods }))
const key = (k, mods) => run(() => { press(k, mods) })
const select = (clips, blocks) => run(() => {
  canvas.props.setSelectedClipIds(new Set(clips))
  canvas.props.setSelectedBlockIds(new Set(blocks))
})
const shown = (id) => canvas.props.patternBlocks.find((b) => b.id === id)?.transposeSemis
const added = () => engine.blocks().filter((b) => b.id >= 100)

beforeEach(async () => {
  globalThis.ResizeObserver ??= class { observe() {} unobserve() {} disconnect() {} }
  resetSharedUndoGrouper()
  usePanelRegistry.setState({ panels: createInitialPanelStates() })
  usePanelRegistry.getState().focusPanel('timeline')
  vi.spyOn(console, 'log').mockImplementation(() => {})
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
  engine = fakeEngine()
  window.xleth = api({ timeline: engine.timeline, undo: engine.undo })
  await run(() => root.render(<ToastProvider><TimelineView activeSampleId={null} /></ToastProvider>))
})
afterEach(async () => {
  await run(() => root.unmount())
  container.remove()
  delete window.xleth
  vi.restoreAllMocks()
})

describe('+ / - on the selection', () => {
  it('moves clips and blocks together, one batch call and one undo step per press', async () => {
    await select([1], [10, 11])
    await key('+')
    expect(engine.clip().pitchOffset).toBe(1)
    expect([shown(10), shown(11)]).toEqual([3, 1])
    expect(engine.timeline.transposePatternBlocksBatch.mock.calls).toEqual([[[10, 11], 1]])
    expect(engine.history).toHaveLength(1)
    expect([...engine.history[0]].sort()).toEqual(['blocks', 'clip'])
  })

  it('keeps fast presses apart: each one is its own undo step', async () => {
    await select([1], [10])
    await run(() => { press('-'); press('-'); press('-') })
    expect(shown(10)).toBe(-1)
    expect(engine.history).toHaveLength(3)
  })

  it('Shift is an octave, and Ctrl (cents) leaves blocks alone', async () => {
    await select([1], [11])
    await key('+', { shiftKey: true })
    expect(shown(11)).toBe(12)
    await key('+', { ctrlKey: true })
    expect(shown(11)).toBe(12)
    expect(engine.timeline.pitchShiftClip).toHaveBeenLastCalledWith(1, 0, 1)
    expect(engine.timeline.transposePatternBlocksBatch).toHaveBeenCalledTimes(1)
  })

  it('works with only blocks selected, where Ctrl + / - does nothing', async () => {
    await select([], [10])
    await key('-', { ctrlKey: true })
    expect(engine.history).toEqual([])
    await key('-')
    expect(shown(10)).toBe(1)
  })
})

describe('copies keep the transpose and the loop setting', () => {
  it('copy and paste', async () => {
    await select([], [10])
    await run(() => useTimelineFocusStore.getState().setFocusedTrackId(6))
    await key('c', { ctrlKey: true })
    await key('v', { ctrlKey: true })
    expect(added().map((b) => b.transposeSemis)).toEqual([2])
  })

  it('Ctrl+D', async () => {
    await select([], [10])
    await key('d', { ctrlKey: true })
    expect(added().map((b) => [b.positionTicks, b.transposeSemis])).toEqual([[3840, 2]])
  })

  it('Shift+drag duplicate', async () => {
    await run(() => canvas.props.onDuplicatePatternBlocks([{ block: engine.blocks()[0], trackId: 6, positionTicks: 15360 }]))
    expect(added().map((b) => b.transposeSemis)).toEqual([2])
  })

  it('split', async () => {
    await run(() => canvas.props.onSplitPatternBlock(10, 1920))
    expect(engine.blocks().find((b) => b.id === 10)).toMatchObject({ durationTicks: 1920, transposeSemis: 2, loopEnabled: true })
    expect(added()).toMatchObject([{ positionTicks: 1920, transposeSemis: 2, loopEnabled: true }])
  })

  it('split of a block that does not loop', async () => {
    await run(() => canvas.props.onSplitPatternBlock(11, 9600))
    expect(added()).toMatchObject([{ positionTicks: 9600, loopEnabled: false }])
  })

  it('Make Unique Copy', async () => {
    await openMenu(10)
    await click('Make Unique Copy')
    expect(added()).toMatchObject([{ patternId: 4, transposeSemis: 2, loopEnabled: true }])
  })
})

const openMenu = (id) => run(() => canvas.props.onRequestPatternBlockContextMenu(engine.blocks().find((b) => b.id === id), 10, 10))
const items = () => [...document.querySelectorAll('[role^="menuitem"]')]
const click = (label) => run(() => items().find((el) => el.textContent.trim() === label).click())

describe('the block menu', () => {
  it('has the four steps, and Reset only on a transposed block', async () => {
    await openMenu(11)
    await click('Transpose')
    const labels = items().map((el) => el.textContent.trim())
    expect(labels).toEqual(expect.arrayContaining(['Up 1', 'Down 1', 'Up 12', 'Down 12']))
    expect(labels).not.toContain('Reset')
    await click('Down 12')
    expect(shown(11)).toBe(-12)

    await openMenu(11)
    await click('Transpose')
    await click('Reset')
    expect(shown(11)).toBe(0)
    expect(engine.history).toHaveLength(2)
  })
})
