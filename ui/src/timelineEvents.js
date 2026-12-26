/**
 * Shared event bus for timeline data mutations.
 * Dispatch after any write that changes regions or sources so listeners
 * can re-fetch without polling.
 *
 * Events:
 *   'timeline-tracks-changed'   — track added / removed / reordered (mute/solo/visual-only)
 *   'timeline-regions-changed'  — region added / modified / removed
 *   'timeline-sources-changed'  — source imported / removed
 *   'timeline-clips-changed'    — audio clip added / moved / removed
 *   'timeline-clips-list'       — the timeline's clip list after its own edit (detail: { clips }); no refetch needed
 *   'timeline-patterns-changed' — pattern added / updated / removed
 *   'timeline-pattern-blocks-changed' — pattern block added / moved / removed
 *   'timeline-pattern-changed'  — individual pattern notes/settings mutated (detail: { patternId })
 *   'timeline-grid-changed'    — grid, snapshot, or snapshot-cue data mutated
 *   'timeline-automation-changed' — automation lane/clip/envelope added, moved, resized, or removed
 *   'open-piano-roll'           — request to open piano roll (detail: { patternId, blockId })
 *   'close-piano-roll'          — request to close piano roll
 *   'make-unique-pattern-block' — give one block its own copy of its pattern (detail: { blockId })
 *   'open-sampler-settings'     — request to open sampler panel (detail: { patternId })
 *   'close-sampler-settings'    — request to close sampler panel
 *   'piano-roll-detach'         — request to detach piano roll into a floating panel
 *   'piano-roll-dock'           — request to dock floating piano roll back into its tab
 */
export const timelineEvents = new EventTarget()

/**
 * One call per burst: events dispatched back to back run `fn` once, after the last.
 * For a panel that refetches the same data on several of the events above (an undo
 * announces them all).
 */
export function coalesce(fn) {
  let queued = false
  return () => {
    if (queued) return
    queued = true
    queueMicrotask(() => { queued = false; fn() })
  }
}

/**
 * One engine read for a whole burst: callers asking in the same burst share one reply.
 * It starts two microtasks later, so coalesce()d listeners join too, and a call made
 * after it has started begins a new read (nobody gets a list older than their event).
 * The reply is shared: treat it as read-only.
 */
export function shareBurst(read) {
  let pending = null
  return () => {
    pending ??= (async () => {
      await null
      await null
      pending = null
      return read()
    })()
    return pending
  }
}

export const readTracks = shareBurst(() => window.xleth?.timeline?.getTracks?.())
export const readPatterns = shareBurst(() => window.xleth?.timeline?.getAllPatterns?.())
export const readClips = shareBurst(() => window.xleth?.timeline?.getClips?.())
