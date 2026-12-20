import { create } from 'zustand'

const requestListeners = new Set()

/**
 * Called on EVERY focus request, an unchanged id included: the user clicked that
 * track, perhaps again after picking Master in the mixer. Returns an unsubscribe.
 */
export function onTrackFocusRequest(fn) {
  requestListeners.add(fn)
  return () => requestListeners.delete(fn)
}

const useTimelineFocusStore = create((set) => ({
  focusedTrackId: null,
  setFocusedTrackId: (id) => {
    const nextId = id ?? null
    set((state) => (state.focusedTrackId === nextId ? state : { focusedTrackId: nextId }))
    if (nextId !== null) for (const fn of requestListeners) fn(nextId)
  },
}))

export default useTimelineFocusStore
