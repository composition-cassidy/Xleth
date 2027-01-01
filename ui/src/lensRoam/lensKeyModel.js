// Lens keyframes: the renderer-side model behind the Advanced Lens editor
// (docs/XLETH_LENS_ROAM_SPEC.md, phase P9).
//
// Pure arithmetic, no React, no IPC. This is a PORT of the engine's curve maths
// (engine/src/model/KeyCurve.h noteSpan / noteCurveTime / evaluateSorted, and the
// blend in LensRoamSnapshot::lensForEventAt), used ONLY to draw the lanes, hit-
// test keys and print the resolved value at the playhead. The engine stays the
// one evaluator of what is rendered: if the two ever disagree the picture is
// right and the lane is wrong, which is why every function here is a literal
// transcription and lensKeyModel.test.js pins the same numbers the engine tests do.
//
// Key shape (the wire format of getLensRoam / getPattern / setNoteLensKeys):
//   { channel: 'zoom'|'centerX'|'centerY'|'rotationDeg'|'opacity',
//     anchor: 'Head'|'Body'|'Tail' (note keys) | 'Origin' (Clip Track event keys),
//     pos, value, interp: 'Hold'|'Linear'|'EaseOut'|'Bezier'|'Elastic',
//     bez?: [x1, y1, x2, y2] (Bezier keys only: CSS cubic-bezier handles),
//     elastic?: [amplitude, period] (Elastic keys only) }
//   Head / Tail pos = ticks (960 PPQ); Body pos = a 0..1 fraction; Origin pos =
//   ticks from the event start.
//
// What a value MEANS (spec "Blend"):
//   Clip event keys are ABSOLUTE: a keyed channel follows its keys, an unkeyed
//   one holds the base. Hit-curve and note keys are LAYERS on the base: zoom and
//   opacity multiply, centre and rotation add, and an unkeyed layer channel is the
//   layer's identity (zoom and opacity 1, offsets 0).

import { normalizeClipFades } from '../components/timeline/clipControlSpec.js'

export const TICKS_PER_BEAT = 960

export const LENS_CHANNELS = ['zoom', 'centerX', 'centerY', 'rotationDeg', 'opacity']
/** The channels whose layers multiply; the others add. */
const isFactor = (channel) => channel === 'zoom' || channel === 'opacity'
export const NOTE_ANCHORS = ['Head', 'Body', 'Tail']
export const INTERPS = ['Hold', 'Linear', 'EaseOut', 'Bezier', 'Elastic']

// ── Bezier handles (KeyCurve.h BezierHandles) ────────────────────────────────
// A Bezier key's segment is CSS cubic-bezier(x1, y1, x2, y2) from this key to the
// next: x is the segment's time fraction, y its value fraction. x1 / x2 live in
// [0, 1] (time stays monotone); y1 / y2 are free, so a segment can overshoot.

/** The engine's default handles (CSS ease-in-out). */
export const DEFAULT_BEZ = Object.freeze([0.42, 0, 0.58, 1])

/** The shapes "Make Bezier" offers. Each is a starting point; the handles stay editable. */
export const BEZIER_PRESETS = Object.freeze([
  { id: 'smooth', label: 'Smooth', bez: [0.42, 0, 0.58, 1] },
  { id: 'easeIn', label: 'Ease in', bez: [0.42, 0, 1, 1] },
  { id: 'easeOut', label: 'Ease out', bez: [0, 0, 0.58, 1] },
  { id: 'overshoot', label: 'Overshoot', bez: [0.34, 1.56, 0.64, 1] },
])

/** Handles the evaluator can trust (KeyCurve.h sanitizeBezier). */
export function sanitizeBez(bez) {
  const d = DEFAULT_BEZ
  const fin = (v, f) => (Number.isFinite(v) ? v : f)
  const b = Array.isArray(bez) ? bez : d
  return [clamp(fin(b[0], d[0]), 0, 1), fin(b[1], d[1]), clamp(fin(b[2], d[2]), 0, 1), fin(b[3], d[3])]
}

const bezCoord = (c1, c2, s) => {
  const A = 1 + 3 * c1 - 3 * c2
  const B = 3 * c2 - 6 * c1
  const C = 3 * c1
  return ((A * s + B) * s + C) * s
}
const bezCoordSlope = (c1, c2, s) => {
  const A = 1 + 3 * c1 - 3 * c2
  const B = 3 * c2 - 6 * c1
  const C = 3 * c1
  return (3 * A * s + 2 * B) * s + C
}

