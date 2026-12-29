// Roam keyframes: the renderer-side model behind the Roam key lane, the viewer's
// motion path and Auto-key (docs/XLETH_LENS_ROAM_SPEC.md, phase P10).
//
// Pure arithmetic, no React, no IPC. Roam keys are ABSOLUTE and timeline-absolute:
// a keyed channel follows its keys (before the first key it holds the first
// value, after the last key the last), an unkeyed channel holds the track's base.
// That is the engine's rule (LensRoamSnapshot::roamAt), and the evaluator here is a
// literal port of it (lensKeyModel.valueAtEvent), used ONLY to draw the lane and
// the motion path and to place the viewer handles at the playhead. The engine stays
// the one evaluator of what is rendered.
//
// Key shape (the wire format of getLensRoam / setTrackRoamKeys):
//   { channel: 'offsetX'|'offsetY'|'scale'|'rotationDeg', anchor: 'Origin',
//     pos: timeline ticks (960 PPQ), value, interp: 'Hold'|'Linear'|'EaseOut'|'Bezier'|'Elastic',
//     bez?: [x1, y1, x2, y2] (Bezier only), elastic?: [amplitude, period] (Elastic only) }
// `interp` shapes the segment LEAVING a key (the last key's is never read).

import {
  BEZIER_PRESETS, DEFAULT_BEZ, INTERPS, ZOOM_FLOOR, applyKeyOp, bezierHandlePoints, curveSamples, dragBezierHandle,
  interpOp, keyEquals, keysOfChannel, makeKey, sanitizeBez, segmentEase, sortEventKeys, valueAtEvent,
} from './lensKeyModel.js'
import { clampValue } from '../motion/schema.js'
import { SCALE_MAX, SCALE_MIN, roamQuad } from './lensRoamModel.js'

export {
  BEZIER_PRESETS, DEFAULT_BEZ, INTERPS, applyKeyOp, bezierHandlePoints, dragBezierHandle, interpOp, keyEquals,
  keysOfChannel, makeKey, sanitizeBez, segmentEase,
}

export const TICKS_PER_BEAT = 960
export const BEATS_PER_BAR = 4
export const TICKS_PER_BAR = TICKS_PER_BEAT * BEATS_PER_BAR

export const ROAM_CHANNELS = ['offsetX', 'offsetY', 'scale', 'rotationDeg', 'scaleY', 'cropLeft', 'cropRight', 'cropTop', 'cropBottom', 'opacity']
export const ROAM_CHANNEL_LABELS = {
  offsetX: 'Position X', offsetY: 'Position Y', scale: 'Size', rotationDeg: 'Rotate',
  scaleY: 'Height', cropLeft: 'Crop left', cropRight: 'Crop right', cropTop: 'Crop top', cropBottom: 'Crop bottom', opacity: 'Opacity',
}
export const ROAM_CHANNEL_OPTIONS = ROAM_CHANNELS.map((c) => ({ value: c, label: ROAM_CHANNEL_LABELS[c] }))

// The Sweep lane (P11) is this same lane over the LENS channels: a track's
// timeline-absolute Lens offset. A Sweep key is a LAYER on the framing, not an
// absolute value: zoom multiplies, centre and rotation add, and an unkeyed channel
// is the layer identity (x1, +0, +0). The lane code is shared, so the model knows
// both channel families; `rotationDeg` means the same in both.
export const SWEEP_CHANNELS = ['zoom', 'centerX', 'centerY', 'rotationDeg']
export const SWEEP_CHANNEL_LABELS = {
  zoom: 'Zoom', centerX: 'Center X', centerY: 'Center Y', rotationDeg: 'Rotate',
}
export const SWEEP_CHANNEL_OPTIONS = SWEEP_CHANNELS.map((c) => ({ value: c, label: SWEEP_CHANNEL_LABELS[c] }))

/** A multiplier channel (identity 1, drawn on a log lane): Roam's scale, Sweep's zoom. */
export const isMultiplierChannel = (channel) => channel === 'scale' || channel === 'scaleY' || channel === 'zoom'

// The most a key may hold. The engine accepts any finite number (a scale > 0). A
// cell can leave the picture from the far corner of an 8 x 8 grid, so offsets reach
// eight cells. Rotation and the Sweep centre offsets are unbounded.
export const KEY_LIMITS = {
  offsetX: [-8, 8],
  offsetY: [-8, 8],
  scale: [SCALE_MIN, SCALE_MAX],
  scaleY: [SCALE_MIN, SCALE_MAX],
  cropLeft: [0, 0.99],
  cropRight: [0, 0.99],
  cropTop: [0, 0.99],
  cropBottom: [0, 0.99],
  opacity: [0, 1],
  rotationDeg: [-Infinity, Infinity],
  // Sweep layers (source-normalized centre offsets, a zoom multiplier).
  zoom: [SCALE_MIN, SCALE_MAX],
  centerX: [-Infinity, Infinity],
  centerY: [-Infinity, Infinity],
}

