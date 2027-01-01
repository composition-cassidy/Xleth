// Copy one clip's PanCrop (its framing and its keys) and paste it onto any
// number of clips, each multi-clip edit ONE undo step.

import { create } from 'zustand'
import { withSharedUndoGroup } from '../components/timeline/undoGroup.js'
import {
  LENS_FIELDS, getLensRoam, resetClipLens, setClipLens, setClipLensKeys, setTrackLens,
} from './lensRoamApi.js'
import { normalizeLens } from './lensRoamModel.js'

const KEY_FIELDS = ['channel', 'anchor', 'pos', 'value', 'interp', 'bez', 'elastic']
const pick = (o, fields) => Object.fromEntries(fields.filter((f) => o?.[f] !== undefined).map((f) => [f, o[f]]))

/**
 * { copied: { lens, keys, label } | null }. `keys` is null when the copy came
 * from a Pattern source (its keys are a hit curve, not clip keys).
 */
export const usePanCropClipboard = create(() => ({ copied: null }))

export function copyPanCrop(lens, keys, label) {
  const copied = { lens: pick(normalizeLens(lens), LENS_FIELDS), keys: keys ? keys.map((k) => pick(k, KEY_FIELDS)) : null, label }
  usePanCropClipboard.setState({ copied })
  return copied
}

/** Copy a clip's PanCrop as the engine has it now. Resolves to the copy, or null. */
export async function copyClipPanCrop(clipId, label = 'a clip') {
  const hit = (await getLensRoam({ clipIds: [clipId] }))?.clips?.[0]
  return hit?.lens ? copyPanCrop(hit.lens, hit.keys ?? [], label) : null
}

const plural = (n) => (n === 1 ? '1 clip' : `${n} clips`)

/** Run `fn` on every clip as one undo step. Resolves to how many clips changed. */
async function onClips(label, clipIds, fn) {
  const ids = [...new Set(clipIds)].filter((id) => id != null)
  if (!ids.length) return 0
  let changed = 0
  await withSharedUndoGroup(`${label} (${plural(ids.length)})`, async () => {
    for (const id of ids) if (await fn(id)) changed++
  })
  return changed
}

const changedAny = (...results) => results.some((r) => r?.changed)

/**
 * Paste the copied PanCrop onto clips: the framing, and the keys when the copy
 * came from a clip (keys sit at ticks from the event start, so they land at the
 * same place in each clip; a key past a shorter clip's end is kept but never reached).
 */
export function pasteClipPanCrop(clipIds, copied = usePanCropClipboard.getState().copied) {
  if (!copied) return Promise.resolve(0)
  return onClips('Paste PanCrop', clipIds, async (id) => changedAny(
    await setClipLens(id, copied.lens),
    copied.keys ? await setClipLensKeys(id, copied.keys) : null,
  ))
}

/** Paste only the framing onto a Pattern source (all its notes). */
export async function pasteSourcePanCrop(trackId, regionId, copied = usePanCropClipboard.getState().copied) {
  if (!copied) return false
  return changedAny(await setTrackLens(trackId, regionId, copied.lens))
}

/** Put a preset's framing on clips. Their keys stay. */
export function applyPanCropPresetToClips(clipIds, preset) {
  if (!preset) return Promise.resolve(0)
  return onClips(`PanCrop: ${preset.label}`, clipIds, async (id) => changedAny(await setClipLens(id, preset.lens)))
}

/** One framing field (or a few) on every clip, in one undo step; each clip's other fields stay its own. */
export function setClipsPanCropFields(clipIds, patch) {
  return onClips('PanCrop', clipIds, async (id) => changedAny(await setClipLens(id, patch)))
}

/** Back to neutral framing, keys removed. */
export function resetClipsPanCrop(clipIds) {
  return onClips('Reset PanCrop', clipIds, async (id) => changedAny(
    await resetClipLens(id),
    await setClipLensKeys(id, []),
  ))
}
