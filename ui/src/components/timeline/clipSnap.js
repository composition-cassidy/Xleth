/**
 * clipSnap — magnetic snapping for clips on Clip tracks and for the playhead.
 *
 * Everything else (pattern blocks, automation, the Pencil, the Piano Roll) still
 * rounds to the grid with snapBeatToGrid.
 *
 *   Grid lines SNAP_MIN_GRID_PX or more apart: the nearest target within
 *   SNAP_CATCH_PX catches; with none in reach the position is the mouse's.
 *
 *   Grid lines closer than that: a clip edge or the playhead within reach
 *   catches, otherwise the position rounds to the grid, so a zoomed-out move
 *   never slips off the beat.
 *
 * Alt (free) and Ctrl (1/8) mean what they mean in snapBeatToGrid.
 *
 * Pure: no DOM, no refs, no engine.
 */

import { GRANULARITY_BEATS, beatsToTicks, pixelToTickExact, snapTickToGrid } from '../../constants/timeline.js'

export const SNAP_CATCH_PX = 8
export const SNAP_MIN_GRID_PX = 32

/**
 * @typedef {object} SnapLine  what caught, for drawSnapLine
 * @property {number} tick
 * @property {'clip'|'playhead'|'grid'} kind
 * @property {*} trackId  the row of a clip edge, null for the full-height kinds
 */

/**
 * @param {object}  args
 * @param {number}  args.tick          pointer position in ticks, unrounded
 * @param {number}  [args.length]      a moved clip's length: its end is tested too
 * @param {object}  [args.modifiers]   { alt, ctrl }
 * @param {string}  [args.granularity] Snap key ('1/16', 'Bar', …)
 * @param {number}  args.ppb           pixels per beat
 * @param {Array}   [args.clips]       clips whose edges are targets …
 * @param {*}       [args.trackId]     … when they are on this track
 * @param {Set}     [args.ignoreIds]   … and not one of these (the dragged clips)
 * @param {?number} [args.playheadTick]
 * @param {object}  [args.inside]      only targets strictly inside this clip catch
 * @returns {{ tick: number, line: ?SnapLine }}  a whole tick, and what caught it
 */
export function snapClipTick({
  tick, length = 0, modifiers = {}, granularity = '1/16', ppb,
  clips = null, trackId = null, ignoreIds = null, playheadTick = null, inside = null,
}) {
  if (modifiers.alt) return { tick: Math.round(tick), line: null }
  if (modifiers.ctrl) return { tick: snapTickToGrid(tick, modifiers), line: null }

  const reach = pixelToTickExact(SNAP_CATCH_PX, 0, ppb)
  const stepBeats = GRANULARITY_BEATS[granularity] ?? GRANULARITY_BEATS['1/16']
  const magneticGrid = stepBeats * ppb >= SNAP_MIN_GRID_PX

  let best = null
  let bestDistance = Infinity
  // On a tie the first one tried stays: clip edge, playhead, grid; start before end.
  const consider = (target, kind) => {
    if (inside && !isStrictlyInside(inside, target)) return
    for (const offset of length > 0 ? [0, length] : [0]) {
      const distance = Math.abs(tick + offset - target)
      if (distance > reach || distance >= bestDistance) continue
      bestDistance = distance
      best = { tick: target - offset, line: { tick: target, kind, trackId: kind === 'clip' ? trackId : null } }
    }
  }

  for (const clip of clips ?? []) {
    if (clip.trackId !== trackId || ignoreIds?.has(clip.id)) continue
    consider(clip.positionTicks, 'clip')
    consider(clip.positionTicks + clip.durationTicks, 'clip')
  }
  if (playheadTick != null) consider(playheadTick, 'playhead')
  if (magneticGrid) {
    const step = beatsToTicks(stepBeats)
    consider(Math.round(tick / step) * step, 'grid')
    if (length > 0) consider(Math.round((tick + length) / step) * step, 'grid')
  }

  if (best) return best
  return { tick: magneticGrid ? Math.round(tick) : snapTickToGrid(tick, modifiers, granularity), line: null }
}

/** Would a cut at `tick` leave something on both sides? */
export function isStrictlyInside(clip, tick) {
  return tick > clip.positionTicks && tick < clip.positionTicks + clip.durationTicks
}