/** The eased fraction of a Bezier segment at time fraction u (KeyCurve.h bezierEase, literally). */
export function bezierEase(bez, u) {
  if (!(u > 0)) return 0
  if (u >= 1) return 1
  const [x1, y1, x2, y2] = bez
  let s = u
  let solved = false
  for (let i = 0; i < 8; i++) {
    const err = bezCoord(x1, x2, s) - u
    if (Math.abs(err) < 1e-7) { solved = true; break }
    const d = bezCoordSlope(x1, x2, s)
    if (Math.abs(d) < 1e-12) break
    const next = s - err / d
    if (!(next >= 0 && next <= 1)) break
    s = next
  }
  if (!solved) {
    let lo = 0
    let hi = 1
    s = u
    for (let i = 0; i < 64; i++) {
      s = 0.5 * (lo + hi)
      const err = bezCoord(x1, x2, s) - u
      if (Math.abs(err) < 1e-7) break
      if (err > 0) hi = s; else lo = s
      if (hi - lo < 1e-7) break
    }
  }
  return bezCoord(y1, y2, s)
}

const sameBez = (a, b) => {
  const x = sanitizeBez(a)
  const y = sanitizeBez(b)
  return x[0] === y[0] && x[1] === y[1] && x[2] === y[2] && x[3] === y[3]
}

// ── Elastic settings (KeyCurve.h ElasticShape) ───────────────────────────────
// An Elastic key's segment overshoots the next key's value and rings into it.
// amplitude (how far it overshoots) and period (time between bounces, a fraction
// of the segment).

export const ELASTIC_AMPLITUDE = Object.freeze({ min: 1, max: 4, default: 1 })
export const ELASTIC_PERIOD = Object.freeze({ min: 0.1, max: 1, default: 0.3 })

/** Settings the evaluator can trust (KeyCurve.h sanitizeElastic). */
export function sanitizeElastic(elastic) {
  const fix = (v, r) => (Number.isFinite(v) ? clamp(v, r.min, r.max) : r.default)
  return [fix(elastic?.[0], ELASTIC_AMPLITUDE), fix(elastic?.[1], ELASTIC_PERIOD)]
}

/** The eased fraction of an Elastic segment at time fraction u (KeyCurve.h elasticEase, literally). */
export function elasticEase([amplitude, period], u) {
  if (!(u > 0)) return 0
  if (u >= 1) return 1
  const end = 2 ** -10
  const s = (period / (2 * Math.PI)) * Math.asin(1 / amplitude)
  const d = (2 ** (-10 * u) - end) / (1 - end)
  return 1 + amplitude * d * Math.sin(((u - s) * 2 * Math.PI) / period)
}

const sameElastic = (a, b) => {
  const x = sanitizeElastic(a)
  const y = sanitizeElastic(b)
  return x[0] === y[0] && x[1] === y[1]
}

/** How many samples draw the segment leaving `a`: at least 12 per period of an Elastic one, else `base`. */
export const curveSamples = (a, base = 16) => (
  a.interp === 'Elastic' ? Math.max(base, Math.ceil(12 / sanitizeElastic(a.elastic)[1])) : base)

export const DEFAULT_ZONES = Object.freeze({ headTicks: 120, tailTicks: 240, shortNote: 'Squash' })

/** The layer identity of a channel: what an unkeyed layer contributes. */
export const layerIdentity = (channel) => (isFactor(channel) ? 1 : 0)

const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v))
const zoneTicks = (v, fallback) => (Number.isFinite(v) && v >= 0 ? v : fallback)

export function normalizeZones(zones) {
  return {
    headTicks: zoneTicks(zones?.headTicks, DEFAULT_ZONES.headTicks),
    tailTicks: zoneTicks(zones?.tailTicks, DEFAULT_ZONES.tailTicks),
    shortNote: zones?.shortNote === 'Cut' ? 'Cut' : 'Squash',
  }
}

// ── Note span (KeyCurve.h noteSpan) ──────────────────────────────────────────

/**
 * One note's resolved zone geometry. NOTE time is ticks since note-on; CURVE
 * time is where keys sit. They are the same axis except under Cut.
 */
export function noteSpan(noteLen, zones) {
  const z = normalizeZones(zones)
  const H = z.headTicks
  const T = z.tailTicks
  const L = Number.isFinite(noteLen) && noteLen > 0 ? noteLen : 0
  const s = {
    noteLen: L, headTicks: H, tailTicks: T,
    headEnd: 0, tailStart: 0, scale: 1,
    curveHeadEnd: 0, curveTailStart: 0, curveEnd: 0, cut: false,
  }
  if (L >= H + T) {
    s.curveEnd = L
  } else if (z.shortNote === 'Cut') {
    s.cut = true
    s.curveEnd = H + T
  } else {
    s.scale = L / (H + T)
    s.curveEnd = L
  }
  s.curveTailStart = s.curveEnd - T * s.scale
  s.curveHeadEnd = L >= H + T ? H : s.curveTailStart
  if (s.cut) {
    s.tailStart = Math.max(0, L - T)
    s.headEnd = s.tailStart
  } else {
    s.headEnd = s.curveHeadEnd
    s.tailStart = s.curveTailStart
  }
  return s
}

