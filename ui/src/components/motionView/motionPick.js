// Clips and notes picked in Motion view: one selection over both, so a box across Clip
// tracks and Reel rows edits everything it caught. Pure.

function combine(current, ids, mode) {
  if (mode === 'replace') return new Set(ids)
  const out = new Set(current)
  for (const id of ids) {
    if (mode === 'toggle' && out.has(id)) out.delete(id)
    else out.add(id)
  }
  return out
}

/**
 * The selection after picking `items` with `mode` ('replace' | 'add' | 'toggle').
 * current = { clips: Set<clipId>, notes: { [patternId]: Set<noteId> } };
 * items = { clips?: clipId[], notes?: { [patternId]: Iterable<noteId> } }.
 */
export function combinePicks(current, { clips = [], notes = {} }, mode) {
  const patterns = mode === 'replace' ? Object.keys(notes) : new Set([...Object.keys(current.notes), ...Object.keys(notes)])
  const byPattern = {}
  for (const id of patterns) byPattern[id] = combine(current.notes[id], notes[id] ?? [], mode)
  return { clips: combine(current.clips, clips, mode), notes: byPattern }
}
