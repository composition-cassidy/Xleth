// Master video channel: effects over the whole picture, each with an Intensity
// (0 = picture untouched, 1 = full) that is keyed on the timeline like any
// Track Motion channel. Engine side: MasterFx in model/TimelineTypes.h.
//
// An effect here is { id, enabled, type, intensity, keys, ...settings }. `keys`
// are Motion view keys ({ channel, pos, value, interp, bez?, elastic? }).
// shortcut: Intensity keys reuse the Trail opacity key shape and schema property
// (0..1, shown as percent); give Intensity its own schema entry when its range or unit differs.

import { OPACITY_CHANNEL, opacityKeysFromWire, opacityKeysToWire } from '../motion/cloneMotion.js'
import { valueAtEvent } from '../lensRoam/lensKeyModel.js'

/** The Motion view row that owns the master effects. Never sent to the engine. */
export const MASTER_TRACK_ID = -1000
export const MASTER_TRACK = Object.freeze({ id: MASTER_TRACK_ID, name: 'Master video', type: 'Master' })
export const INTENSITY_CHANNEL = OPACITY_CHANNEL

const SEED = { field: 'effectSeed', label: 'Seed', unit: '', min: 0, max: 65535, step: 1, def: 0 }

/** The effects the engine draws on one picture, and the settings each reads (engine ranges). */
export const MASTER_FX_TYPES = Object.freeze([
  { type: 'blurThrough', label: 'Blur', hint: 'Blurs the whole picture along one direction', settings: [
    { field: 'blurRadiusPx', label: 'Radius', unit: 'px', min: 0, max: 48, step: 1, def: 16 },
    { field: 'geomAngleDeg', label: 'Angle', unit: '°', min: 0, max: 360, step: 1, def: 0 },
  ] },
  { type: 'pixelate', label: 'Pixelate', hint: 'Breaks the whole picture into blocks', settings: [
    { field: 'pixelateMaxBlockPx', label: 'Block size', unit: 'px', min: 1, max: 128, step: 1, def: 32 },
  ] },
  { type: 'glitch', label: 'Glitch', hint: 'Jumps slices sideways and splits the colours, stepping every 1/32 note', settings: [
    { field: 'glitchIntensity', label: 'Amount', unit: '', min: 0, max: 1, step: 0.01, def: 0.65 },
    { field: 'glitchBlockPx', label: 'Slice height', unit: 'px', min: 4, max: 128, step: 1, def: 24 },
    SEED,
  ] },
  { type: 'displacement', label: 'Displace', hint: 'Warps the whole picture into a ghosted double', settings: [
    { field: 'displacementAmount', label: 'Amount', unit: '', min: 0, max: 0.2, step: 0.005, def: 0.06 },
    { field: 'displacementScale', label: 'Detail', unit: '', min: 1, max: 24, step: 0.5, def: 6 },
    SEED,
  ] },
  { type: 'zoom', label: 'Zoom', hint: 'Pushes the whole picture in', settings: [
    { field: 'zoomAmount', label: 'Amount', unit: '', min: 0, max: 0.3, step: 0.01, def: 0.12 },
  ] },
  { type: 'outThenIn', label: 'Dip to black', hint: 'Fades the whole picture to black', settings: [] },
])

const BY_TYPE = new Map(MASTER_FX_TYPES.map((t) => [t.type, t]))
export const masterFxType = (type) => BY_TYPE.get(type) ?? null
export const masterFxLabel = (fx) => BY_TYPE.get(fx?.type)?.label ?? 'Effect'

const fin = (v) => typeof v === 'number' && Number.isFinite(v)
const clamp = (v, lo, hi) => Math.min(hi, Math.max(lo, v))

/** The engine's list -> the list the UI holds. Entries of an unknown type are dropped. */
export function masterFxFromWire(list) {
  const out = []
  for (const w of Array.isArray(list) ? list : []) {
    const def = BY_TYPE.get(w?.type)
    if (!def) continue
    const fx = {
      id: Number.isInteger(w.id) ? w.id : 0,
      enabled: w.enabled !== false,
      type: w.type,
      intensity: fin(w.intensity) ? clamp(w.intensity, 0, 1) : 0,
      keys: opacityKeysFromWire(w.keys),
    }
    for (const s of def.settings) fx[s.field] = fin(w[s.field]) ? clamp(w[s.field], s.min, s.max) : s.def
    out.push(fx)
  }
  return out
}

/** The UI's list -> what timeline.setMasterFx takes. */
export function masterFxToWire(list) {
  return (list ?? []).filter((fx) => BY_TYPE.has(fx?.type)).map((fx) => {
    const w = {
      enabled: fx.enabled !== false,
      type: fx.type,
      intensity: fin(fx.intensity) ? clamp(fx.intensity, 0, 1) : 0,
      keys: opacityKeysToWire(fx.keys),
    }
    if (Number.isInteger(fx.id) && fx.id > 0) w.id = fx.id
    for (const s of BY_TYPE.get(fx.type).settings) if (fin(fx[s.field])) w[s.field] = clamp(fx[s.field], s.min, s.max)
    return w
  })
}

/** A new effect of `type`, at full Intensity so adding one shows at once. */
export function newMasterFx(type) {
  const def = BY_TYPE.get(type)
  if (!def) return null
  const fx = { id: 0, enabled: true, type, intensity: 1, keys: [] }
  for (const s of def.settings) fx[s.field] = s.def
  return fx
}

/** An effect's Intensity at a timeline tick: its keys (the engine's evaluator) or its base. */
export function masterFxIntensityAt(fx, tick) {
  if (!fx) return null
  const keys = fx.keys ?? []
  return keys.length > 0 ? clamp(valueAtEvent(keys, tick, fx.intensity), 0, 1) : fx.intensity
}

/** The list with `patches` ({ [fxId]: fields }) laid over the effects they name. */
export function patchMasterFx(list, patches) {
  return (list ?? []).map((fx) => (patches && patches[fx.id] ? { ...fx, ...patches[fx.id] } : fx))
}
