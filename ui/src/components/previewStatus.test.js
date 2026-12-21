import { describe, expect, it } from 'vitest'
import { previewStatus } from './previewStatus.js'

const VIDEO = { id: 1, hasVideo: true, fileName: 'a.mp4' }
const AUDIO = { id: 2, hasVideo: false, fileName: 'b.wav' }
const REGIONS = [{ id: 10, sourceId: 1 }, { id: 20, sourceId: 2 }]
const PATTERN = { id: 5, regionId: 10, lengthTicks: 3840, notes: [{ positionTicks: 0, durationTicks: 960 }, { positionTicks: 1920, durationTicks: 960 }] }
const TRACKS = [{ id: 1, name: 'Lead', type: 'Pattern', cloneOf: -1 }, { id: 2, name: 'Bed', type: 'Clip', cloneOf: -1 }]
const BLOCKS = [{ id: 1, trackId: 1, patternId: 5, positionTicks: 3840, durationTicks: 7680, offsetTicks: 0, loopEnabled: true }]
const CLIPS = [{ id: 1, trackId: 2, regionId: 20, positionTicks: 0, durationTicks: 99999 }]
const base = { tracks: TRACKS, sources: [VIDEO, AUDIO], regions: REGIONS, patterns: [PATTERN], blocks: BLOCKS, clips: CLIPS }
const placed = (...ids) => ({ fullscreenLayers: ids.map((trackId) => ({ trackId })) })

describe('previewStatus', () => {
  it('reports a preview that could not start, whatever the project holds', () => {
    expect(previewStatus({ ...base, mode: 'shm-error', layout: placed(1) }).kind).toBe('failure')
  })

  it('a project without picture media asks for some', () => {
    expect(previewStatus({ tracks: [], sources: [AUDIO], regions: [] }).kind).toBe('no-media')
  })

  it('offers only the tracks that play picture when nothing is placed', () => {
    const s = previewStatus({ ...base, layout: placed() })
    expect(s.kind).toBe('not-placed')
    expect(s.trackIds).toEqual([1])   // the audio bed is not offered
  })

  it('picture media that no track plays is "unused", not "not placed"', () => {
    expect(previewStatus({ ...base, blocks: [], layout: placed() }).kind).toBe('unused')
  })

  it('every placed layer muted is "hidden"', () => {
    const tracks = TRACKS.map((t) => ({ ...t, muted: true }))
    expect(previewStatus({ ...base, tracks, layout: placed(1) }).kind).toBe('hidden')
  })

  it('a layer whose only media is missing says so, with the file name', () => {
    const s = previewStatus({ ...base, layout: placed(1), missing: [{ sourceId: 1, found: false, displayName: 'a.mp4' }], playheadTick: 3840 })
    expect(s.kind).toBe('missing')
    expect(s.missing).toEqual(['a.mp4'])
  })

  it('stopped on a note: a picture is expected', () => {
    expect(previewStatus({ ...base, layout: placed(1), playheadTick: 3840 + 100 })).toBeNull()
  })

  it('stopped between notes or before the block: a gap, with the next picture', () => {
    const between = previewStatus({ ...base, layout: placed(1), playheadTick: 3840 + 1000 })
    expect(between).toMatchObject({ kind: 'gap', nextTick: 3840 + 1920 })
    const before = previewStatus({ ...base, layout: placed(1), playheadTick: 0 })
    expect(before).toMatchObject({ kind: 'gap', nextTick: 3840 })
    // The loop repeats the first note one pattern length later.
    expect(previewStatus({ ...base, layout: placed(1), playheadTick: 3840 + 3000 }).nextTick).toBe(3840 + 3840)
  })

  it('a gap is not reported while playing, or when the track holds its last frame', () => {
    expect(previewStatus({ ...base, layout: placed(1), playheadTick: 3840 + 1000, playing: true })).toBeNull()
    const tracks = TRACKS.map((t) => ({ ...t, videoHoldLastFrame: true }))
    expect(previewStatus({ ...base, tracks, layout: placed(1), playheadTick: 3840 + 1000 })).toBeNull()
    // ...but holding needs something to hold: before the first note is still a gap.
    expect(previewStatus({ ...base, tracks, layout: placed(1), playheadTick: 0 }).kind).toBe('gap')
  })

  it('past the last event there is no next picture', () => {
    expect(previewStatus({ ...base, layout: placed(1), playheadTick: 99999 })).toMatchObject({ kind: 'gap', nextTick: null })
  })
})
