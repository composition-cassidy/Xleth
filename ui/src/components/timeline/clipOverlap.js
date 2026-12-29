/**
 * clipOverlap — what happens when audio clips overlap on a Clip track.
 *
 * Two clips that partly overlap crossfade: the engine derives it from their
 * positions (engine/src/model/ClipCrossfade.h) and nothing is stored. This file
 * is the timeline's half of that:
 *
 *   clipCrossfades     where the crossfades are, for drawing
 *   planClipOverlap    what a placed clip does to the clips already there
 *   carvedPieces       what a plan leaves of a clip, for drawing
 *   applyClipCarves    the engine calls that carry a plan out
 *   clipEdgeRange      how far a trim or stretch may drag an edge
 *
 * Pattern blocks and automation clips have their own rules (timelineClipboard.js,
 * automationLaneGeometry.js).
 */

import { resolveLeftTrim, resolveRightTrim } from './clipTrim.js'

/** How much of a clip a trim or stretch must leave outside its neighbour. */
export const CLIP_EDGE_KEEP_TICKS = 60

const startOf = (clip) => clip.positionTicks
const endOf = (clip) => clip.positionTicks + clip.durationTicks

function groupByTrack(items) {
  const byTrack = new Map()
  for (const item of items) {
    if (!(item.durationTicks > 0)) continue
    const list = byTrack.get(item.trackId)
    if (list) list.push(item)
    else byTrack.set(item.trackId, [item])
  }
  return byTrack
}

// ── Where the crossfades are ────────────────────────────────────────────────

const _crossfades = new WeakMap()

/**
 * Every crossfading pair, by the engine's rule: earlier.start < later.start <
 * earlier.end < later.end, and no third clip touches the overlap. Cached per
 * list: the canvas redraws every frame, the list only changes on an edit.
 *
 * @returns {Array<{earlier: object, later: object, startTicks: number, endTicks: number}>}
 */
export function clipCrossfades(clips) {
  let pairs = _crossfades.get(clips)
  if (pairs) return pairs
  pairs = []
  for (const list of groupByTrack(clips).values()) {
    list.sort((a, b) => startOf(a) - startOf(b))
    let latest = list[0]          // the clip that ends last so far
    let secondEnd = -Infinity     // the second-latest end
    for (let i = 1; i < list.length; i++) {
      const clip = list[i]
      const next = list[i + 1]
      if (startOf(latest) < startOf(clip) && startOf(clip) < endOf(latest) && endOf(latest) < endOf(clip)
          && secondEnd <= startOf(clip) && !(next && startOf(next) < endOf(latest))) {
        pairs.push({ earlier: latest, later: clip, startTicks: startOf(clip), endTicks: endOf(latest) })
      }
      if (endOf(clip) > endOf(latest)) { secondEnd = endOf(latest); latest = clip }
      else secondEnd = Math.max(secondEnd, endOf(clip))
    }
  }
  _crossfades.set(clips, pairs)
  return pairs
}

// ── Placing clips ───────────────────────────────────────────────────────────

/** Sorted, merged [start, end) spans. */
function mergeSpans(spans) {
  const out = []
  for (const [s, e] of [...spans].sort((a, b) => a[0] - b[0])) {
    const last = out[out.length - 1]
    if (last && s <= last[1]) last[1] = Math.max(last[1], e)
    else out.push([s, e])
  }
  return out
}

const isCovered = (merged, s, e) => merged.some(([ms, me]) => ms <= s && e <= me)

/**
 * First stretch of time where a placement is present and more than two clips
 * sound at once, or null. `pieces` are the untouched clips' surviving spans.
 */
function firstPileUp(spans, pieces) {
  const cuts = [...new Set([...spans, ...pieces].flatMap((p) => [p.s, p.e]))].sort((a, b) => a - b)
  let run = null
  for (let i = 0; i + 1 < cuts.length; i++) {
    const s = cuts[i]
    const inPiece = (p) => p.s <= s && s < p.e
    const placed = spans.filter(inPiece).length
    const kept = pieces.filter(inPiece).length
    // Three placements on one tick are the group's own shape: nothing to trim.
    if (placed > 0 && kept > 0 && placed + kept > 2) run = { s: run?.s ?? s, e: cuts[i + 1] }
    else if (run) break
  }
  return run
}

