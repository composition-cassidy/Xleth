import { create } from 'zustand'
import { usePanelRegistry } from '../windowing/registry/PanelRegistry.ts'

/**
 * What the Inspector shows. The arrangement owns selection (TimelineView keeps
 * it as local state for its canvas tools); it publishes the result here so the
 * Inspector, which lives in another panel, can follow it.
 *
 *   selection: null
 *            | { kind: 'track', trackId }
 *            | { kind: 'clip', clipId, trackId }
 *            | { kind: 'multi', noun, count, clipIds? }  several clips (with their ids) / tracks / blocks
 *            | { kind: 'blocks', count }           pattern blocks (no properties of their own)
 *            | { kind: 'blocks', count: 1, blockId, trackId, patternId, regionId }
 *                                                   ONE pattern block: its source is {trackId, regionId}
 *                                                   (the Lens panel's target); ids are null if the pattern has no source yet
 *
 *   clip:        { clip, region, source, track } for a single selected clip, kept
 *                fresh by TimelineView on every clip refresh.
 *   clipActions: the arrangement's own clip setters (same RPCs the clip menu
 *                used; each pushes its own engine undo entry).
 *
 *   pinned:      null, or the selection the Inspector is held on. While pinned
 *                the Inspector keeps showing that item and the arrangement
 *                selection moves freely underneath (shownSelection()).
 *
 * Callers outside the arrangement (the Preview's layer list, the track menu)
 * use requestTrackSelection(): the arrangement applies it to its own selection
 * so the highlighted track header and the Inspector never disagree.
 */
function sameSelection(a, b) {
  if (a === b) return true
  if (!a || !b || a.kind !== b.kind) return false
  return a.trackId === b.trackId && a.clipId === b.clipId && a.count === b.count && a.noun === b.noun
    && a.blockId === b.blockId && a.patternId === b.patternId && a.regionId === b.regionId
    && String(a.clipIds ?? '') === String(b.clipIds ?? '')
}

/** The track a selection is about: a track, a clip's track, a single block's track. Else null. */
export function selectedTrackIdOf(selection) {
  if (!selection) return null
  if (selection.kind === 'track' || selection.kind === 'clip' || selection.kind === 'blocks') {
    return selection.trackId ?? null
  }
  return null
}

/** What the Inspector shows: the pinned item if there is one, else the live selection. */
export function shownSelection(state) {
  return state.pinned ?? state.selection
}

const useInspectorStore = create((set, get) => ({
  selection: null,
  pinned: null,
  clip: null,
  clipActions: null,
  trackSelectRequest: null,

  setSelection: (selection) => {
    if (sameSelection(get().selection, selection)) return
    set({ selection })
  },
  // Pin holds the item on show; toggling again follows the selection again.
  // `shown` is what the Inspector has on screen when that is not the arrangement
  // selection (the source of the picked notes).
  togglePin: (shown) => set((state) => ({ pinned: state.pinned ? null : (shown ?? state.selection) })),
  unpin: () => { if (get().pinned) set({ pinned: null }) },
  setClipContext: (clip) => set({ clip }),
  setClipActions: (clipActions) => set({ clipActions }),

  requestTrackSelection: (trackId) => set((state) => ({
    selection: { kind: 'track', trackId },
    trackSelectRequest: { trackId, seq: (state.trackSelectRequest?.seq ?? 0) + 1 },
  })),
}))

/** Show the Inspector panel (opens or expands it, and focuses it). */
export function revealInspector() {
  usePanelRegistry.getState().openPanel('inspector')
}

/**
 * Pure: derive the Inspector selection from the arrangement's selection sets.
 * Whichever set the user changed last wins; with no change information the
 * order is clips, blocks, tracks.
 */
export function deriveInspectorSelection({
  clipIds, blockIds, trackIds, changed = null, trackIdOfClip = () => null, blockInfo = () => null,
}) {
  const single = (set) => (set && set.size === 1 ? [...set][0] : null)
  const fromClips = () => {
    if (!clipIds?.size) return null
    if (clipIds.size > 1) return { kind: 'multi', noun: 'clips', count: clipIds.size, clipIds: [...clipIds].sort((a, b) => a - b) }
    const clipId = single(clipIds)
    return { kind: 'clip', clipId, trackId: trackIdOfClip(clipId) }
  }
  const fromBlocks = () => {
    if (!blockIds?.size) return null
    if (blockIds.size > 1) return { kind: 'blocks', count: blockIds.size }
    // One block: carry what the Lens panel needs to find its source.
    const blockId = single(blockIds)
    const info = blockInfo(blockId)
    if (!info) return { kind: 'blocks', count: 1 }
    return {
      kind: 'blocks', count: 1, blockId,
      trackId: info.trackId ?? null, patternId: info.patternId ?? null, regionId: info.regionId ?? null,
    }
  }
  const fromTracks = () => {
    if (!trackIds?.size) return null
    if (trackIds.size > 1) return { kind: 'multi', noun: 'tracks', count: trackIds.size }
    return { kind: 'track', trackId: single(trackIds) }
  }
  const order = changed === 'tracks' ? [fromTracks, fromClips, fromBlocks]
    : changed === 'blocks' ? [fromBlocks, fromClips, fromTracks]
    : [fromClips, fromBlocks, fromTracks]
  for (const pick of order) {
    const sel = pick()
    if (sel) return sel
  }
  return null
}

export default useInspectorStore
