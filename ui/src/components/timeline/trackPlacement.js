import { timelineEvents } from '../../timelineEvents.js'
import { withSharedUndoGroup } from './undoGroup.js'
import { cellGeometry } from '../../lensRoam/lensRoamModel.js'
import { getLensRoam, setTrackRoam, setTrackRoamKeys } from '../../lensRoam/lensRoamApi.js'
import { upsertKey } from '../../lensRoam/roamKeyModel.js'
import { FULL_BOX, arrangeBoxes, roamForRect } from '../../lensRoam/freeLayers.js'

/**
 * A track's *video placement*: whether it is a layer on the canvas, and where
 * it sits in the draw order. Every placed track is one entry of the layout's
 * layer list (engine: GridLayout::fullscreenLayers) with a rest box; Track
 * Motion moves it from there. This module is the single source of truth for:
 *   • reading a track's placement and its zOrder,
 *   • sorting the layers list by that zOrder,
 *   • add to / remove from the video,
 *   • Auto-arrange (a collage of boxes, or keys at the playhead),
 *   • recomputing fresh zOrder integers after a drag-reorder.
 *
 * Everything here writes ONLY placement / Track Motion state. It NEVER touches
 * setTrackOrder — that is the Audio/mixer *arrangement* order.
 */

const notifyGrid   = () => timelineEvents.dispatchEvent(new Event('timeline-grid-changed'))
const notifyTracks = () => timelineEvents.dispatchEvent(new Event('timeline-tracks-changed'))

const layersOf = (layout) => layout?.fullscreenLayers ?? []

// ── Read helpers (pure) ──────────────────────────────────────────────────────

/**
 * Resolve a track's current video placement.
 * @returns {{ kind: 'layer'|'unplaced', zOrder: number|null, box?: object, hold?: boolean }}
 *   box   the rest box, canvas-UV (the whole canvas when the layer stores none)
 *   hold  the layer keeps its last frame between notes when the track asks for it
 */
export function getTrackPlacement(trackId, layout) {
  const layer = layersOf(layout).find(l => l.trackId === trackId)
  if (layer) {
    return {
      kind: 'layer',
      zOrder: layer.zOrder ?? 0,
      box: layer.box ?? FULL_BOX,
      hold: layer.placement !== 'front',
    }
  }
  return { kind: 'unplaced', zOrder: null }
}

/**
 * Split tracks into the ordered placed stack (frontmost first = highest zOrder,
 * top of the list) and the unplaced remainder (no zOrder, don't render).
 * @returns {{ placed: Array<{track:object, placement:object}>, unplaced: object[] }}
 */
export function partitionAndSortTracks(tracks, layout) {
  const placed = []
  const unplaced = []
  for (const t of tracks ?? []) {
    const p = getTrackPlacement(t.id, layout)
    if (p.kind === 'unplaced') unplaced.push(t)
    else placed.push({ track: t, placement: p })
  }
  // Highest zOrder at the top (frontmost). Stable tie-break by trackId so the
  // order is deterministic when two placements share a zOrder.
  placed.sort((a, b) => {
    const dz = (b.placement.zOrder ?? 0) - (a.placement.zOrder ?? 0)
    if (dz !== 0) return dz
    return a.track.id - b.track.id
  })
  return { placed, unplaced }
}

/**
 * Given the new top-to-bottom ordering of the PLACED tracks (frontmost first),
 * assign fresh descending zOrder integers (top = N-1 … bottom = 0) and return
 * only the tracks whose value actually changed. Pure + unit-testable; the
 * caller commits each via setPlacementZOrder.
 * @returns {Array<{trackId:number, zOrder:number}>}
 */
export function computeReorderCommits(orderedTrackIds, layout) {
  const n = orderedTrackIds.length
  const commits = []
  for (let i = 0; i < n; i++) {
    const trackId = orderedTrackIds[i]
    const newZ = n - 1 - i          // top of the list (i=0) is frontmost → highest z
    const cur = getTrackPlacement(trackId, layout).zOrder
    if (cur !== newZ) commits.push({ trackId, zOrder: newZ })
  }
  return commits
}

// ── Mutating actions (IPC + event notify) ────────────────────────────────────
// Each is self-contained: it performs the write and broadcasts the relevant
// timeline events so every mounted view re-fetches. None of them ever calls
// setTrackOrder.

/** `layout` with each of `tracks` added as a layer filling the canvas, on top, in the order given. */
export function withTracksAdded(layout, tracks) {
  const ids = new Set(tracks.map(t => t.id))
  const kept = layersOf(layout).filter(l => !ids.has(l.trackId))
  let z = Math.max(-1, ...kept.map(l => l.zOrder ?? 0))
  return {
    ...layout,
    fullscreenLayers: [
      ...kept,
      ...tracks.map(t => ({ trackId: t.id, placement: 'behind', opacity: 1.0, zOrder: ++z, box: { ...FULL_BOX } })),
    ],
  }
}

/**
 * Add a track to the video as a layer filling the canvas, on top. A new layer
 * floats (Track Motion may carry it anywhere); it is never clipped to its box.
 */
export async function placeTrack(track, layout) {
  const next = layersOf(withTracksAdded(layout, [track]))
  const zOrder = next.at(-1).zOrder
  try {
    await withSharedUndoGroup('Add to video', async () => {
      await window.xleth?.timeline?.setFullscreenLayers(next)
      await setTrackRoam(track.id, { bounds: 'Float' })
    })
    console.log(`[Layers] add track ${track.id} zOrder=${zOrder}`)
    notifyGrid(); notifyTracks()
  } catch (e) {
    console.error('[Layers] placeTrack failed:', e)
  }
}

