import { beforeEach, describe, expect, it, vi } from 'vitest'

// The hovered note, shared between the Piano Roll and the Reel lane
// (stores/useNoteHoverStore.js): the lane outlines the blocks of the note under
// the pointer in the roll, and publishes its own hover for the roll to mark.

// The still cache talks to the engine; replaced as in reelLaneDrawing.test.js so
// the painter is tested on its own.
vi.mock('./reelStills.js', () => ({ getReelStill: () => null }))

import { drawReelLanes, publishReelHover } from './reelLaneDrawing.js'
import { buildReelModel } from './reelLaneModel.js'
import { buildTrackLayout } from './timelineRowLayout.js'
import { beatsToTicks } from '../../constants/timeline.js'
import useNoteHoverStore from '../../stores/useNoteHoverStore.js'

const T = (beats) => beatsToTicks(beats)
const palette = { reelBody: '#323232', reelBodySelected: '#444444', reelBadgeInk: '#b4b4b4', select: '#ffffff', ink: '#e6e6e6' }
const tracks = [{ id: 1, type: 'Pattern' }]
const sources = { 10: { id: 10, hasVideo: true, filePath: 'a.mp4', duration: 4 } }
const regions = { 100: { id: 100, sourceId: 10, startTime: 0 } }
const note = (id, positionTicks, durationTicks) => ({ id, positionTicks, durationTicks, pitch: 60, velocity: 1 })

// Two one-beat notes in pattern 1: note 1 at 0..40px, note 2 at 80..120px (ppb 40).
function setup() {
  const patterns = { 1: { id: 1, regionId: 100, lengthTicks: T(64), notes: [note(1, 0, T(1)), note(2, T(2), T(1))] } }
  const patternBlocks = [{ id: 1, trackId: 1, patternId: 1, positionTicks: 0, durationTicks: T(64), offsetTicks: 0, loopEnabled: false }]
  const reel = buildReelModel({ tracks, patternBlocks, patterns, regions, sources })
  const trackLayout = buildTrackLayout({ tracks, reelLanes: { 1: { collapsed: false, subRows: reel.byTrack.get(1).subRows } } })
  return { reel, trackLayout }
}

/** Paints the lanes and returns every outline drawn, with the stroke state in force. */
function outlines(data = {}) {
  const env = setup()
  const strokes = []
  const ctx = {
    globalAlpha: 1, fillStyle: '', strokeStyle: '', lineWidth: 1,
    save() {}, restore() {}, beginPath() {}, rect() {}, clip() {}, fillRect() {}, drawImage() {}, fillText() {},
    strokeRect: (...rect) => strokes.push({ style: ctx.strokeStyle, width: ctx.lineWidth, rect }),
  }
  drawReelLanes(
    { ctx, w: 1200, h: 400, scrollOffset: 0, ppb: 40, trackLayout: env.trackLayout, palette, mutedTrackIds: new Set() },
    { reel: env.reel, selection: {}, ...data },
  )
  return strokes
}

beforeEach(() => useNoteHoverStore.getState().clear())

describe('drawReelLanes: the hovered note', () => {
  it('outlines the block of the note hovered in the piano roll: 1px ink, quieter than the selection', () => {
    useNoteHoverStore.getState().setHover(1, 2)
    const strokes = outlines()
    expect(strokes).toHaveLength(1)
    expect(strokes[0]).toMatchObject({ style: '#e6e6e6', width: 1 })
    expect(strokes[0].rect[0]).toBeCloseTo(80.5)
  })

  it('draws no outline when nothing is hovered', () => {
    expect(outlines()).toHaveLength(0)
  })

  it('is keyed by pattern AND note: the same note id in another pattern is not marked', () => {
    useNoteHoverStore.getState().setHover(9, 2)
    expect(outlines()).toHaveLength(0)
  })

  it('a selected block keeps its selection outline, not the hover one', () => {
    useNoteHoverStore.getState().setHover(1, 2)
    const strokes = outlines({ selection: { 1: new Set([2]) } })
    expect(strokes).toHaveLength(1)
    expect(strokes[0]).toMatchObject({ style: palette.select, width: 2 })
  })

  it('an explicit hover (or null) overrides the store', () => {
    useNoteHoverStore.getState().setHover(1, 2)
    expect(outlines({ hover: null })).toHaveLength(0)
    expect(outlines({ hover: { patternId: 1, noteId: 1 } })[0].rect[0]).toBeCloseTo(0.5)
  })
})

describe('publishReelHover', () => {
  it('hands a lane hit to the piano roll, and a miss or a leave clears it', () => {
    publishReelHover({ row: {}, trackId: 1, patternId: 1, noteId: 2 })
    expect(useNoteHoverStore.getState().hover).toEqual({ patternId: 1, noteId: 2 })
    publishReelHover({ row: {}, trackId: 1, patternId: null, noteId: null })   // empty lane space
    expect(useNoteHoverStore.getState().hover).toBeNull()
    publishReelHover({ row: {}, trackId: 1, patternId: 1, noteId: 2 })
    publishReelHover(null)                                                    // the pointer left the canvas
    expect(useNoteHoverStore.getState().hover).toBeNull()
  })
})
