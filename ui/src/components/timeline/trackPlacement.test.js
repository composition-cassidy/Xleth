// @vitest-environment jsdom
//
// Unit tests for the shared video-placement module: pure helpers (placement
// read / sort / reorder-zorder math / auto-arrange) and the IPC actions (add /
// remove / hold / auto-arrange / reorder). The load-bearing guarantee: these
// write ONLY placement and Track Motion state and NEVER call setTrackOrder (the
// Audio/mixer arrangement order).
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import {
  getTrackPlacement,
  partitionAndSortTracks,
  computeReorderCommits,
  withTracksAdded,
  placeTrack,
  setLayerHold,
  unplaceTrack,
  autoArrange,
  commitReorder,
  buildPlacementMenuItems,
  placementBadgeLabel,
} from './trackPlacement.js'
import { resetSharedUndoGrouper } from './undoGroup.js'

// Three layers: a boxed one (z 0), a whole-canvas one (z 1), a boxed non-holding one (z 5).
const LAYOUT = {
  canvasWidth: 1920, canvasHeight: 1080, columns: 2, rows: 2, slots: [],
  fullscreenLayers: [
    { trackId: 1, placement: 'behind', opacity: 1, zOrder: 0, box: { x: 0, y: 0, w: 0.5, h: 0.5 } },
    { trackId: 2, placement: 'behind', opacity: 1, zOrder: 1 },
    { trackId: 3, placement: 'front',  opacity: 1, zOrder: 5, box: { x: 0.5, y: 0.5, w: 0.5, h: 0.5 } },
  ],
}
const TRACKS = [1, 2, 3, 4].map(id => ({ id, name: `T${id}` }))

describe('trackPlacement — pure helpers', () => {
  it('getTrackPlacement reads layer / unplaced', () => {
    expect(getTrackPlacement(1, LAYOUT)).toMatchObject({ kind: 'layer', zOrder: 0, hold: true, box: { w: 0.5 } })
    expect(getTrackPlacement(2, LAYOUT)).toMatchObject({ kind: 'layer', box: { x: 0, y: 0, w: 1, h: 1 } })
    expect(getTrackPlacement(3, LAYOUT)).toMatchObject({ kind: 'layer', zOrder: 5, hold: false })
    expect(getTrackPlacement(4, LAYOUT)).toMatchObject({ kind: 'unplaced', zOrder: null })
  })

  it('partitionAndSortTracks orders placed by zOrder DESC (frontmost first) and separates unplaced', () => {
    const { placed, unplaced } = partitionAndSortTracks(TRACKS, LAYOUT)
    expect(placed.map(e => e.track.id)).toEqual([3, 2, 1])
    expect(unplaced.map(t => t.id)).toEqual([4])
  })

  it('computeReorderCommits assigns descending integers, only for changed tracks', () => {
    expect(computeReorderCommits([1, 3, 2], LAYOUT)).toEqual([
      { trackId: 1, zOrder: 2 }, { trackId: 3, zOrder: 1 }, { trackId: 2, zOrder: 0 },
    ])
    expect(computeReorderCommits([3, 2, 1], { ...LAYOUT, fullscreenLayers: LAYOUT.fullscreenLayers.map(
      (l, i) => ({ ...l, zOrder: i })) })).toEqual([])
  })

  it('withTracksAdded puts new tracks on top, filling the canvas, and keeps the rest', () => {
    const next = withTracksAdded(LAYOUT, [TRACKS[3]]).fullscreenLayers
    expect(next.slice(0, 3)).toEqual(LAYOUT.fullscreenLayers)
    expect(next[3]).toEqual({ trackId: 4, placement: 'behind', opacity: 1, zOrder: 6, box: { x: 0, y: 0, w: 1, h: 1 } })
  })

  it('menu and badge follow the placement', () => {
    expect(buildPlacementMenuItems(TRACKS[3], LAYOUT).map(i => i.label)).toEqual(['Add to Video'])
    expect(buildPlacementMenuItems(TRACKS[0], LAYOUT).map(i => i.label)).toEqual(['Remove from Video'])
    expect(placementBadgeLabel(getTrackPlacement(1, LAYOUT))).toBe('Layer')
    expect(placementBadgeLabel(getTrackPlacement(4, LAYOUT))).toBe('Not in the video')
  })
})