/** A note anchor's place on the CURVE time axis, clamped into its zone. */
export function noteCurveTime(s, anchor, pos) {
  if (anchor === 'Body') {
    const f = clamp(pos, 0, 1)
    if (f >= 1) return s.curveTailStart
    return Math.min(s.curveHeadEnd + f * (s.curveTailStart - s.curveHeadEnd), s.curveTailStart)
  }
  if (anchor === 'Tail') {
    const v = clamp(pos, 0, s.tailTicks)
    if (v >= s.tailTicks) return s.curveTailStart
    if (v <= 0) return s.curveEnd
    return clamp(s.curveEnd - v * s.scale, s.curveTailStart, s.curveEnd)
  }
  const v = clamp(pos, 0, s.headTicks)   // Head, and anything else read as Head
  if (v >= s.headTicks) return s.curveHeadEnd
  return Math.min(v * s.scale, s.curveHeadEnd)
}

/** A note anchor as an offset from note-on, in ticks (Squash or Cut applied). */
export function anchorOffset(s, anchor, pos) {
  if (s.cut && anchor === 'Tail') return s.noteLen - clamp(pos, 0, s.tailTicks)
  return noteCurveTime(s, anchor, pos)
}

/** Does playback pass through this anchor? Always, except under Cut. */
export function anchorReached(s, anchor, pos) {
  if (!s.cut) return true
  const off = anchorOffset(s, anchor, pos)
  return anchor === 'Tail' ? off >= 0 : off < s.tailStart
}

/** Note time (ticks since note-on, clamped to the note) -> curve time. */
export function noteTimeToCurveTime(s, t) {
  const c = clamp(t, 0, s.noteLen)
  if (s.cut && c >= s.tailStart) return s.curveEnd - (s.noteLen - c)
  return c
}

/** Which zone plays at note time `t`: 'Head' | 'Body' | 'Tail'. */
export function zoneAt(s, t) {
  if (t < s.headEnd) return 'Head'
  if (t < s.tailStart) return 'Body'
  return 'Tail'
}

/** The note-time interval [lo, hi] of a zone. */
export function zoneSpan(s, anchor) {
  if (anchor === 'Body') return [s.headEnd, s.tailStart]
  if (anchor === 'Tail') return [s.tailStart, s.noteLen]
  return [0, s.headEnd]
}

/**
 * The inverse of anchorOffset: the position that puts `anchor` at note time `t`
 * (clamped into that zone). Squash divides by its scale, Cut counts the tail
 * back from the note end. A zone with no room (a Body of length 0) gives 0.
 */
export function positionAtNoteTime(s, anchor, t) {
  const [lo, hi] = zoneSpan(s, anchor)
  const c = clamp(t, lo, hi)
  if (anchor === 'Body') {
    const len = s.tailStart - s.headEnd
    return len > 0 ? clamp((c - s.headEnd) / len, 0, 1) : 0
  }
  if (anchor === 'Tail') {
    if (s.cut) return clamp(s.noteLen - c, 0, s.tailTicks)
    return s.scale > 0 ? clamp((s.curveEnd - c) / s.scale, 0, s.tailTicks) : 0
  }
  return s.scale > 0 ? clamp(c / s.scale, 0, s.headTicks) : 0
}

/** The anchor + position a note-time `t` falls on (the zone under it). */
export function keyPlaceAt(s, t) {
  const anchor = zoneAt(s, clamp(t, 0, s.noteLen))
  return { anchor, pos: positionAtNoteTime(s, anchor, t) }
}

// ── Canonical order (KeyCurve.h sortNoteKeys) ────────────────────────────────

const zoneRank = (anchor) => (anchor === 'Body' ? 1 : anchor === 'Tail' ? 2 : 0)

function zoneOrder(k, zones) {
  const z = normalizeZones(zones)
  if (k.anchor === 'Body') return clamp(k.pos, 0, 1)
  if (k.anchor === 'Tail') return -clamp(k.pos, 0, z.tailTicks)
  return clamp(k.pos, 0, z.headTicks)
}

/** A stable copy in the engine's canonical note order (time order for any note length). */
export function sortNoteKeys(keys, zones) {
  return keys
    .map((k, i) => ({ k, i }))
    .sort((a, b) => {
      const ra = zoneRank(a.k.anchor)
      const rb = zoneRank(b.k.anchor)
      if (ra !== rb) return ra - rb
      const oa = zoneOrder(a.k, zones)
      const ob = zoneOrder(b.k, zones)
      return oa === ob ? a.i - b.i : oa - ob
    })
    .map((e) => e.k)
}

