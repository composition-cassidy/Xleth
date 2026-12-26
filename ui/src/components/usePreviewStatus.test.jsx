// @vitest-environment jsdom
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { coalesce, readPatterns, timelineEvents } from '../timelineEvents.js'
import usePreviewStatus from './usePreviewStatus.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const LISTS = ['getTracks', 'getSources', 'getRegions', 'getAllPatterns', 'getPatternBlocks', 'getClips']
let timeline, root, host, status

function Probe() { status = usePreviewStatus('live'); return null }
const send = (type, detail) => act(async () => {
  timelineEvents.dispatchEvent(new CustomEvent(type, { detail }))
  await new Promise((r) => setTimeout(r, 0))
})
const callCounts = () => Object.fromEntries(
  Object.entries(timeline).map(([name, fn]) => [name, fn.mock.calls.length]).filter(([, n]) => n > 0))

beforeEach(async () => {
  timeline = Object.fromEntries(LISTS.map((name) => [name, vi.fn(async () => [])]))
  timeline.getTracks.mockResolvedValue([{ id: 1 }])
  timeline.getSources.mockResolvedValue([{ id: 5, hasVideo: true }])
  timeline.getRegions.mockResolvedValue([{ id: 7, sourceId: 5 }])
  timeline.getGridLayout = vi.fn(async () => ({ fullscreenLayers: [{ trackId: 1 }] }))
  window.xleth = { timeline }
  host = document.createElement('div')
  root = createRoot(host)
  await act(async () => { root.render(<Probe />); await new Promise((r) => setTimeout(r, 0)) })
})
afterEach(() => { act(() => root.unmount()); delete window.xleth })

describe('usePreviewStatus reads', () => {
  it('reads every list once on mount', () => {
    expect(callCounts()).toEqual({
      getTracks: 1, getGridLayout: 1, getSources: 1, getRegions: 1,
      getAllPatterns: 1, getPatternBlocks: 1, getClips: 1,
    })
    expect(status.kind).toBe('gap')
  })

  it.each([
    ['timeline-tracks-changed', { getTracks: 1, getGridLayout: 1 }],
    ['timeline-grid-changed', { getTracks: 1, getGridLayout: 1 }],
    ['timeline-sources-changed', { getSources: 1, getRegions: 1 }],
    ['timeline-regions-changed', { getSources: 1, getRegions: 1 }],
    ['timeline-clips-changed', { getClips: 1 }],
    ['timeline-patterns-changed', { getAllPatterns: 1 }],
    ['timeline-pattern-blocks-changed', { getPatternBlocks: 1 }],
  ])('%s rereads only what it can change', async (type, expected) => {
    Object.values(timeline).forEach((fn) => fn.mockClear())
    await send(type)
    expect(callCounts()).toEqual(expected)
    expect(status.kind).toBe('gap')   // the lists that were not reread are still there
  })

  it('takes the clip list the timeline already has, without a read', async () => {
    Object.values(timeline).forEach((fn) => fn.mockClear())
    await send('timeline-clips-list', { clips: [{ id: 1, trackId: 1, regionId: 7, positionTicks: 0, durationTicks: 10 }] })
    expect(status).toBeNull()   // a picture plays at the playhead now
    expect(callCounts()).toEqual({})
  })

  it('a slow older clip read does not overwrite a newer list', async () => {
    let finish
    timeline.getClips.mockReturnValueOnce(new Promise((r) => { finish = r }))
    await send('timeline-clips-changed')
    await send('timeline-clips-list', { clips: [{ id: 1, trackId: 1, regionId: 7, positionTicks: 0, durationTicks: 10 }] })
    await act(async () => { finish([]); await new Promise((r) => setTimeout(r, 0)) })
    expect(status).toBeNull()
  })
})

describe('shareBurst', () => {
  it('one read per burst, coalesced callers included, and a fresh one afterwards', async () => {
    timeline.getAllPatterns.mockClear()
    const viaCoalesce = coalesce(() => { readPatterns() })
    viaCoalesce(); const a = readPatterns(); const b = readPatterns()
    await Promise.all([a, b])
    expect(timeline.getAllPatterns).toHaveBeenCalledTimes(1)
    await readPatterns()
    expect(timeline.getAllPatterns).toHaveBeenCalledTimes(2)
  })

  it('a failed read rejects and does not block the next one', async () => {
    timeline.getAllPatterns.mockRejectedValueOnce(new Error('engine'))
    await expect(readPatterns()).rejects.toThrow('engine')
    await expect(readPatterns()).resolves.toEqual([])
  })
})