describe('trackPlacement — IPC actions never touch setTrackOrder', () => {
  let tl
  let undo
  beforeEach(() => {
    resetSharedUndoGrouper()
    tl = {
      setFullscreenLayers: vi.fn(async () => {}),
      setPlacementZOrder: vi.fn(async () => {}),
      setTrackOrder: vi.fn(async () => {}),
      setTrackRoam: vi.fn(async () => ({ changed: true, roam: {} })),
      setTrackRoamKeys: vi.fn(async () => ({ changed: true, roam: {}, keys: [] })),
      getLensRoam: vi.fn(async () => ({ tracks: [
        { trackId: 1, roam: { scale: 1, scaleLinked: true }, keys: [] },
      ] })),
    }
    undo = { beginGroup: vi.fn(async () => 7), endGroup: vi.fn(async () => true) }
    window.xleth = { timeline: tl, undo }
  })
  afterEach(() => { delete window.xleth })

  it('placeTrack adds a whole-canvas layer on top that floats, as one undo step', async () => {
    await placeTrack(TRACKS[3], LAYOUT)
    const next = tl.setFullscreenLayers.mock.calls[0][0]
    expect(next).toHaveLength(4)
    expect(next[3]).toEqual({ trackId: 4, placement: 'behind', opacity: 1, zOrder: 6, box: { x: 0, y: 0, w: 1, h: 1 } })
    expect(tl.setTrackRoam).toHaveBeenCalledWith(4, { bounds: 'Float' })
    expect(undo.beginGroup).toHaveBeenCalledTimes(1)
    expect(undo.endGroup).toHaveBeenCalledWith(7)
    expect(tl.setTrackOrder).not.toHaveBeenCalled()
  })

  it('setLayerHold flips the hold flag only', async () => {
    await setLayerHold(TRACKS[2], LAYOUT, true)
    const next = tl.setFullscreenLayers.mock.calls[0][0]
    expect(next.find(l => l.trackId === 3)).toMatchObject({ placement: 'behind', zOrder: 5 })
    expect(next.find(l => l.trackId === 1)).toEqual(LAYOUT.fullscreenLayers[0])
  })

  it('unplaceTrack removes the layer', async () => {
    await unplaceTrack(TRACKS[0], LAYOUT)
    expect(tl.setFullscreenLayers.mock.calls[0][0].map(l => l.trackId)).toEqual([2, 3])
    await unplaceTrack(TRACKS[3], LAYOUT)
    expect(tl.setFullscreenLayers).toHaveBeenCalledTimes(1)
  })

  it('autoArrange writes each placed layer\'s Track Motion and never its box, in one undo step', async () => {
    await autoArrange([TRACKS[0], TRACKS[1], TRACKS[3]], LAYOUT, { columns: 2, rows: 1, gap: 0 })
    expect(tl.setFullscreenLayers).not.toHaveBeenCalled()
    expect(tl.setTrackRoam).toHaveBeenCalledTimes(2)   // the unplaced track is skipped
    // Track 1 rests in the top-left quarter; the left half is twice as tall and its centre is 0.25 lower.
    const [, a] = tl.setTrackRoam.mock.calls.find(([id]) => id === 1)
    expect(a).toMatchObject({ offsetX: 0, offsetY: 0.25, scale: 1, scaleY: 2, scaleLinked: false })
    // Track 2 rests on the whole canvas; the right half is half as wide.
    const [, b] = tl.setTrackRoam.mock.calls.find(([id]) => id === 2)
    expect(b).toMatchObject({ offsetX: 0.25, offsetY: 0, scale: 0.5, scaleY: 1, scaleLinked: false })
    expect(undo.beginGroup).toHaveBeenCalledTimes(1)
    expect(tl.setTrackOrder).not.toHaveBeenCalled()
  })

  it('autoArrange can add the unplaced tracks first, floating', async () => {
    await autoArrange([TRACKS[3]], LAYOUT, { columns: 1, rows: 1, gap: 0, addUnplaced: true })
    expect(tl.setFullscreenLayers.mock.calls[0][0].find(l => l.trackId === 4)).toMatchObject({ zOrder: 6 })
    expect(tl.setTrackRoam).toHaveBeenCalledWith(4, { bounds: 'Float' })
    expect(tl.setTrackRoam.mock.calls.at(-1)).toEqual([4, { offsetX: 0, offsetY: 0, scale: 1, scaleY: 1, scaleLinked: true }])
    expect(undo.beginGroup).toHaveBeenCalledTimes(1)
  })

  it('autoArrange with a tick writes Hold keys there instead', async () => {
    await autoArrange([TRACKS[0]], LAYOUT, { columns: 1, rows: 1, gap: 0, keyAtTick: 1920 })
    expect(tl.setFullscreenLayers).not.toHaveBeenCalled()
    expect(tl.setTrackRoam).toHaveBeenCalledWith(1, { scaleLinked: false, scaleY: 1 })
    const keys = tl.setTrackRoamKeys.mock.calls[0][1]
    const at = (ch) => keys.find(k => k.channel === ch)
    expect(keys).toHaveLength(4)
    expect(at('offsetX')).toMatchObject({ pos: 1920, value: 0.25, interp: 'Hold' })   // box centre 0.25 -> 0.5
    expect(at('scale').value).toBeCloseTo(2)
    expect(at('scaleY').value).toBeCloseTo(2)
  })

  it('commitReorder writes setPlacementZOrder once per changed track, never setTrackOrder', async () => {
    await commitReorder([1, 3, 2], LAYOUT)
    expect(tl.setPlacementZOrder.mock.calls).toEqual([[1, 2], [3, 1], [2, 0]])
    expect(tl.setTrackOrder).not.toHaveBeenCalled()
  })
})