/** A stable copy sorted by pos (event keys). */
export function sortEventKeys(keys) {
  return keys.map((k, i) => ({ k, i })).sort((a, b) => (a.k.pos === b.k.pos ? a.i - b.i : a.k.pos - b.k.pos)).map((e) => e.k)
}

// ── Evaluation (KeyCurve.h evaluateSorted / interpolate) ─────────────────────

const easeOut = (u) => 1 - (1 - u) * (1 - u)

/** The eased fraction (0..1, or past it for an overshooting Bezier or an Elastic) of the segment leaving `a`. */
export function segmentEase(a, u) {
  switch (a.interp) {
    case 'Hold': return 0
    case 'EaseOut': return easeOut(u)
    case 'Bezier': return bezierEase(sanitizeBez(a.bez), u)
    case 'Elastic': return elasticEase(sanitizeElastic(a.elastic), u)
    default: return u
  }
}

function interpolate(a, b, u) {
  if (a.interp === 'Hold') return a.value
  return a.value + (b.value - a.value) * segmentEase(a, u)
}

function evaluateSorted(keys, t, fallback, timeOf) {
  const n = keys.length
  if (n === 0) return fallback
  if (!(t >= timeOf(keys[0]))) return keys[0].value
  let lo = 1
  let hi = n
  while (lo < hi) {
    const mid = lo + ((hi - lo) >> 1)
    if (timeOf(keys[mid]) <= t) lo = mid + 1
    else hi = mid
  }
  if (lo >= n) return keys[n - 1].value
  const a = keys[lo - 1]
  const b = keys[lo]
  const ta = timeOf(a)
  const tb = timeOf(b)
  return interpolate(a, b, (t - ta) / (tb - ta))
}

/** One channel's keys of a note curve (already filtered, canonical order) at note time `t`. */
export function valueAtNote(keys, span, t, fallback) {
  if (keys.length === 0) return fallback
  const u = noteTimeToCurveTime(span, t)
  return evaluateSorted(keys, u, fallback, (k) => noteCurveTime(span, k.anchor, k.pos))
}

/** One channel's keys of an event curve (sorted by pos) `t` ticks after the event start. */
export function valueAtEvent(keys, t, fallback) {
  return evaluateSorted(keys, t, fallback, (k) => k.pos)
}

/**
 * The lowest and highest values the Elastic segments of a list reach (keys in time
 * order), for fitting a lane or a graph: two values per Elastic segment. `min` holds
 * them above a limit (a log lane cannot show a size that dips to 0).
 */
export function elasticReach(sorted, min = -Infinity) {
  const out = []
  for (let i = 0; i + 1 < sorted.length; i++) {
    const a = sorted[i]
    if (a.interp !== 'Elastic') continue
    const n = curveSamples(a) * 2
    let lo = 0
    let hi = 1
    for (let s = 1; s < n; s++) {
      const e = segmentEase(a, s / n)
      if (e < lo) lo = e
      if (e > hi) hi = e
    }
    const dv = sorted[i + 1].value - a.value
    out.push(Math.max(min, a.value + lo * dv), Math.max(min, a.value + hi * dv))
  }
  return out
}

/**
 * Walk a curve from x0 to x1 for drawing: visit(x, value) every `stepPx`, and closer
 * together inside an Elastic segment so every period gets at least 12 points.
 *   keys / times  the keys in evaluation order and where each sits on the curve's time axis
 *   timeAt(x)     the curve time drawn at x
 *   pxPerTick     the drawing's scale
 *   fallback      the value of a curve with no keys
 *   valueAtKey / curveAtKey  read a key through a drag's draft (never named valueOf: every object has one)
 */
export function walkCurve({
  keys, times, x0, x1, timeAt, pxPerTick, stepPx = 2, fallback = null,
  valueAtKey = (k) => k.value, curveAtKey = (k) => k,
}, visit) {
  const n = keys.length
  let i = 0
  for (let x = x0; ;) {
    const t = timeAt(x)
    while (i < n && times[i] <= t) i++
    let step = stepPx
    let v
    if (n === 0) v = fallback
    else if (i === 0) v = valueAtKey(keys[0])
    else if (i >= n) v = valueAtKey(keys[n - 1])
    else {
      const ea = curveAtKey(keys[i - 1])
      const len = times[i] - times[i - 1]
      const va = valueAtKey(keys[i - 1])
      v = ea.interp === 'Hold' ? va : va + (valueAtKey(keys[i]) - va) * segmentEase(ea, (t - times[i - 1]) / len)
      // A segment narrower than one step cannot show its ring at all.
      if (ea.interp === 'Elastic' && len * pxPerTick > stepPx) step = Math.min(step, (len * pxPerTick) / curveSamples(ea))
    }
    visit(x, v)
    if (x >= x1) return
    // Land on the start of an Elastic segment: its first swing is the steepest.
    if (i < n && curveAtKey(keys[i]).interp === 'Elastic') step = Math.min(step, (times[i] - t) * pxPerTick + 1e-3)
    x = Math.min(x + step, x1)
  }
}

