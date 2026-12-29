// Master video rows: one group per master effect, with its Intensity row. Keys
// sit on the timeline (like Track Motion): a keyed effect follows its keys, an
// unkeyed one holds its base Intensity. Every write is ONE 'masterFx' plan
// write (one setMasterFx call), so it is one undo step.

import { propertyById } from '../schema.js'
import {
  INTENSITY_CHANNEL, MASTER_TRACK_ID, masterFxIntensityAt, masterFxLabel, masterFxType,
} from '../../masterFx/masterFxModel.js'
import { clampFor, removeOriginKeyAt, sortInstances, upsertOriginKey } from './common.js'

const NO_KEYS = Object.freeze([])
// See the shortcut note in masterFxModel.js: the Trail opacity property under another label.
const INTENSITY_PROP = Object.freeze({ ...propertyById('trail.opacity'), label: 'Intensity' })
const clampIntensity = clampFor('trail.opacity')

export const MASTER_GONE_BLOCKER = 'This master effect is gone'

const fxOf = (row, data) => (data.masterFx ?? NO_KEYS).find((f) => f.id === row.target?.fxId) ?? null
const write = (row, patch) => ({ kind: 'masterFx', patches: { [row.target.fxId]: patch } })

export const masterFxProvider = {
  id: 'master',

  groups(track, data) {
    if (track.id !== MASTER_TRACK_ID) return []
    const t = `t:${track.id}`
    return (data.masterFx ?? NO_KEYS).map((fx) => {
      const target = { fxId: fx.id }
      return {
        key: `${t}/fx${fx.id}`,
        groupId: 'master',
        label: masterFxLabel(fx) + (fx.enabled ? '' : ' (off)'),
        hint: `${masterFxType(fx.type)?.hint ?? 'Master effect'}. Its Intensity is keyed here`,
        provider: masterFxProvider,
        target,
        children: [{ key: `${t}/fx${fx.id}/intensity`, prop: INTENSITY_PROP, provider: masterFxProvider, target }],
      }
    })
  },

  keys(row, data) {
    const fx = fxOf(row, data)
    if (!fx) return NO_KEYS
    return sortInstances(fx.keys.map((k) => ({
      id: `mx:${fx.id}:${k.pos}`,
      rowKey: row.key,
      tick: k.pos,
      value: k.value,
      interp: k.interp ?? 'Linear',
      bez: k.bez,
      elastic: k.elastic,
      hollow: false,
      ref: { kind: 'masterFx', trackId: MASTER_TRACK_ID, fxId: fx.id, channel: INTENSITY_CHANNEL, pos: k.pos },
      key: k,
    })))
  },

  valueAt(row, data, tick) {
    return masterFxIntensityAt(fxOf(row, data), tick)
  },

  isAnimated(row, data) {
    return (fxOf(row, data)?.keys.length ?? 0) > 0
  },

  editBlocker(row, data) {
    return fxOf(row, data) ? null : MASTER_GONE_BLOCKER
  },

  stopwatchPlan(row, data, tick, on) {
    const fx = fxOf(row, data)
    if (!fx) return []
    const now = masterFxIntensityAt(fx, tick)
    if (on) return [write(row, { keys: upsertOriginKey(fx.keys, { channel: INTENSITY_CHANNEL, pos: tick, value: now }, clampIntensity) })]
    return [write(row, { intensity: clampIntensity(now), keys: [] })]
  },

  valuePlan(row, data, tick, value) {
    const fx = fxOf(row, data)
    if (!fx) return []
    const v = clampIntensity(value)
    if (fx.keys.length > 0) {
      return [write(row, { keys: upsertOriginKey(fx.keys, { channel: INTENSITY_CHANNEL, pos: tick, value: v }, clampIntensity) })]
    }
    return [write(row, { intensity: v })]
  },

  addKeyPlan(row, data, tick) {
    return masterFxProvider.stopwatchPlan(row, data, tick, true)
  },

  removeKeyPlan(row, data, tick) {
    const fx = fxOf(row, data)
    if (!fx) return []
    const next = removeOriginKeyAt(fx.keys, INTENSITY_CHANNEL, Math.round(tick))
    if (next.length === fx.keys.length) return []
    // The last key going: keep the value it held as the base.
    if (next.length === 0) return masterFxProvider.stopwatchPlan(row, data, tick, false)
    return [write(row, { keys: next })]
  },

  hint() {
    return { hint: 'Intensity: how strongly the effect shows over the whole picture. 0 leaves the picture untouched. Keys sit on the timeline', mods: '' }
  },
}

export default masterFxProvider
