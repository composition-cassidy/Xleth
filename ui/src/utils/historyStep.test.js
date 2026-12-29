/**
 * @vitest-environment jsdom
 */
import { afterEach, describe, expect, it, vi } from 'vitest'
import { coalesce, timelineEvents } from '../timelineEvents.js'
import { HISTORY_EVENTS, announceHistoryStep, countPhrase, historyLabel, installUndoGestures, runHistoryStep } from './historyStep.js'

afterEach(() => { delete window.xleth })

describe('a history step', () => {
  it('reaches every panel that draws undoable data, the browser and the sampler included', () => {
    const seen = []
    const on = (e) => seen.push([e.type, e.detail?.history])
    HISTORY_EVENTS.forEach((t) => timelineEvents.addEventListener(t, on))
    announceHistoryStep()
    HISTORY_EVENTS.forEach((t) => timelineEvents.removeEventListener(t, on))
    expect(seen).toEqual(HISTORY_EVENTS.map((t) => [t, true]))
    expect(HISTORY_EVENTS).toEqual(expect.arrayContaining(['timeline-regions-changed', 'timeline-sources-changed', 'timeline-sampler-changed', 'timeline-clips-changed']))
  })

  it('a panel listening to several of them refetches once', async () => {
    const fetch = vi.fn()
    const on = coalesce(fetch)
    HISTORY_EVENTS.forEach((t) => timelineEvents.addEventListener(t, on))
    announceHistoryStep()
    expect(fetch).not.toHaveBeenCalled()
    await Promise.resolve()
    expect(fetch).toHaveBeenCalledTimes(1)
    announceHistoryStep()
    await Promise.resolve()
    expect(fetch).toHaveBeenCalledTimes(2)
    HISTORY_EVENTS.forEach((t) => timelineEvents.removeEventListener(t, on))
  })

  it('says what it took back, without engine ids', async () => {
    expect(historyLabel('Move Clip id=12 from 0 to 960')).toBe('Move Clip')
    expect(historyLabel('Edit Notes (pattern=4)')).toBe('Edit Notes')
    expect(historyLabel('Rename Track 11 to "BASS"')).toBe('Rename Track to "BASS"')
    expect(historyLabel("Remove Pattern 'Pattern 6' (+2 block(s))")).toBe("Remove Pattern 'Pattern 6' (+2 block(s))")
    const undo = vi.fn(async () => {})
    window.xleth = { undo: { undo, canUndo: async () => true, getUndoDescription: async () => 'Move Clip id=3' } }
    expect(await runHistoryStep('undo')).toBe('Undo: Move Clip')
    expect(undo).toHaveBeenCalledTimes(1)
  })

  it('names a stock effect as its device does, and a plugin as itself', () => {
    expect(historyLabel('Edit effect "xletheq" on BASS')).toBe('Edit Parametric EQ on BASS')
    expect(historyLabel('Delete effect "Serum" on Master')).toBe('Delete Serum on Master')
    expect(historyLabel('Volume of BASS')).toBe('Volume of BASS')
  })

  it('tells the engine when the pointer is down, even when a control keeps the event to itself', () => {
    const setGesture = vi.fn()
    window.xleth = { undo: { setGesture } }
    const remove = installUndoGestures()
    const knob = document.createElement('div')
    document.body.appendChild(knob)
    for (const type of ['pointerdown', 'pointerup']) knob.addEventListener(type, (e) => e.stopPropagation())
    knob.dispatchEvent(new Event('pointerdown', { bubbles: true }))
    knob.dispatchEvent(new Event('pointerup', { bubbles: true }))
    knob.dispatchEvent(new Event('pointerdown', { bubbles: true }))
    knob.dispatchEvent(new FocusEvent('blur'))   // pressing a control moves the focus: still the same press
    window.dispatchEvent(new Event('blur'))   // Alt+Tab mid-drag: the press is over
    expect(setGesture.mock.calls.map(([v]) => v)).toEqual([true, false, true, false])
    remove()
    knob.dispatchEvent(new Event('pointerdown', { bubbles: true }))
    expect(setGesture).toHaveBeenCalledTimes(4)
    knob.remove()
  })

  it('says so when there is nothing to take back, and does not call the engine', async () => {
    const redo = vi.fn()
    window.xleth = { undo: { redo, canRedo: async () => false } }
    expect(await runHistoryStep('redo')).toBe('Nothing to redo')
    expect(redo).not.toHaveBeenCalled()
  })
})

describe('countPhrase', () => {
  it('names what an edit acted on, dropping empty kinds', () => {
    expect(countPhrase([[0, 'clip'], [0, 'note']])).toBe('')
    expect(countPhrase([[1, 'clip']])).toBe('1 clip')
    expect(countPhrase([[3, 'clip'], [0, 'note'], [1, 'pattern block']])).toBe('3 clips and 1 pattern block')
    expect(countPhrase([[2, 'clip'], [2, 'pattern block'], [1, 'automation clip']]))
      .toBe('2 clips, 2 pattern blocks and 1 automation clip')
  })
})