export const keysOfChannel = (keys, channel) => (keys ?? []).filter((k) => k.channel === channel)

// ── Blend and the layer stack ────────────────────────────────────────────────

/** The engine's kMinMultiplier: an overshoot never takes a zoom to 0 or below. */
export const ZOOM_FLOOR = 1e-3

const blank = () => ({ zoom: 1, centerX: 0.5, centerY: 0.5, rotationDeg: 0, opacity: null })

/**
 * Per-channel values of one note at note time `t`.
 *
 *   mode      'Follow' | 'Nudge' | 'Own'
 *   zones     the SOURCE's zones. An Own note plays on the spec defaults (a
 *             hit-curve edit, zones included, never reaches it).
 *
 *   follow    the opacity the note follows (its velocity) while nothing sets one by
 *             hand: not the source, not a key of a layer it plays. null = not known,
 *             and the resolved opacity is then null too.
 *
 * Returns { span, zones, base, hit, note, resolved }:
 *   hit   the hit-curve layer (one value per LENS_CHANNELS) or null
 *         when it does not reach this note (Own) or the curve has no keys
 *   note  the note's own keys layer, or null (Follow / no keys)
 */
export function resolveNoteLens({ base, hitKeys = [], zones, mode = 'Follow', noteKeys = [], noteLen, t, follow = null }) {
  const own = mode === 'Own'
  const z = own ? { ...DEFAULT_ZONES } : normalizeZones(zones)
  const span = noteSpan(noteLen, z)
  const useHit = !own && hitKeys.length > 0
  const useNote = mode !== 'Follow' && noteKeys.length > 0
  const layer = (keys) => {
    const out = {}
    for (const ch of LENS_CHANNELS) {
      const ck = sortNoteKeys(keysOfChannel(keys, ch), z)
      out[ch] = valueAtNote(ck, span, t, layerIdentity(ch))
    }
    return out
  }
  const hit = useHit ? layer(hitKeys) : null
  const note = useNote ? layer(noteKeys) : null
  const b = { ...blank(), ...base }
  const keyed = keysOfChannel(useHit ? hitKeys : [], 'opacity').length + keysOfChannel(useNote ? noteKeys : [], 'opacity').length > 0
  b.opacity ??= keyed ? 1 : follow
  const resolved = {
    zoom: Math.max(ZOOM_FLOOR, b.zoom * (hit?.zoom ?? 1) * (note?.zoom ?? 1)),
    centerX: b.centerX + (hit?.centerX ?? 0) + (note?.centerX ?? 0),
    centerY: b.centerY + (hit?.centerY ?? 0) + (note?.centerY ?? 0),
    rotationDeg: b.rotationDeg + (hit?.rotationDeg ?? 0) + (note?.rotationDeg ?? 0),
    opacity: b.opacity == null ? null : clamp(b.opacity * (hit?.opacity ?? 1) * (note?.opacity ?? 1), 0, 1),
  }
  return { span, zones: z, base: b, hit, note, resolved }
}

/** A Clip Track event's lens `t` ticks after its start: keys replace the base per channel. `follow` as in resolveNoteLens. */
export function resolveClipLens({ base, keys = [], t, follow = null }) {
  const b = { ...blank(), ...base }
  b.opacity ??= follow
  const out = { ...b }
  for (const ch of LENS_CHANNELS) {
    const ck = sortEventKeys(keysOfChannel(keys, ch))
    out[ch] = valueAtEvent(ck, t, b[ch])
  }
  out.zoom = Math.max(ZOOM_FLOOR, out.zoom)
  if (out.opacity != null) out.opacity = clamp(out.opacity, 0, 1)
  return { base: b, resolved: out }
}

/**
 * The opacity a clip's picture follows `t` ticks into it: its velocity and its fades
 * (`roam` carries the track's Follow switches).
 * shortcut: leaves out the automatic dissolve of an overlap; add it if the value shown there misleads.
 */
export function clipFollowOpacity(clip, t, roam) {
  let v = roam?.followVelocity === false ? 1 : clip.velocity ?? 1
  if (roam?.followFades !== false) {
    const { fadeInPercent, fadeOutPercent } = normalizeClipFades(clip)
    const p = clamp(t / clip.durationTicks, 0, 1) * 100
    if (p < fadeInPercent) v *= bezierEase([clip.fadeInX1 ?? 0, clip.fadeInY1 ?? 0, clip.fadeInX2 ?? 1, clip.fadeInY2 ?? 1], p / fadeInPercent)
    if (100 - p < fadeOutPercent) v *= bezierEase([clip.fadeOutX1 ?? 0, clip.fadeOutY1 ?? 0, clip.fadeOutX2 ?? 1, clip.fadeOutY2 ?? 1], (100 - p) / fadeOutPercent)
  }
  return clamp(v, 0, 1)
}

