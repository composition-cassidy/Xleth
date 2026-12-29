/**
 * liveDrag — what the timeline shows while Clip-track clips are being dragged.
 *
 * A drag is painted as its result: the clip list as the drop would leave it. The
 * canvas splits that list over two layers. The overlay paints the dragged clips
 * and every clip they affect; those are hidden from the content layer, because
 * clip bodies are see-through and a clip painted twice changes shade. The rest
 * stays on the content layer, which is only redrawn when the hidden set changes.
 *
 * Pure: no DOM, no refs, no engine.
 */

import { carvedPieces, planClipOverlap } from './clipOverlap.js'

/**
 * @typedef {object} LivePreview
 * @property {Array} base        the clip list the content layer paints from …
 * @property {Set}   hiddenIds   … without these
 * @property {Array} clips       what the overlay paints, in start order
 * @property {Array} removed     clips the drop removes, painted dimmed
 * @property {Array} result      the whole list after the drop
 * @property {Set}   selectedIds the dragged clips
 */

/**
 * @param {object}  args
 * @param {Array}   args.clips   the timeline's clips, in start order
 * @param {Array}   args.placed  the dragged clips as they would land
 * @param {'move'|'duplicate'|'edge'} args.gesture  an edge drag never makes room
 * @returns {LivePreview}
 */
export function previewDrag({ clips, placed, gesture }) {
  const placedIds = new Set(placed.map((c) => c.id))
  const moving = gesture === 'duplicate' ? new Set() : placedIds
  // The same plan, from the same inputs, as the commit (TimelineView).
  const { removeIds, carves } = gesture === 'edge' ? { removeIds: [], carves: [] }
    : planClipOverlap({ existingClips: clips, placements: placed, movingClipIds: moving })
  const removedIds = new Set(removeIds)
  const pieces = new Map(carves.map(({ clip, keep }) => [clip.id, carvedPieces(clip, keep)]))

  const result = []
  for (const clip of clips) {
    if (moving.has(clip.id) || removedIds.has(clip.id)) continue
    if (pieces.has(clip.id)) result.push(...pieces.get(clip.id))
    else result.push(clip)
  }
  result.push(...placed)
  result.sort((a, b) => a.positionTicks - b.positionTicks)

  const changed = new Set([...placed, ...[...pieces.values()].flat()])
  const painted = withOverlapping(result, changed)
  const hiddenIds = new Set([...moving, ...removeIds, ...pieces.keys()])
  // A copy shares its source's id; only the source is on the content layer.
  for (const clip of painted) if (!changed.has(clip)) hiddenIds.add(clip.id)

  return {
    base: clips,
    hiddenIds,
    clips: painted,
    removed: clips.filter((c) => removedIds.has(c.id)),
    result,
    selectedIds: placedIds,
  }
}

/**
 * The runs of overlapping clips that contain a changed one, whole: a clip's
 * crossfades, and which clip is painted over which, only hold within one layer.
 */
function withOverlapping(sorted, changed) {
  const tracks = new Set([...changed].map((c) => c.trackId))
  const runs = new Map()        // trackId -> the run being built
  const kept = new Set()
  const close = (run) => { if (run?.changed) run.clips.forEach((c) => kept.add(c)) }
  for (const clip of sorted) {
    if (!tracks.has(clip.trackId)) continue
    let run = runs.get(clip.trackId)
    if (!run || clip.positionTicks >= run.end) {
      close(run)
      run = { clips: [], end: -Infinity, changed: false }
      runs.set(clip.trackId, run)
    }
    run.clips.push(clip)
    run.end = Math.max(run.end, clip.positionTicks + clip.durationTicks)
    run.changed ||= changed.has(clip)
  }
  runs.forEach(close)
  return sorted.filter((c) => kept.has(c))
}

/** Would the content layer look the same under both previews? */
export function sameContent(a, b) {
  if (a === b) return true
  if (!a || !b || a.base !== b.base || a.hiddenIds.size !== b.hiddenIds.size) return false
  for (const id of a.hiddenIds) if (!b.hiddenIds.has(id)) return false
  return true
}
