import { describe, expect, it, vi } from 'vitest'
import { createSelectTool } from './selectTool.js'
import { PPQ, beatsToTicks } from '../../../constants/timeline.js'
import { resetSharedUndoGrouper } from '../undoGroup.js'

// Regression test for the trim/left-trim scheduling fix: a clip resize drag
// must preview locally (no IPC) and commit onResizeClip/onResizeClipLeft
// exactly ONCE, on mouseup — not once per mousemove frame. Before the fix,
// selectTool.js called onResizeClip from inside onMouseMove, so a 60-frame
// drag fired 60 engine round trips (and, upstream, 60 undo entries).

const PPB = 40 // pixelsPerBeat

function makeContainer() {
  const classes = new Set()
  return {
    classList: {
      add: vi.fn((c) => classes.add(c)),
      remove: vi.fn((...cs) => cs.forEach((c) => classes.delete(c))),
      contains: (c) => classes.has(c),
    },
  }
}

function makeClip(over) {
  // 4 beats long, starting at beat 0 (positionTicks 0, durationTicks 4*PPQ).
  return { id: 'c1', trackId: 't1', regionId: 'r1', positionTicks: 0, durationTicks: beatsToTicks(4), regionOffsetTicks: 0, ...over }
}

function makeDeps({ clip = makeClip(), selected = true } = {}) {
  const container = makeContainer()
  const onResizeClip = vi.fn()
  const onResizeClipLeft = vi.fn()
  const redrawOverlay = vi.fn()
  const setStickyNoteLength = vi.fn()
  const selectedRef = { current: selected ? new Set([clip.id]) : new Set() }
  const deps = {
    clipsRef: { current: [clip] },
    tracksRef: { current: [{ id: 't1', type: 'Sample' }] },
    regionsRef: { current: { r1: { label: 'kick' } } },
    selectedRef,
    pixelsPerBeatRef: { current: PPB },
    scrollOffsetRef: { current: 0 },
    bpmRef: { current: 120 },
    trackIdToIndexRef: { current: { t1: 0 } },
    onMoveClips: vi.fn(), onDuplicateClips: vi.fn(), onResizeClip, onResizeClipLeft,
    onStretchClip: vi.fn(), onStretchClipLeft: vi.fn(),
    setSelectedClipIds: vi.fn(), setStickyNoteLength,
    onRequestClipContextMenu: vi.fn(),
    redrawOverlay,
    containerRef: { current: container },
    snapGranularityRef: { current: null },
    patternBlocksRef: { current: [] }, patternsRef: { current: {} }, selectedBlockIdsRef: { current: new Set() },
    setSelectedBlockIds: vi.fn(),
    onMovePatternBlocks: vi.fn(), onDuplicatePatternBlocks: vi.fn(), onResizePatternBlock: vi.fn(), onResizePatternBlockLeft: vi.fn(),
    onRequestPatternBlockContextMenu: vi.fn(),
    trackLayoutRef: {
      current: {
        trackIndexAtY: () => 0,
        trackTop: () => 0,
      },
    },
    automationClipsRef: { current: [] },
    selectedAutomationClipIdsRef: { current: new Set() },
    setSelectedAutomationClipIds: vi.fn(),
    onMoveAutomationClip: vi.fn(),
    onResizeAutomationClip: vi.fn(),
    onResizeAutomationClipLeft: vi.fn(),
    onDuplicateAutomationClips: vi.fn(),
    onRequestAutomationClipContextMenu: vi.fn(),
    automationEnvelopesByIdRef: { current: new Map() },
    setSelectedAutomationPoint: vi.fn(),
    onAddAutomationPoint: vi.fn(), onRemoveAutomationPoint: vi.fn(), onMoveAutomationPoint: vi.fn(),
    automationPointDragRef: { current: null },
    redrawContent: vi.fn(),
  }
  return { deps, clip, onResizeClip, onResizeClipLeft, redrawOverlay, setStickyNoteLength }
}

const mods = (over) => ({ button: 0, shiftKey: false, ctrlKey: false, altKey: false, metaKey: false, ...over })