/**
 * Whether the layer may keep its last frame between notes. It is a per-layer
 * veto under the track's Hold last frame switch: the engine holds a gap only
 * when BOTH are on (FrameCollector.cpp: buildHeldRequest needs the track's
 * videoHoldLastFrame, and only 'behind' layers ever call it). New layers have
 * it on. Edits ONLY that flag — zOrder and box are untouched.
 */
export async function setLayerHold(track, layout, hold) {
  const placement = hold ? 'behind' : 'front'
  const next = layersOf(layout).map(l => (l.trackId === track.id ? { ...l, placement } : l))
  try {
    await window.xleth?.timeline?.setFullscreenLayers(next)
    console.log(`[Layers] track ${track.id} hold=${hold}`)
    notifyGrid(); notifyTracks()
  } catch (e) {
    console.error('[Layers] setLayerHold failed:', e)
  }
}

/** Remove a track's layer — it stops rendering. */
export async function unplaceTrack(track, layout) {
  if (getTrackPlacement(track.id, layout).kind === 'unplaced') return
  try {
    await window.xleth?.timeline?.setFullscreenLayers(layersOf(layout).filter(l => l.trackId !== track.id))
    console.log(`[Layers] remove track ${track.id}`)
    notifyGrid(); notifyTracks()
  } catch (e) {
    console.error('[Layers] unplaceTrack failed:', e)
  }
}

/**
 * Auto-arrange: lay `tracks` (in the order given) out as a columns x rows
 * collage by writing their Track Motion, as ONE undo step.
 *   keyAtTick == null  each layer's unkeyed position and size become its collage
 *                      box (a keyed value keeps following its keys);
 *   keyAtTick = tick   each layer gets Hold keys at the tick that put it in its
 *                      collage box (an instant layout switch at the playhead).
 *   addUnplaced        tracks that are not in the video yet are added first.
 */
export async function autoArrange(tracks, layout, { columns, rows, gap, keyAtTick = null, addUnplaced = false } = {}) {
  const added = addUnplaced ? tracks.filter(t => getTrackPlacement(t.id, layout).kind === 'unplaced') : []
  if (added.length) layout = withTracksAdded(layout, added)
  const placed = tracks.filter(t => getTrackPlacement(t.id, layout).kind === 'layer')
  if (placed.length === 0) return
  const boxes = arrangeBoxes(placed.length, { columns, rows, gap })
  try {
    await withSharedUndoGroup('Auto-arrange', async () => {
      if (added.length) {
        await window.xleth?.timeline?.setFullscreenLayers(layersOf(layout))
        for (const t of added) await setTrackRoam(t.id, { bounds: 'Float' })
      }
      const res = keyAtTick == null ? null : await getLensRoam({ trackIds: placed.map(t => t.id) })
      const byId = new Map((res?.tracks ?? []).map(t => [t.trackId, t]))
      for (let i = 0; i < placed.length; i++) {
        const id = placed[i].id
        const geo = cellGeometry(layout, placed[i])
        if (!geo) continue
        const want = roamForRect(geo, boxes[i])
        if (keyAtTick == null) { await setTrackRoam(id, want); continue }
        const cur = byId.get(id)
        // Width and height are keyed apart: a collage box rarely keeps the rest box's shape.
        if (cur?.roam?.scaleLinked !== false) {
          await setTrackRoam(id, { scaleLinked: false, scaleY: cur?.roam?.scale ?? 1 })
        }
        let keys = Array.isArray(cur?.keys) ? cur.keys : []
        for (const channel of ['offsetX', 'offsetY', 'scale', 'scaleY']) {
          keys = upsertKey(keys, { channel, pos: keyAtTick, value: want[channel], interp: 'Hold' })
        }
        await setTrackRoamKeys(id, keys)
      }
    })
    console.log(`[Layers] auto-arrange ${placed.length} layer(s) ${columns}x${rows} gap=${gap} key=${keyAtTick}`)
    notifyGrid(); notifyTracks()
  } catch (e) {
    console.error('[Layers] autoArrange failed:', e)
  }
}

/**
 * Commit a drag-reorder: write fresh zOrder integers via setPlacementZOrder,
 * once per track whose value actually changed. Never calls setTrackOrder.
 */
export async function commitReorder(orderedTrackIds, layout) {
  const commits = computeReorderCommits(orderedTrackIds, layout)
  if (commits.length === 0) return
  try {
    await withSharedUndoGroup('Reorder layers', async () => {
      for (const { trackId, zOrder } of commits) {
        await window.xleth?.timeline?.setPlacementZOrder(trackId, zOrder)
      }
    })
    console.log(`[Layers] reorder: ${commits.length} zOrder change(s)`)
    notifyGrid()
  } catch (e) {
    console.error('[Layers] commitReorder failed:', e)
  }
}

/** Placement menu items for a track (layers list context menu). */
export function buildPlacementMenuItems(track, layout) {
  const p = getTrackPlacement(track.id, layout)
  if (p.kind === 'unplaced') {
    return [{ label: 'Add to Video', onClick: () => placeTrack(track, layout) }]
  }
  return [{ label: 'Remove from Video', danger: true, onClick: () => unplaceTrack(track, layout) }]
}

/** Human-readable badge label for a placement (for the list row + Track Detail). */
export function placementBadgeLabel(placement) {
  return placement?.kind === 'layer' ? 'Layer' : 'Not in the video'
}