const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v))
const ROAM_FIELD_SET = new Set(ROAM_CHANNELS)

/** The identity of a channel: where the cell sits with no Roam. */
export const roamIdentityOf = (channel) => (isMultiplierChannel(channel) || channel === 'opacity' ? 1 : 0)

export function clampKeyValue(channel, value) {
  const [lo, hi] = KEY_LIMITS[channel] ?? [-Infinity, Infinity]
  if (!Number.isFinite(value)) return roamIdentityOf(channel)
  return clamp(value, lo, hi)
}

// ── Evaluation (LensRoamSnapshot::roamAt) ────────────────────────────────────

/** Per-channel keys, each sorted by position (stable, like the engine's compile). */
export function compileRoamKeys(keys) {
  const out = {}
  for (const ch of ROAM_CHANNELS) out[ch] = sortEventKeys(keysOfChannel(keys, ch))
  return out
}

/** The track's Roam at a timeline tick: keyed channels follow their keys, the rest hold `base`. */
export function resolveRoamAt(base, keys, tick, compiled = null) {
  const b = base ?? {}
  if (!keys || keys.length === 0) return { ...b }
  const c = compiled ?? compileRoamKeys(keys)
  const out = { ...b }
  for (const ch of ROAM_CHANNELS) {
    // Clamped like the engine's roamAt: an overshoot never takes a size to 0 or opacity past 1.
    if (c[ch].length > 0) out[ch] = clampValue(`roam.${ch}`, valueAtEvent(c[ch], tick, b[ch] ?? roamIdentityOf(ch)))
  }
  // A linked cell never reads Scale Y (nor its keys): its height IS its scale.
  if (out.scaleLinked !== false) out.scaleY = out.scale
  return out
}

/** Which channels have at least one key. */
export function keyedChannels(keys) {
  const set = new Set()
  for (const k of keys ?? []) if (ROAM_FIELD_SET.has(k.channel)) set.add(k.channel)
  return set
}

// ── Sweep layer (LensRoamSnapshot::applySweep) ───────────────────────────────

/**
 * A track's Sweep LAYER at a timeline tick: { zoom, centerX, centerY, rotationDeg },
 * or null when it has no keys (it adds nothing). A keyed channel follows its keys
 * (holding the first value before and the last after, like every key lane); an
 * unkeyed one is the layer identity (x1, +0, +0). Display only: the engine is the
 * one evaluator of what renders.
 */
export function sweepLayerAt(keys, tick) {
  if (!keys || keys.length === 0) return null
  const out = {}
  for (const ch of SWEEP_CHANNELS) {
    const ck = sortEventKeys(keysOfChannel(keys, ch))
    out[ch] = ck.length > 0 ? valueAtEvent(ck, tick, roamIdentityOf(ch)) : roamIdentityOf(ch)
  }
  return out
}

/** A resolved Lens with the Sweep layer applied: zoom multiplies; centre and rotation add. */
export function applySweepLayer(lensValue, layer) {
  if (!layer) return lensValue
  return {
    ...lensValue,
    zoom: Math.max(ZOOM_FLOOR, lensValue.zoom * layer.zoom),
    centerX: lensValue.centerX + layer.centerX,
    centerY: lensValue.centerY + layer.centerY,
    rotationDeg: lensValue.rotationDeg + layer.rotationDeg,
  }
}

// ── Time ─────────────────────────────────────────────────────────────────────

/** 1-based "bar.beat.ticks" of a timeline tick, 4/4: 3840.1.0 would be bar 2. */
export function barBeatOf(tick) {
  const t = Math.max(0, Math.round(tick))
  const bar = Math.floor(t / TICKS_PER_BAR) + 1
  const inBar = t % TICKS_PER_BAR
  const beat = Math.floor(inBar / TICKS_PER_BEAT) + 1
  const ticks = inBar % TICKS_PER_BEAT
  return { bar, beat, ticks }
}

export function formatBarBeat(tick) {
  const { bar, beat, ticks } = barBeatOf(tick)
  return `${bar}.${beat}.${ticks}`
}

// ── Key edits (pure; every result is a new array) ────────────────────────────

const SAME_TICK = 0.5