// ── Key editing (pure; every result is a new array) ──────────────────────────

export const keyEquals = (a, b) => !!a && !!b
  && a.channel === b.channel && a.anchor === b.anchor && a.pos === b.pos
  && a.value === b.value && (a.interp ?? 'Linear') === (b.interp ?? 'Linear')
  && ((a.interp ?? 'Linear') !== 'Bezier' || sameBez(a.bez, b.bez))
  && ((a.interp ?? 'Linear') !== 'Elastic' || sameElastic(a.elastic, b.elastic))

/**
 * The curve part of a key in wire form: its interp and the settings that interp reads
 * (a Bezier's handles, an Elastic's amplitude and period; sanitized, the default when
 * none are given). Any other key carries neither, so switching a key away from Bezier
 * or Elastic drops them and switching back starts from the default.
 */
export function curveFields(k) {
  const interp = k.interp ?? 'Linear'
  if (interp === 'Bezier') return { interp, bez: sanitizeBez(k.bez) }
  if (interp === 'Elastic') return { interp, elastic: sanitizeElastic(k.elastic) }
  return { interp }
}

/** A key in wire form. */
export function makeKey(k) {
  return { channel: k.channel, anchor: k.anchor, pos: k.pos, value: k.value, ...curveFields(k) }
}

/**
 * One edit, applied to ANY note's key list. `match` is the key as it was when the
 * gesture started, so a multi-select applies the SAME edit to each note's own keys
 * instead of overwriting them with the first note's list:
 *   { type: 'add', key }
 *   { type: 'update', match, patch }
 *   { type: 'remove', match }
 *   { type: 'set', key }        the key at that channel and place takes the value (keeping its
 *                               interp), or is added; the first key of a channel, set past the
 *                               start, also pins the start where it was, so the note moves to it
 *                               (not opacity: the first one sets the whole note)
 *   { type: 'clear', channel }  every key of the channel goes
 *   { type: 'batch', ops }      several of the above in order, ONE result (one commit,
 *                               one undo step): how a multi-selection changes interp
 * Returns the new list, or null when the edit does not apply to this list
 * (an update / remove whose key is not in it, or an add that is already there;
 * a batch none of whose ops applied).
 */
export function applyKeyOp(keys, op) {
  if (op.type === 'batch') {
    let cur = keys
    let changed = false
    for (const o of op.ops ?? []) {
      const next = applyKeyOp(cur, o)
      if (next) { cur = next; changed = true }
    }
    return changed ? cur : null
  }
  if (op.type === 'add') {
    if (keys.some((k) => keyEquals(k, op.key))) return null
    return [...keys, makeKey(op.key)]
  }
  if (op.type === 'clear') {
    const next = keys.filter((k) => k.channel !== op.channel)
    return next.length < keys.length ? next : null
  }
  if (op.type === 'set') {
    const at = keys.find((k) => k.channel === op.key.channel && k.anchor === op.key.anchor && k.pos === op.key.pos)
    if (at) return applyKeyOp(keys, { type: 'update', match: at, patch: { value: op.key.value } })
    const pinStart = op.key.channel !== 'opacity' && !keys.some((k) => k.channel === op.key.channel) && !(op.key.anchor === 'Head' && op.key.pos === 0)
    const from = pinStart
      ? applyKeyOp(keys, { type: 'add', key: makeKey({ channel: op.key.channel, anchor: 'Head', pos: 0, value: layerIdentity(op.key.channel) }) })
      : keys
    return applyKeyOp(from, { type: 'add', key: op.key })
  }
  const i = keys.findIndex((k) => keyEquals(k, op.match))
  if (i < 0) return null
  if (op.type === 'remove') return keys.filter((_, j) => j !== i)
  if (op.type === 'update') {
    const next = makeKey({ ...keys[i], ...op.patch })
    if (keyEquals(next, keys[i])) return null
    return keys.map((k, j) => (j === i ? next : k))
  }
  return null
}

/**
 * The op that makes a note's framing `pose` (final values, per channel) `t` ticks into it.
 * `without` is the framing there with the note's own keys taken out, so each key carries
 * only what the note adds: a zoom or opacity factor, a centre / rotation offset.
 */
