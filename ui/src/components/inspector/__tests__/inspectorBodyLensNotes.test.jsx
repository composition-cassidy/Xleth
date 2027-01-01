/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import useInspectorStore from '../../../stores/useInspectorStore.js'
import useNoteSelectionStore from '../../../stores/useNoteSelectionStore.js'
import InspectorBody from '../InspectorBody.jsx'

// Picked notes are a selection: the Inspector shows the PanCrop of their source.
vi.mock('../PatternSourceInspector.jsx', () => ({
  default: ({ selection }) => <div data-testid="source-inspector">{`${selection.trackId}:${selection.regionId}:${selection.patternId}`}</div>,
}))
vi.mock('../../timeline/TrackVideoProperties.jsx', () => ({
  default: ({ trackId }) => <div data-testid="track-props">{trackId}</div>,
}))
vi.mock('../../lensRoam/MultiClipPanCrop.jsx', () => ({
  default: ({ clipIds, byPattern }) => <div data-testid="multi">{`${clipIds}|${Object.keys(byPattern ?? {})}`}</div>,
}))
vi.mock('../ClipInspector.jsx', () => ({ default: () => <div data-testid="clip-inspector" /> }))

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let container
let root
const flush = async () => { for (let i = 0; i < 4; i++) await act(async () => { await new Promise((r) => setTimeout(r, 0)) }) }

beforeEach(() => {
  window.xleth = {
    timeline: {
      getPattern: vi.fn(async (id) => (id === 4 ? { id: 4, regionId: 9, lengthTicks: 3840, notes: [] } : null)),
      getPatternBlocks: vi.fn(async () => [{ id: 1, trackId: 6, patternId: 4 }]),
    },
  }
  useInspectorStore.setState({ selection: { kind: 'track', trackId: 2 }, pinned: null, clip: null, clipActions: null })
  useNoteSelectionStore.getState().clear()
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})
afterEach(() => {
  act(() => root.unmount())
  container.remove()
  delete window.xleth
})

const mount = async () => { await act(async () => { root.render(<InspectorBody />) }); await flush() }
const pickNote = async () => { await act(async () => { useNoteSelectionStore.setState({ byPattern: { 4: new Set([1]) } }) }); await flush() }

describe('InspectorBody and the note selection', () => {
  it('picking a note shows the Lens panel of its source {track, region}', async () => {
    await mount()
    expect(container.querySelector('[data-testid="track-props"]')).not.toBeNull()   // nothing picked yet
    await pickNote()
    expect(container.querySelector('[data-testid="source-inspector"]').textContent).toBe('6:9:4')
  })

  it('touching the arrangement afterwards gives the Inspector back to it', async () => {
    await mount()
    await pickNote()
    await act(async () => { useInspectorStore.setState({ selection: { kind: 'track', trackId: 3 } }) })
    await flush()
    expect(container.querySelector('[data-testid="track-props"]').textContent).toBe('3')
  })

  it('deselecting the notes returns to the arrangement selection', async () => {
    await mount()
    await pickNote()
    await act(async () => { useNoteSelectionStore.getState().clear() })
    await flush()
    expect(container.querySelector('[data-testid="source-inspector"]')).toBeNull()
    expect(container.querySelector('[data-testid="track-props"]')).not.toBeNull()
  })
})

describe('InspectorBody: several things picked in Motion view', () => {
  const multi = () => container.querySelector('[data-testid="multi"]')?.textContent

  it('notes of two sources get the panel that edits them all', async () => {
    window.xleth.timeline.getPattern = vi.fn(async (id) => ({ id, regionId: id, lengthTicks: 3840, notes: [] }))
    window.xleth.timeline.getPatternBlocks = vi.fn(async () => [{ id: 1, trackId: 6, patternId: 4 }, { id: 2, trackId: 7, patternId: 5 }])
    await mount()
    await act(async () => { useNoteSelectionStore.getState().setPicks({ 4: new Set([1]), 5: new Set([1]) }) })
    await flush()
    expect(multi()).toBe('|4,5')
  })

  it('clips and notes picked together are edited together, until another clip is selected', async () => {
    await mount()
    await act(async () => {
      useInspectorStore.setState({ selection: { kind: 'multi', noun: 'clips', count: 2, clipIds: [1, 2] } })
      useNoteSelectionStore.getState().setPicks({ 4: new Set([1]) }, [2, 1])
    })
    await flush()
    expect(multi()).toBe('1,2|4')
    await act(async () => { useInspectorStore.setState({ selection: { kind: 'multi', noun: 'clips', count: 2, clipIds: [1, 3] } }) })
    await flush()
    expect(multi()).toBe('1,3|')
  })

  it('a note left picked once the clips are let go still shows', async () => {
    await mount()
    await pickNote()
    await act(async () => { useInspectorStore.setState({ selection: null }) })
    await flush()
    expect(container.querySelector('[data-testid="source-inspector"]')).not.toBeNull()
  })
})

describe('InspectorBody pin', () => {
  const pin = () => container.querySelector('[data-testid="xleth-inspector-pin"]')
  const click = async (el) => { await act(async () => { el.click() }); await flush() }

  it('says what it follows, and holds its item while the selection moves', async () => {
    await mount()
    expect(container.querySelector('[data-testid="xleth-inspector-follow"]').textContent).toContain('Follows the arrangement selection')
    await click(pin())
    expect(pin().getAttribute('aria-pressed')).toBe('true')
    await act(async () => { useInspectorStore.setState({ selection: { kind: 'track', trackId: 3 } }) })
    await flush()
    expect(container.querySelector('[data-testid="track-props"]').textContent).toBe('2')
    await click(pin())
    expect(container.querySelector('[data-testid="track-props"]').textContent).toBe('3')
  })

  it('pinned: picked notes do not take the Inspector over', async () => {
    await mount()
    await click(pin())
    await pickNote()
    expect(container.querySelector('[data-testid="source-inspector"]')).toBeNull()
    expect(container.querySelector('[data-testid="track-props"]').textContent).toBe('2')
  })

  it('pins the note source when that is what is on show', async () => {
    await mount()
    await pickNote()
    await click(pin())
    await act(async () => { useNoteSelectionStore.getState().clear() })
    await flush()
    expect(container.querySelector('[data-testid="source-inspector"]').textContent).toBe('6:9:4')
  })

  it('nothing selected: no pin row', async () => {
    useInspectorStore.setState({ selection: null })
    await mount()
    expect(container.querySelector('[data-testid="xleth-inspector-follow"]')).toBeNull()
  })
})