describe('createSelectTool — clip trim (right edge) scheduling', () => {
  it('fires zero onResizeClip calls during a 60-frame drag and exactly one on mouseup', () => {
    const { deps, onResizeClip } = makeDeps()
    const tool = createSelectTool(deps)
    const e = mods()

    // Clip spans beats [0,4) at PPB=40 -> pixels [0,160). Right edge is at
    // x=160, but the hit test is half-open ([clipBeat, clipEnd)) so x=160
    // itself falls just outside the clip — grab a pixel inside, within
    // HANDLE_W (6px) of the edge.
    tool.onMouseDown(158, 0, e)

    // 60-frame drag, each frame nudging the pointer 1px further right.
    for (let i = 1; i <= 60; i++) {
      tool.onMouseMove(158 + i, 0, e)
    }
    expect(onResizeClip).not.toHaveBeenCalled()

    tool.onMouseUp(158 + 60, 0, e)
    expect(onResizeClip).toHaveBeenCalledTimes(1)
  })

  it('fires zero onResizeClipLeft calls during a 60-frame left-trim drag and exactly one on mouseup', () => {
    const { deps, onResizeClipLeft } = makeDeps()
    const tool = createSelectTool(deps)
    const e = mods()

    // Left edge of the clip is at x=0.
    tool.onMouseDown(0, 0, e)

    for (let i = 1; i <= 60; i++) {
      tool.onMouseMove(i, 0, e)
    }
    expect(onResizeClipLeft).not.toHaveBeenCalled()

    tool.onMouseUp(60, 0, e)
    expect(onResizeClipLeft).toHaveBeenCalledTimes(1)
  })
})

// A reversed clip plays its source window backwards, so its right edge sits on
// the START of the window and its left edge on the END (clipTrim.js). The
// commit has to move regionOffset for exactly the edge that sits on the start.
describe('createSelectTool — which end of the source a trim takes from', () => {
  function drag(tool, fromX, toX) {
    const e = mods()
    tool.onMouseDown(fromX, 0, e)
    const step = toX > fromX ? 1 : -1
    for (let x = fromX + step; x !== toX + step; x += step) tool.onMouseMove(x, 0, e)
    tool.onMouseUp(toX, 0, e)
  }

  it('forward clip, right edge: the duration alone', () => {
    const { deps, onResizeClip } = makeDeps()
    drag(createSelectTool(deps), 158, 2 * PPB)            // 4 beats -> 2 beats
    expect(onResizeClip).toHaveBeenCalledTimes(1)
    expect(onResizeClip.mock.calls[0]).toEqual(['c1', beatsToTicks(2)])
  })

  it('reversed clip, right edge: the region offset advances by what was cut', () => {
    const { deps, onResizeClip } = makeDeps({ clip: makeClip({ reversed: true }) })
    drag(createSelectTool(deps), 158, 2 * PPB)
    expect(onResizeClip).toHaveBeenCalledTimes(1)
    expect(onResizeClip.mock.calls[0]).toEqual(['c1', beatsToTicks(2), beatsToTicks(2)])
  })

  it('reversed and stretched, right edge: the offset moves in SOURCE ticks', () => {
    const { deps, onResizeClip } = makeDeps({ clip: makeClip({ reversed: true, stretchRatio: 2 }) })
    drag(createSelectTool(deps), 158, 2 * PPB)
    expect(onResizeClip.mock.calls[0]).toEqual(['c1', beatsToTicks(2), beatsToTicks(1)])
  })

  it('forward clip, left edge: the region offset advances with the edge', () => {
    const { deps, onResizeClipLeft } = makeDeps()
    drag(createSelectTool(deps), 0, PPB)                  // start moves to beat 1
    expect(onResizeClipLeft.mock.calls[0]).toEqual(['c1', beatsToTicks(1), beatsToTicks(3), beatsToTicks(1)])
  })

  it('reversed clip, left edge: the region offset stays where it is', () => {
    const { deps, onResizeClipLeft } = makeDeps({ clip: makeClip({ reversed: true }) })
    drag(createSelectTool(deps), 0, PPB)
    expect(onResizeClipLeft.mock.calls[0]).toEqual(['c1', beatsToTicks(1), beatsToTicks(3), 0])
  })
})