/**
 * planClipOverlap — the ONE overlap policy for clips landing on a Clip track.
 * Every gesture that places clips resolves here: move, Shift+drag duplicate,
 * paste, Ctrl+D, sample/source drop and the Pencil.
 *
 *   1. A partial overlap keeps both clips: they crossfade.
 *   2. A clip the placements cover completely is removed.
 *   3. A placement inside a longer clip cuts that clip around it.
 *   4. Never more than two clips at once: the untouched neighbour is trimmed
 *      back, whichever way loses least of it.
 *
 * @param {object}   args
 * @param {Array}    args.existingClips
 * @param {Array}    args.placements     { trackId, positionTicks, durationTicks }
 * @param {Set|null} args.movingClipIds  the gesture's own clips: where they WERE does not count
 * @returns {{ removeIds: Array, carves: Array<{clip: object, keep: Array<[number, number]>}> }}
 *          `keep` = the spans of the clip that survive, in time order
 */
export function planClipOverlap({ existingClips = [], placements = [], movingClipIds = null } = {}) {
  const removeIds = []
  const carves = []
  const clipsByTrack = groupByTrack(existingClips.filter((c) => !movingClipIds?.has(c.id)))

  for (const [trackId, placed] of groupByTrack(placements)) {
    const spans = placed.map((p) => ({ s: startOf(p), e: endOf(p) }))
    const merged = mergeSpans(spans.map((p) => [p.s, p.e]))
    const touched = (clipsByTrack.get(trackId) ?? [])
      .filter((c) => merged.some(([s, e]) => startOf(c) < e && endOf(c) > s))
      // Ties below go to the first: a drag's preview and its commit pass the
      // same clips in different orders.
      .sort((a, b) => startOf(a) - startOf(b) || endOf(a) - endOf(b))

    let pieces = []
    for (const clip of touched) {
      const s = startOf(clip), e = endOf(clip)
      if (isCovered(merged, s, e)) continue
      let at = s
      const holes = mergeSpans(spans.filter((p) => p.s >= s && p.e <= e).map((p) => [p.s, p.e]))
      for (const [hs, he] of holes) {
        if (hs > at) pieces.push({ clip, s: at, e: hs })
        at = he
      }
      if (at < e) pieces.push({ clip, s: at, e })
    }

    for (let pile = firstPileUp(spans, pieces); pile; pile = firstPileUp(spans, pieces)) {
      let best = null
      for (const piece of pieces) {
        if (piece.s >= pile.e || piece.e <= pile.s) continue
        for (const [s, e] of [[piece.s, pile.s], [pile.e, piece.e]]) {
          // What is left must still show outside the placements, or it is gone.
          const gone = s >= e || isCovered(merged, s, e)
          const lost = gone ? Infinity : (piece.e - piece.s) - (e - s)
          if (!best || lost < best.lost) best = { piece, s, e, gone, lost }
        }
      }
      if (best.gone) pieces = pieces.filter((p) => p !== best.piece)
      else { best.piece.s = best.s; best.piece.e = best.e }
    }

    for (const clip of touched) {
      const keep = pieces.filter((p) => p.clip === clip).map((p) => [p.s, p.e])
      if (keep.length === 0) removeIds.push(clip.id)
      else if (keep.length > 1 || keep[0][0] !== startOf(clip) || keep[0][1] !== endOf(clip)) {
        carves.push({ clip, keep })
      }
    }
  }
  return { removeIds, carves }
}

/**
 * The clips a carve leaves behind, as applyClipCarves makes them: the outer ends
 * are trims, which keep a fade's percentage, and a hole is made by splitting,
 * which keeps its length on the piece that carries it (engine: model/ClipSplit.h).
 */
