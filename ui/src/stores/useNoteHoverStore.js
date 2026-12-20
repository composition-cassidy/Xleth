import { create } from 'zustand'

// The pattern note under the pointer, shared by the Piano Roll and the Reel lane
// so each can mark the other's view of the same note: hover a note in the roll and
// its Reel blocks are outlined in the arrangement, and the other way round.
//
// Keyed like the shared selection (useNoteSelectionStore): note ids are only
// unique inside one pattern, so the hover is { patternId, noteId }. One note at a
// time; null when the pointer is on no note. Both canvases read it at draw time
// and repaint only when it CHANGES (setHover is a no-op otherwise), so moving the
// pointer inside one note costs nothing.
//
// View state, like the selection: not undoable, never crosses the bridge.

const useNoteHoverStore = create((set, get) => ({
  /** { patternId, noteId } | null */
  hover: null,

  /** A null / undefined id on either side clears the hover. */
  setHover(patternId, noteId) {
    const cur = get().hover
    if (patternId == null || noteId == null) {
      if (cur !== null) set({ hover: null })
      return
    }
    if (cur && cur.patternId === patternId && cur.noteId === noteId) return
    set({ hover: { patternId, noteId } })
  },

  /** Clears the hover, or only a hover that belongs to `patternId` (a view going away). */
  clear(patternId) {
    const cur = get().hover
    if (cur === null) return
    if (patternId != null && cur.patternId !== patternId) return
    set({ hover: null })
  },
}))

export default useNoteHoverStore