export function poseKeysOp({ pose, without, span, t }) {
  const place = keyPlaceAt(span, t)
  const pos = place.anchor === 'Body' ? Math.round(place.pos * 1000) / 1000 : Math.round(place.pos)
  return {
    type: 'batch',
    ops: LENS_CHANNELS.filter((ch) => pose[ch] !== undefined).map((channel) => ({
      type: 'set',
      key: makeKey({
        channel, anchor: place.anchor, pos,
        value: clampChannelValue(channel, isFactor(channel) ? pose[channel] / (without[channel] ?? 1) : pose[channel] - without[channel]),
      }),
    })),
  }
}

/**
 * The curve fields `key` gets when it is given `interp`. For 'Bezier', `shape` (a
 * preset's handles) replaces its handles; for 'Elastic', `shape` is [amplitude, period]
 * and a null entry keeps the key's own (one number box changes one setting on several
 * keys). Without a shape a key already on that curve keeps its settings and any other
 * starts from the default.
 */
export function curvePatch(key, interp, shape = null) {
  if (interp === 'Bezier') return curveFields({ interp, bez: shape ?? (key?.interp === 'Bezier' ? key.bez : null) })
  if (interp === 'Elastic') {
    const own = key?.interp === 'Elastic' ? key.elastic : null
    return curveFields({ interp, elastic: [shape?.[0] ?? own?.[0], shape?.[1] ?? own?.[1]] })
  }
  return { interp }
}

/** The batch op that gives every key in `matches` the interp `interp` (see curvePatch). */
export function interpOp(matches, interp, shape = null) {
  return {
    type: 'batch',
    ops: (matches ?? []).map((match) => ({ type: 'update', match, patch: curvePatch(match, interp, shape) })),
  }
}

/**
 * The Bezier handles of the segment a -> b (key objects) as lane points, given the
 * lane's own mapping: `toX(key)` (where the lane draws that key in x) and
 * `toY(value)`. A handle's y is a VALUE fraction (value = a + y * (b - a)), so it is
 * mapped through the lane like a key: on a log lane the handle sits where that value
 * is drawn.
 */
export function bezierHandlePoints(a, b, toX, toY) {
  const [x1, y1, x2, y2] = sanitizeBez(a.bez)
  const xa = toX(a)
  const xb = toX(b)
  const dv = b.value - a.value
  return {
    from: { x: xa, y: toY(a.value) },
    to: { x: xb, y: toY(b.value) },
    h1: { x: xa + x1 * (xb - xa), y: toY(a.value + y1 * dv) },
    h2: { x: xa + x2 * (xb - xa), y: toY(a.value + y2 * dv) },
  }
}

/**
 * Inverse of bezierHandlePoints for ONE handle being dragged: the key's new `bez`.
 * `which` is 1 or 2; (x, y) is the pointer in lane pixels; `toX(key)` as above and
 * `fromY(y)` the lane's y -> value (unclamped). x is clamped into the segment; a flat
 * segment (a.value === b.value) has no value span to measure y against, so its y
 * handles keep their value. y is kept within [-3, 4] so a stray drag cannot fling
 * the curve off to infinity.
 */
export function dragBezierHandle(a, b, which, x, y, toX, fromY) {
  const bez = sanitizeBez(a.bez)
  const xa = toX(a)
  const xb = toX(b)
  const fx = xb > xa ? clamp((x - xa) / (xb - xa), 0, 1) : bez[which === 1 ? 0 : 2]
  const dv = b.value - a.value
  const fy = Math.abs(dv) > 1e-12 ? clamp((fromY(y) - a.value) / dv, -3, 4) : bez[which === 1 ? 1 : 3]
  const r = 1e-4
  const round = (v) => Math.round(v / r) * r
  if (which === 1) return [round(fx), round(fy), bez[2], bez[3]]
  return [bez[0], bez[1], round(fx), round(fy)]
}

/** Re-anchor a key, keeping its place in time as far as the new zone allows. */
export function reanchorKey(key, anchor, span) {
  if (key.anchor === anchor) return key
  const t = anchorOffset(span, key.anchor, key.pos)
  return { ...key, anchor, pos: positionAtNoteTime(span, anchor, t) }
}

/** Clamp a key's pos into its zone (what the engine does on compile). */
export function clampKeyPos(key, zones) {
  const z = normalizeZones(zones)
  if (key.anchor === 'Body') return { ...key, pos: clamp(key.pos, 0, 1) }
  if (key.anchor === 'Tail') return { ...key, pos: clamp(key.pos, 0, z.tailTicks) }
  if (key.anchor === 'Head') return { ...key, pos: clamp(key.pos, 0, z.headTicks) }
  return { ...key, pos: Math.max(0, key.pos) }
}

export const VALUE_MIN = { zoom: 0.05, centerX: -2, centerY: -2, rotationDeg: -720, opacity: 0 }
export const VALUE_MAX = { zoom: 16, centerX: 2, centerY: 2, rotationDeg: 720, opacity: 1 }

