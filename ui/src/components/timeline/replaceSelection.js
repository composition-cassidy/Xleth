// The one "replace the selection" of the arrangement. Every kind is named here,
// so a stale automation clip or envelope point cannot survive a plain click and
// take the next Cut or Delete. Ctrl/Shift-click is what mixes kinds, and it
// writes to the individual setters instead.
export function replaceSelection(setters, { clips, blocks, automation, point = null } = {}) {
  setters.setSelectedClipIds?.(new Set(clips))
  setters.setSelectedBlockIds?.(new Set(blocks))
  setters.setSelectedAutomationClipIds?.(new Set(automation))
  setters.setSelectedAutomationPoint?.(point)
}