/** Index of the key of `channel` at `pos` (within half a tick), else -1. */
export function keyIndexAt(keys, channel, pos) {
  return keys.findIndex((k) => k.channel === channel && Math.abs(k.pos - pos) < SAME_TICK)
}

/** Set `channel`'s value at `pos`: updates the key there, or adds one. */
export function upsertKey(keys, { channel, pos, value, interp }) {
  const p = Math.max(0, Math.round(pos))
  const v = clampKeyValue(channel, value)
  const i = keyIndexAt(keys, channel, p)
  if (i < 0) return [...keys, makeKey({ channel, anchor: 'Origin', pos: p, value: v, interp: interp ?? 'Linear' })]
  const next = makeKey({ ...keys[i], value: v, interp: interp ?? keys[i].interp })
  if (keyEquals(next, keys[i])) return keys
  return keys.map((k, j) => (j === i ? next : k))
}

/**
 * Move one key to (pos, value). A key may not land on another key of its channel
 * (two keys on one tick are ambiguous: the engine takes the later one), so it is
 * pushed one tick on, in the direction it was moving.
 */
export function moveKey(keys, match, { pos, value }) {
  const i = keys.findIndex((k) => keyEquals(k, match))
  if (i < 0) return keys
  const dir = pos >= match.pos ? 1 : -1
  let p = Math.max(0, Math.round(pos))
  const taken = (q) => keys.some((k, j) => j !== i && k.channel === match.channel && Math.abs(k.pos - q) < SAME_TICK)
  while (taken(p)) p += dir
  if (p < 0) p = 0
  while (taken(p)) p += 1
  const next = makeKey({ ...keys[i], pos: p, value: clampKeyValue(match.channel, value) })
  if (keyEquals(next, keys[i])) return keys
  return keys.map((k, j) => (j === i ? next : k))
}

// ── Multi-selection (a set of key addresses across lanes and tracks) ─────────
// A key is addressed the way the lane already addresses its one selected key:
// { trackId, channel, pos }. Positions are whole ticks, so half a tick is "same".

export const sameKeyRef = (a, b) => !!a && !!b
  && a.trackId === b.trackId && a.channel === b.channel && Math.abs(a.pos - b.pos) < SAME_TICK

/** The keys of one track's list that `refs` address, in list order. */
export function keysForRefs(keys, refs, trackId) {
  const mine = (refs ?? []).filter((r) => r.trackId === trackId)
  if (mine.length === 0) return []
  return (keys ?? []).filter((k) => mine.some((r) => r.channel === k.channel && Math.abs(r.pos - k.pos) < SAME_TICK))
}

/**
 * Give every addressed key of one track the interp `interp` (`shape`: a Bezier
 * preset's handles or Elastic settings, see curvePatch). Returns the new list, or `keys` itself when nothing changed.
 */
export function setInterpForRefs(keys, refs, trackId, interp, shape = null) {
  const hit = keysForRefs(keys, refs, trackId)
  if (hit.length === 0) return keys
  return applyKeyOp(keys, interpOp(hit, interp, shape)) ?? keys
}

// ── Auto-key and the edit router ─────────────────────────────────────────────

/** Split a Roam patch into its animatable channels and everything else (bounds, layer). */
export function splitRoamPatch(patch) {
  const channels = {}
  const other = {}
  for (const [k, v] of Object.entries(patch ?? {})) {
    if (ROAM_FIELD_SET.has(k)) channels[k] = v
    else other[k] = v
  }
  return { channels, other }
}

const EPS = 1e-6

/**
 * What a gesture on the cell should do, given the track's keys.
 *
 *   patch      the fields the gesture changed (a Roam patch: offsetX, scale, ...)
 *   tick       the playhead, in timeline ticks
 *   autoKey    Auto-key on: write keys at the playhead instead of the base
 *
 * Returns one of
 *   { kind: 'none' }                         nothing to do (no change)
 *   { kind: 'base', patch }                  an unkeyed gesture: the static base, as before
 *   { kind: 'keys', keys }                   the whole new key list (ONE setTrackRoamKeys)
 *   { kind: 'blocked', channels }            a keyed channel edited with Auto-key off: the
 *                                            base would be ignored, so the edit is refused
 *
 * Auto-key writes one key per changed channel at `tick`. The FIRST key on a
 * channel that had none also drops a rest key, holding the value the cell had,
 * `restTicks` earlier (clamped to tick 0): the cell then glides from where it was
 * instead of being displaced for the whole timeline before the playhead.
 */