// A syllable clip reads from its syllable's start, so less audio is left to
// reveal: 3 s (5760 ticks at 120 bpm) of the 10 s region, not all of it.
describe('createSelectTool — a syllable clip trimmed outward', () => {
  function drag(over, fromX, toX) {
    const made = makeDeps({ clip: makeClip({ syllableIndex: 1, ...over }) })
    made.deps.regionsRef.current = {
      r1: { startTime: 0, endTime: 10, syllables: [{ startTime: 0 }, { startTime: 7 }] },
    }
    const tool = createSelectTool(made.deps)
    tool.onMouseDown(fromX, 0, mods())
    tool.onMouseMove(toX, 0, mods())
    tool.onMouseUp(toX, 0, mods())
    return made
  }

  it.each([
    ['forward', {}, beatsToTicks(6)],
    ['stretched', { stretchRatio: 2 }, beatsToTicks(12)],
  ])('%s, right edge: stops at the end of the audio', (_name, over, duration) => {
    const { onResizeClip } = drag(over, 158, 20 * PPB)
    expect(onResizeClip.mock.calls).toEqual([['c1', duration]])
  })

  it('reversed, left edge: stops at the end of the audio', () => {
    const { onResizeClipLeft } = drag({ reversed: true, positionTicks: beatsToTicks(8) }, 8 * PPB, 0)
    expect(onResizeClipLeft.mock.calls).toEqual([['c1', beatsToTicks(6), beatsToTicks(6), 0]])
  })
})

describe('createSelectTool — the live clip is what the release commits', () => {
  const shape = (c) => [c.positionTicks, c.durationTicks, c.regionOffsetTicks, c.stretchRatio]
  const noEdits = (deps) => {
    for (const [name, fn] of Object.entries(deps)) {
      if (/^on[A-Z]/.test(name)) expect(fn, name).not.toHaveBeenCalled()
    }
  }
  // Drags to toX and returns the clip as shown, before and after the release.
  function drag(deps, fromX, toX, over) {
    const tool = createSelectTool(deps)
    tool.onMouseDown(fromX, 0, mods(over))
    for (let i = 1; i <= 10; i++) {
      tool.onMouseMove(fromX + (toX - fromX) * i / 10, 0, mods(over))
      tool.livePreview()
    }
    noEdits(deps)
    const [shown] = tool.livePreview().clips
    tool.onMouseUp(toX, 0, mods(over))
    expect(tool.livePreview().clips).toEqual([shown])
    return shown
  }

  const variants = {
    forward: {},
    reversed: { reversed: true },
    stretched: { stretchRatio: 2 },
    'reversed and stretched': { reversed: true, stretchRatio: 2 },
  }
  it.each(Object.entries(variants))('%s: trim, stretch and move', (_name, over) => {
    const clip = makeClip({ positionTicks: beatsToTicks(2), regionOffsetTicks: beatsToTicks(1), stretchRatio: 1, ...over })
    const L = 2 * PPB, R = 6 * PPB
    const run = (...args) => { const made = makeDeps({ clip }); return [drag(made.deps, ...args), made.deps] }

    let [shown, deps] = run(R - 2, R - 61)
    let [, dur, off = clip.regionOffsetTicks] = deps.onResizeClip.mock.calls[0]
    expect(shape(shown)).toEqual([clip.positionTicks, dur, off, clip.stretchRatio])

    ;[shown, deps] = run(L, L + 47)
    expect(shape(shown)).toEqual([...deps.onResizeClipLeft.mock.calls[0].slice(1), clip.stretchRatio])

    ;[shown, deps] = run(R - 2, R + 53, { shiftKey: true })
    let ratio
    ;[, dur, ratio] = deps.onStretchClip.mock.calls[0]
    expect(shape(shown)).toEqual([clip.positionTicks, dur, clip.regionOffsetTicks, ratio])
    expect(ratio).toBeCloseTo(clip.stretchRatio * dur / clip.durationTicks)

    let pos
    ;[shown, deps] = run(L, L + 31, { shiftKey: true })
    ;[, pos, dur, ratio] = deps.onStretchClipLeft.mock.calls[0]
    expect(shape(shown)).toEqual([pos, dur, clip.regionOffsetTicks, ratio])

    ;[shown, deps] = run(4 * PPB, 4 * PPB + 73)
    const [[move]] = deps.onMoveClips.mock.calls[0]
    expect(shape(shown)).toEqual([move.positionTicks, clip.durationTicks, clip.regionOffsetTicks, clip.stretchRatio])
  })

  it('Esc mid-drag restores the clip, and the release commits nothing', () => {
    for (const [from, over] of [[80, {}], [158, {}], [0, {}], [158, { shiftKey: true }], [80, { shiftKey: true }]]) {
      const { deps } = makeDeps()
      const tool = createSelectTool(deps)
      tool.onMouseDown(from, 0, mods(over))
      expect(tool.cancelDrag()).toBe(false)              // not a drag yet
      tool.onMouseMove(from + 60, 0, mods(over))
      expect(tool.livePreview()).not.toBeNull()
      expect(tool.cancelDrag()).toBe(true)
      expect(tool.livePreview()).toBeNull()
      tool.onMouseMove(from + 70, 0, mods(over))
      tool.onMouseUp(from + 70, 0, mods(over))
      noEdits(deps)
      expect(tool.livePreview()).toBeNull()
    }
  })

  it('holds the drop until the edit settles and is drawn, whether it worked or not', async () => {
    for (const finish of ['resolve', 'reject']) {
      const { deps, onResizeClip } = makeDeps()
      let settle, draw
      onResizeClip.mockReturnValue(new Promise((resolve, reject) => { settle = { resolve, reject }[finish] }))
      deps.whenRendered = (fn) => { draw = fn }
      const tool = createSelectTool(deps)
      tool.onMouseDown(158, 0, mods())
      tool.onMouseMove(80, 0, mods())
      tool.onMouseUp(80, 0, mods())
      expect(tool.livePreview().clips[0].durationTicks).toBe(beatsToTicks(2))
      settle()
      await Promise.resolve()
      await Promise.resolve()
      expect(tool.livePreview()).not.toBeNull()
      draw()
      expect(tool.livePreview()).toBeNull()
    }
  })
})

