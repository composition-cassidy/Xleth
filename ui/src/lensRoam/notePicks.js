// The picked notes of EVERY source at once, for the multi-selection PanCrop panel.
// (One source's notes have the full panel: useSelectedNotes + LensNotePanel.) Each note is
// resolved at its own start with its own source's framing, hit curve and zones, so a value
// typed for all of them gives every note that value on screen.

import { useCallback, useEffect, useRef, useState } from 'react'
import { applyKeyOp, poseKeysOp, resolveNoteLens } from './lensKeyModel.js'
import { notePlacements, noteModeOf, selectedNotesForRegion } from './lensNoteTarget.js'
import { getLensRoam, revertNotesToFollow, setNotesLensKeys } from './lensRoamApi.js'
import { normalizeLens } from './lensRoamModel.js'
import { applySweepLayer, sweepLayerAt } from './roamKeyModel.js'
import { NOTE_EVENTS } from './useLensKeys.js'
import { useRefreshOn } from './useLensRoam.js'

/** The Pattern Track sources behind a note selection: [{ trackId, regionId }], one per pattern that is placed. */
export function sourcesOfPatterns(patterns, blocks) {
  const out = []
  for (const p of patterns) {
    const block = (blocks ?? []).find((b) => b.patternId === p?.id)
    if (!block || p.regionId == null || p.regionId < 0) continue
    if (!out.some((s) => s.regionId === p.regionId)) out.push({ trackId: block.trackId, regionId: p.regionId })
  }
  return out
}

/** @returns {Promise<Array<{patternId, noteId, keys, span, without, resolved}>>} */
export async function loadNotePicks(byPattern) {
  const tl = window.xleth?.timeline
  const ids = Object.keys(byPattern ?? {}).map(Number)
  if (!ids.length) return []
  const [loaded, blocks] = await Promise.all([
    Promise.all(ids.map((id) => tl?.getPattern?.(id))),
    tl?.getPatternBlocks?.(),
  ])
  const patterns = new Map(loaded.filter((p) => p?.id != null).map((p) => [p.id, p]))
  const sources = sourcesOfPatterns(patterns.values(), blocks)
  if (!sources.length) return []
  const res = await getLensRoam({ sources, trackIds: [...new Set(sources.map((s) => s.trackId))] })
  const out = []
  for (const { trackId, regionId } of sources) {
    const src = res?.sources?.find((s) => s.trackId === trackId && s.regionId === regionId)
    if (!src) continue
    const sweep = res.tracks?.find((t) => t.trackId === trackId)?.sweep ?? []
    const own = blocks.filter((b) => b.trackId === trackId)
    for (const { patternId, noteId, note } of selectedNotesForRegion(byPattern, patterns, regionId)) {
      const place = notePlacements(patterns.get(patternId), note, own)[0]
      const keys = note.lensOverride?.keys ?? []
      const at = {
        base: normalizeLens(src.lens), hitKeys: src.hitCurve ?? [], zones: src.zones, mode: noteModeOf(note),
        noteLen: place ? place.end - place.start : note.durationTicks, t: 0,
      }
      const layer = sweepLayerAt(sweep, place?.start ?? 0)
      const full = resolveNoteLens({ ...at, noteKeys: keys })
      out.push({
        patternId, noteId, keys, span: full.span,
        resolved: applySweepLayer(full.resolved, layer),
        without: applySweepLayer(resolveNoteLens({ ...at, noteKeys: [] }).resolved, layer),
      })
    }
  }
  return out
}

/** Give every picked note these framing values at its start, as its own keys. Opacity null = follow again. */
export function setNotePicksFields(picks, patch) {
  const writes = []
  for (const { patternId, noteId, keys, span, without } of picks) {
    const op = patch.opacity === null
      ? { type: 'clear', channel: 'opacity' }
      : poseKeysOp({ pose: patch, without, span, t: 0 })
    const next = applyKeyOp(keys, op)
    if (next) writes.push({ patternId, noteId, keys: next })
  }
  return writes.length ? setNotesLensKeys(writes) : Promise.resolve(null)
}

/** Drop the picked notes' own keys: they play their hit curve again. */
export function resetNotePicks(picks) {
  return picks.length ? revertNotesToFollow(picks.map(({ patternId, noteId }) => ({ patternId, noteId }))) : Promise.resolve(null)
}

/** The picked notes (null while loading), kept current. */
export function useNotePicks(byPattern) {
  const [picks, setPicks] = useState(null)
  const token = useRef(0)
  const load = useCallback(async () => {
    const mine = ++token.current
    let next = []
    try {
      next = await loadNotePicks(byPattern)
    } catch (err) {
      console.error('[PanCrop] picked notes refresh failed:', err?.message ?? err)
    }
    if (mine === token.current) setPicks(next)
  }, [byPattern])
  useEffect(() => { setPicks(null); load() }, [load])
  useRefreshOn(NOTE_EVENTS, load)
  return { picks, reload: load }
}