export function planRoamEdit({ base, keys, patch, tick, autoKey, restTicks = TICKS_PER_BAR }) {
  const { channels, other } = splitRoamPatch(patch)
  const changedChannels = Object.keys(channels)
  const hasOther = Object.keys(other).length > 0
  if (changedChannels.length === 0) return hasOther ? { kind: 'base', patch: other } : { kind: 'none' }

  const at = Math.max(0, Math.round(tick))
  const keyed = keyedChannels(keys)
  if (!autoKey) {
    const hit = changedChannels.filter((c) => keyed.has(c))
    if (hit.length > 0) return { kind: 'blocked', channels: hit }
    // Unkeyed and Auto-key off: exactly the static edit it always was (the engine
    // skips the command when nothing changes).
    return { kind: 'base', patch: { ...channels, ...other } }
  }

  const now = resolveRoamAt(base, keys, at)
  let next = keys ?? []
  for (const ch of changedChannels) {
    const value = clampKeyValue(ch, channels[ch])
    const had = keyed.has(ch)
    if (!had) {
      if (Math.abs(value - now[ch]) <= EPS) continue     // nothing to animate
      const restTick = Math.max(0, at - Math.max(0, Math.round(restTicks)))
      if (restTick < at) next = upsertKey(next, { channel: ch, pos: restTick, value: now[ch], interp: 'Linear' })
    } else if (Math.abs(value - now[ch]) <= EPS && keyIndexAt(next, ch, at) < 0) {
      continue                                           // already there; do not add a redundant key
    }
    next = upsertKey(next, { channel: ch, pos: at, value })
  }
  if (next === keys || sameKeys(next, keys)) return hasOther ? { kind: 'base', patch: other } : { kind: 'none' }
  return { kind: 'keys', keys: next, ...(hasOther ? { basePatch: other } : {}) }
}

export function sameKeys(a, b) {
  if (a === b) return true
  if (!a || !b || a.length !== b.length) return false
  return a.every((k, i) => keyEquals(k, b[i]))
}

/** The value of `channel` a "key at the playhead" button writes: what the cell is doing now. */
export function keyAtPlayhead(keys, base, channel, tick) {
  const at = Math.max(0, Math.round(tick))
  const now = resolveRoamAt(base, keys, at)[channel]
  return upsertKey(keys ?? [], { channel, pos: at, value: now })
}

// ── Motion path (the viewer's dotted line through the key positions) ─────────

/**
 * Ticks where the cell's POSITION has a key (an offsetX or offsetY key), sorted,
 * de-duplicated. These are the dots.
 */
export function positionKeyTicks(keys) {
  const set = new Set()
  for (const k of keys ?? []) if (k.channel === 'offsetX' || k.channel === 'offsetY') set.add(Math.round(k.pos))
  return [...set].sort((a, b) => a - b)
}

/**
 * The path of the cell's centre, canvas-UV.
 *   dots  one per position-key tick: { tick, x, y }
 *   line  the centre sampled between the first and last dot (so Hold's step and
 *         EaseOut's curve show), `steps` samples per segment, more in an Elastic one
 * Empty when there are no position keys or the track has no cell.
 */
export function roamMotionPath(base, keys, geo, steps = 24) {
  const out = { dots: [], line: [] }
  if (!geo || !keys || keys.length === 0) return out
  const ticks = positionKeyTicks(keys)
  if (ticks.length === 0) return out
  const compiled = compileRoamKeys(keys)
  // The key whose segment of `ch` covers tick `t` decides how finely it is sampled.
  const samplesAt = (ch, t) => curveSamples(compiled[ch].findLast((k) => k.pos <= t) ?? {}, Math.max(2, steps))
  const centreAt = (t) => roamQuad(resolveRoamAt(base, keys, t, compiled), geo).center
  for (const t of ticks) out.dots.push({ tick: t, ...centreAt(t) })
  if (ticks.length > 1) {
    for (let i = 0; i + 1 < ticks.length; i++) {
      const a = ticks[i]
      const b = ticks[i + 1]
      const n = Math.max(samplesAt('offsetX', a), samplesAt('offsetY', a))
      for (let s = i === 0 ? 0 : 1; s <= n; s++) {
        const t = s === n ? b : a + ((b - a) * s) / n
        out.line.push(centreAt(t))
      }
    }
  }
  return out
}

/** The offset that puts the cell's centre at canvas-UV (u, v). Inverse of roamQuad's centre. */
export function offsetForCenter(geo, u, v) {
  return {
    offsetX: (u - geo.home.x - geo.home.w * 0.5) / geo.unit.w,
    offsetY: (v - geo.home.y - geo.home.h * 0.5) / geo.unit.h,
  }
}