// Slip: Alt held at mouse-down drags the audio under a clip that stays put.
describe('createSelectTool — slip', () => {
  const alt = () => mods({ altKey: true })
  // 10 s of audio = 19200 ticks at 120 bpm. PPB 40: one pixel is 24 ticks.
  function make({ clip = makeClip({ regionOffsetTicks: beatsToTicks(2) }), others = [], region } = {}) {
    const made = makeDeps({ clip })
    made.deps.clipsRef.current = [clip, ...others]
    made.deps.selectedRef.current = new Set([clip.id, ...others.map((c) => c.id)])
    made.deps.regionsRef.current = { r1: { startTime: 0, endTime: 10, ...region } }
    return { ...made, tool: createSelectTool(made.deps) }
  }
  function drag(tool, fromX, toX, down, rest = down) {
    tool.onMouseDown(fromX, 0, down)
    for (let i = 1; i <= 10; i++) tool.onMouseMove(fromX + (toX - fromX) * i / 10, 0, rest)
    tool.onMouseUp(toX, 0, rest)
  }

  it('Alt at mouse-down slips: same place and length, one commit', () => {
    const { tool, deps, onResizeClipLeft } = make()
    drag(tool, 80, 120, alt())
    expect(onResizeClipLeft.mock.calls).toEqual([['c1', 0, beatsToTicks(4), beatsToTicks(1)]])
    expect(deps.onMoveClips).not.toHaveBeenCalled()
  })

  it('releasing Alt mid-drag stays a slip, and nothing snaps', () => {
    const { tool, deps, onResizeClipLeft } = make()
    drag(tool, 80, 87, alt(), mods())
    expect(onResizeClipLeft.mock.calls).toEqual([['c1', 0, beatsToTicks(4), beatsToTicks(2) - 168]])
    expect(deps.onMoveClips).not.toHaveBeenCalled()
  })

  it('Alt added after the drag started moves without snapping', () => {
    const { tool, deps, onResizeClipLeft } = make()
    tool.onMouseDown(80, 0, mods())
    tool.onMouseMove(84, 0, mods())
    tool.onMouseMove(87, 0, alt())
    tool.onMouseUp(87, 0, alt())
    expect(deps.onMoveClips.mock.calls[0][0]).toEqual([{ clipId: 'c1', trackId: 't1', positionTicks: 168 }])
    expect(onResizeClipLeft).not.toHaveBeenCalled()
  })

  it('Alt leaves Shift+drag and the edges as they were', () => {
    const copy = make()
    drag(copy.tool, 80, 120, mods({ shiftKey: true, altKey: true }))
    expect(copy.deps.onDuplicateClips).toHaveBeenCalledTimes(1)
    expect(copy.onResizeClipLeft).not.toHaveBeenCalled()

    const trim = make()
    drag(trim.tool, 158, 80, alt())
    expect(trim.deps.onResizeClip).toHaveBeenCalledTimes(1)
    expect(trim.onResizeClipLeft).not.toHaveBeenCalled()
  })

  it.each([
    ['reversed', { reversed: true }, beatsToTicks(3)],
    ['stretched', { stretchRatio: 2 }, beatsToTicks(1.5)],
    ['reversed and stretched', { reversed: true, stretchRatio: 2 }, beatsToTicks(2.5)],
  ])('%s: the preview shows what the release commits', (_name, over, offset) => {
    const { tool, onResizeClipLeft } = make({ clip: makeClip({ regionOffsetTicks: beatsToTicks(2), ...over }) })
    tool.onMouseDown(80, 0, alt())
    tool.onMouseMove(120, 0, alt())
    expect(onResizeClipLeft).not.toHaveBeenCalled()
    const [shown] = tool.livePreview().clips
    expect([shown.positionTicks, shown.durationTicks, shown.regionOffsetTicks]).toEqual([0, beatsToTicks(4), offset])
    tool.onMouseUp(120, 0, alt())
    expect(onResizeClipLeft.mock.calls).toEqual([['c1', 0, beatsToTicks(4), offset]])
  })

  it('a syllable clip stops at the end of the audio, counted from its syllable', () => {
    const { tool, onResizeClipLeft } = make({
      clip: makeClip({ syllableIndex: 1 }),
      region: { syllables: [{ startTime: 0 }, { startTime: 7 }] },
    })
    drag(tool, 140, 20, alt())
    // 3 s of audio after the syllable = 5760 ticks, less the clip's 3840.
    expect(onResizeClipLeft.mock.calls).toEqual([['c1', 0, beatsToTicks(4), 1920]])
  })

  it('a clip with nothing spare commits nothing', () => {
    const { tool, onResizeClipLeft } = make({ clip: makeClip(), region: { endTime: 2 } })
    drag(tool, 80, 20, alt())
    expect(onResizeClipLeft).not.toHaveBeenCalled()
  })

  it('Esc mid-slip restores the clip, and the release commits nothing', () => {
    const { tool, onResizeClipLeft } = make()
    tool.onMouseDown(80, 0, alt())
    tool.onMouseMove(120, 0, alt())
    expect(tool.cancelDrag()).toBe(true)
    expect(tool.livePreview()).toBeNull()
    tool.onMouseUp(120, 0, alt())
    expect(onResizeClipLeft).not.toHaveBeenCalled()
  })

  it('a selection slips by the same distance, each within its own audio, as one undo step', async () => {
    const calls = []
    vi.stubGlobal('window', { xleth: { undo: {
      beginGroup: (label) => { calls.push('begin ' + label); return 1 },
      endGroup: () => calls.push('end'),
    } } })
    resetSharedUndoGrouper()
    const other = makeClip({ id: 'c2', positionTicks: beatsToTicks(8), regionOffsetTicks: beatsToTicks(0.5) })
    const { tool, onResizeClipLeft } = make({ others: [other] })
    onResizeClipLeft.mockImplementation((id) => { calls.push(id) })
    drag(tool, 80, 120, alt())
    await vi.waitFor(() => expect(calls).toEqual(['begin Slip', 'c1', 'c2', 'end']))
    expect(onResizeClipLeft.mock.calls).toEqual([
      ['c1', 0, beatsToTicks(4), beatsToTicks(1)],
      ['c2', beatsToTicks(8), beatsToTicks(4), 0],
    ])
    vi.unstubAllGlobals()
    resetSharedUndoGrouper()
  })
})