export function carvedPieces(clip, keep) {
  const cut = (c, s, e) => {
    const right = { ...c, ...resolveRightTrim(c, e - startOf(c)) }
    return { ...right, ...resolveLeftTrim(right, s) }
  }
  const last = keep.length - 1
  const whole = cut(clip, keep[0][0], keep[last][1])
  if (last === 0) return [whole]
  return keep.map(([s, e], i) => {
    const fade = (percent) => Math.min(100, (percent ?? 0) * whole.durationTicks / (e - s))
    return {
      ...cut(whole, s, e),
      fadeInPercent: i === 0 ? fade(whole.fadeInPercent) : 0,
      fadeOutPercent: i === last ? fade(whole.fadeOutPercent) : 0,
    }
  })
}

/**
 * Carry out a plan's `carves`. A trim keeps the clip's id; a hole is two engine
 * splits (which know what each piece reads and which fade it keeps) and the
 * removal of the middle.
 *
 * @param {object} calls  { resizeClip, resizeClipLeft, splitClips, removeClips }
 */
export async function applyClipCarves(carves, { resizeClip, resizeClipLeft, splitClips, removeClips }) {
  for (const { clip, keep } of carves) {
    const from = keep[0][0]
    const to = keep[keep.length - 1][1]
    let trimmed = clip
    if (to < endOf(clip)) {
      const r = resolveRightTrim(clip, to - startOf(clip))
      await resizeClip(clip.id, r.durationTicks, r.regionOffsetTicks)
      trimmed = { ...clip, ...r }
    }
    if (from > startOf(clip)) {
      const l = resolveLeftTrim(trimmed, from)
      await resizeClipLeft(clip.id, l.positionTicks, l.durationTicks, l.regionOffsetTicks)
    }

    let id = clip.id
    const split = async (clipId, splitTick) => {
      const [pair] = await splitClips([{ clipId, splitTick }])
      if (!pair) throw new Error(`clip ${clipId} could not be split at ${splitTick}t`)
      return pair
    }
    for (let i = keep.length - 1; i > 0; i--) {
      const [left] = await split(id, keep[i][0])
      const [kept, middle] = await split(left, keep[i - 1][1])
      await removeClips([middle])
      id = kept
    }
  }
}

// ── Trimming and stretching ─────────────────────────────────────────────────

/**
 * How far one edge of `clip` may be dragged. Trim and stretch never delete or
 * split anything: the edge stops CLIP_EDGE_KEEP_TICKS before one clip would
 * swallow the other, and before it reaches a third clip. Overlaps an old
 * project already has are left alone: the range always contains the edge as it
 * stands.
 *
 * @param {object} clip
 * @param {'left'|'right'} edge
 * @param {Array}  clips  all clips (other tracks and `clip` itself are ignored)
 * @returns {{ min: number, max: number }}  allowed positions of that edge, in ticks
 */
export function clipEdgeRange(clip, edge, clips) {
  // The left edge is the right edge of the mirror image.
  const mirror = edge === 'left'
  const span = (c) => (mirror ? { s: -endOf(c), e: -startOf(c) } : { s: startOf(c), e: endOf(c) })
  const { s, e } = span(clip)
  const others = (clips ?? [])
    .filter((c) => c.id !== clip.id && c.trackId === clip.trackId && c.durationTicks > 0)
    .map(span)
    .filter((o) => o.e > s)
    .sort((a, b) => a.s - b.s)

  let min = -Infinity
  let max = Infinity
  let busyUntil = -Infinity       // the latest end among the others so far
  for (const o of others) {
    if (o.s < s && o.e < e) min = Math.max(min, o.e + CLIP_EDGE_KEEP_TICKS)
    if (o.s >= s && o.e > e) max = Math.min(max, Math.max(o.s, o.e - CLIP_EDGE_KEEP_TICKS))
    // From here on two others overlap: this clip would be the third.
    if (o.s < busyUntil) {
      const pairEnd = Math.min(busyUntil, o.e)
      if (pairEnd > e) max = Math.min(max, o.s)
    }
    busyUntil = Math.max(busyUntil, o.e)
  }
  min = Math.min(min, e)
  max = Math.max(max, e)
  return mirror ? { min: -max, max: -min } : { min, max }
}
