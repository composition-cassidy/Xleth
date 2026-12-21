import { create } from 'zustand'
import { timelineEvents } from '../timelineEvents.js'
import { usePanelRegistry } from '../windowing/registry/PanelRegistry'

let didInit = false

const usePianoRollStore = create((set, get) => ({
  patternId: null,
  // The last pattern that was open in the Piano Roll this session. Kept when the Piano Roll
  // is closed (patternId goes null), so reopening its tab shows that pattern again instead
  // of an empty dock (windowing/panels/dockTabFallback.ts). Session only: pattern ids
  // belong to a project, so this is never persisted.
  lastPatternId: null,
  // The pattern block the roll was opened from (double-click on a block), or null when it
  // was opened from the pattern list. Make Unique Copy in the roll splits off this one.
  blockId: null,
  // Make unique copy on that block: { patternId, blockId, fromPatternId, fromBlockId } until the
  // panel switches to the copy (PianoRollPanel), then uniqueOf remembers where it came from.
  follow: null,
  uniqueOf: null,
  activeCenterTab: 'timeline', // 'timeline' | 'piano-roll'
  detached: false,
  // The length a new note gets (PPQ ticks), mirrored from the Piano Roll. The
  // Sampler's audition keys play as a note this long, so a Stretch slot is heard
  // the way it will play. 240 = 1/16, the Piano Roll's own starting length.
  noteTicks: 240,

  // Wires the four timelineEvents handlers that previously lived in AppInner.
  // Idempotent: repeated calls are no-ops (defends against StrictMode remounts).
  init() {
    if (didInit) return
    didInit = true

    timelineEvents.addEventListener('open-piano-roll', (e) => {
      const pid = e.detail?.patternId ?? null
      const registry = usePanelRegistry.getState()
      const panel = registry.panels.pianoRoll
      const shouldOpenFloating = get().detached || (!panel.hidden && panel.mode === 'floating')

      if (pid != null) {
        if (panel.hidden) {
          if (shouldOpenFloating) registry.openPanel('pianoRoll')
          else registry.dockPanel('pianoRoll', 'bottom')
        } else if (panel.mode !== 'floating') {
          registry.focusPanel('pianoRoll')
        }
      }

      const nextPanel = usePanelRegistry.getState().panels.pianoRoll
      const floating = !nextPanel.hidden && nextPanel.mode === 'floating'

      const blockId = Number.isInteger(e.detail?.blockId) ? e.detail.blockId : null
      set(pid != null ? { patternId: pid, lastPatternId: pid, blockId, detached: floating } : { patternId: pid, blockId: null, detached: floating })
      // When the Piano Roll is floating, update its pattern but keep the
      // main window's tab on Timeline — don't yank the user away.
      if (pid != null) set({ activeCenterTab: floating ? 'timeline' : 'piano-roll' })
    })
    timelineEvents.addEventListener('close-piano-roll', () => {
      // "Back to Timeline" — keep patternId, switch tab.
      set({ activeCenterTab: 'timeline' })
    })
    timelineEvents.addEventListener('piano-roll-detach', () => {
      set({ detached: true, activeCenterTab: 'timeline' })
    })
    timelineEvents.addEventListener('piano-roll-dock', () => {
      set({ detached: false, activeCenterTab: 'piano-roll' })
    })

    // Scenario B: panel hidden via F7/togglePanel (keepAliveWhenHidden — panel
    // stays mounted so handleClose never fires). Reset activeCenterTab so the
    // TimelineView gate at TimelineView.jsx:1791 doesn't stay blocked.
    // TODO: remove when central keyboard router replaces activeCenterTab —
    // trigger: when unified keyboard-focus router lands and TimelineView.jsx:1791
    // no longer gates on activeCenterTab.
    usePanelRegistry.subscribe(
      (state) => state.panels.pianoRoll.hidden,
      (hidden) => { if (hidden) set({ activeCenterTab: 'timeline' }) }
    )
  },

  // Picked from a list, not from a block: no one placement is meant.
  setPatternId: (id) => set(id != null ? { patternId: id, lastPatternId: id, blockId: null } : { patternId: id, blockId: null }),
  setActiveCenterTab: (tab) => set({ activeCenterTab: tab }),
  setDetached: (v) => set({ detached: v }),
}))

export default usePianoRollStore