/** A value the engine will accept for this channel (zoom must be > 0). */
export function clampChannelValue(channel, value, absolute = false) {
  if (!Number.isFinite(value)) return layerIdentity(channel)
  if (absolute && (channel === 'centerX' || channel === 'centerY')) return clamp(value, 0, 1)
  return clamp(value, VALUE_MIN[channel], VALUE_MAX[channel])
}

// ── Lane scales ──────────────────────────────────────────────────────────────

/**
 * The value range a lane shows. Zoom is logarithmic. The range always contains
 * the identity (or the base, for absolute clip keys) and every key, with padding,
 * so a key can never sit off the lane.
 */
export function laneRange(channel, values, { absolute = false, base = null } = {}) {
  const ref = absolute && base != null ? base : layerIdentity(channel)
  const all = [ref, ...values.filter(Number.isFinite)]
  const lo = Math.min(...all)
  const hi = Math.max(...all)
  if (channel === 'zoom') {
    const a = Math.min(lo, 1 / 1.5)
    const b = Math.max(hi, 1.5)
    const pad = Math.exp(Math.log(b / a) * 0.08)
    return { min: a / pad, max: b * pad, log: true }
  }
  if (channel === 'opacity' || (absolute && (channel === 'centerX' || channel === 'centerY'))) {
    return { min: Math.min(0, lo) - 0.05, max: Math.max(1, hi) + 0.05, log: false }
  }
  const floor = channel === 'rotationDeg' ? 30 : 0.25
  const half = Math.max(floor, Math.max(Math.abs(lo), Math.abs(hi)) * 1.15)
  return { min: -half, max: half, log: false }
}

/** value -> 0..1 along the lane (0 = bottom). */
export function valueToUnit(range, v) {
  if (range.log) return (Math.log(Math.max(v, 1e-6)) - Math.log(range.min)) / (Math.log(range.max) - Math.log(range.min))
  return (v - range.min) / (range.max - range.min)
}

/** 0..1 along the lane -> value. */
export function unitToValue(range, u) {
  if (range.log) return Math.exp(Math.log(range.min) + u * (Math.log(range.max) - Math.log(range.min)))
  return range.min + u * (range.max - range.min)
}

// ── Presets and Strength ─────────────────────────────────────────────────────
// The preset keys live in the engine (model/LensHitPresets.h, read through
// timeline_getHitPresets): the UI never keeps a copy. Strength scales every key's
// distance from its layer identity, so 100 % is the preset as defined.

export const STRENGTH_MIN = 0.1
export const STRENGTH_MAX = 2

const near = (a, b) => Math.abs(a - b) <= 1e-6

/** The keys of `preset` scaled to `strength` (value = identity + strength * (value - identity)). */
export function scalePresetKeys(presetKeys, strength) {
  return presetKeys.map((k) => {
    const id = layerIdentity(k.channel)
    return { ...k, value: clampChannelValue(k.channel, id + strength * (k.value - id)) }
  })
}

/**
 * Which preset (if any) are these keys, and at what strength? A curve that is
 * not exactly a scaled preset is Custom (null). 'Still' is the empty curve.
 * @returns {{name: string, strength: number}|null}
 */
export function matchPreset(keys, presets) {
  if (!keys || !presets) return null
  if (keys.length === 0) {
    const still = presets.find((p) => p.keys.length === 0)
    return still ? { name: still.name, strength: 1 } : null
  }
  for (const p of presets) {
    if (p.keys.length !== keys.length || p.keys.length === 0) continue
    let strength = null
    let ok = true
    for (let i = 0; i < keys.length && ok; i++) {
      const a = keys[i]
      const b = p.keys[i]
      if (a.channel !== b.channel || a.anchor !== b.anchor || !near(a.pos, b.pos)
        || (a.interp ?? 'Linear') !== (b.interp ?? 'Linear')) { ok = false; break }
      const id = layerIdentity(a.channel)
      const d = b.value - id
      if (Math.abs(d) > 1e-9) {
        const s = (a.value - id) / d
        if (strength === null) strength = s
        else if (!near(strength, s)) ok = false
      } else if (!near(a.value, b.value)) {
        ok = false
      }
    }
    if (ok && strength !== null && strength > 0) return { name: p.name, strength }
  }
  return null
}

// ── Formatting ───────────────────────────────────────────────────────────────

/** "Head +120" style label of a key's place, for hints and screen readers. */
export function describeKeyPlace(key) {
  if (key.anchor === 'Body') return `Body ${Math.round(key.pos * 1000) / 10} %`
  if (key.anchor === 'Origin') return `${Math.round(key.pos)} ticks`
  return `${key.anchor} ${Math.round(key.pos * 10) / 10} ticks`
}
