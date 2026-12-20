import { create } from 'zustand'

// Session-only view state for devices, keyed by `${storeKey}:${nodeId}`. Nothing
// here reaches the engine or the project file: fold, the display view and folded
// sections are how this user is looking at a device, not what it does.
// scrollLeft is keyed by chain ("master" | String(trackId)): where the Devices tab was
// scrolled sideways when that track was last shown.

const useDeviceUiStore = create((set) => ({
  folded: {},
  views: {},
  sections: {},
  scrollLeft: {},

  setFolded: (key, folded) => set((s) => ({ folded: { ...s.folded, [key]: !!folded } })),
  /** Fold or unfold several devices in one update ("Fold all"). */
  setFoldedMany: (keys, folded) => set((s) => {
    const next = { ...s.folded }
    keys.forEach((key) => { next[key] = !!folded })
    return { folded: next }
  }),
  setScrollLeft: (chainKey, left) => set((s) => (
    (s.scrollLeft[chainKey] ?? 0) === left ? s : { scrollLeft: { ...s.scrollLeft, [chainKey]: left } }
  )),
  setView: (key, view) => set((s) => ({ views: { ...s.views, [key]: view } })),
  setSectionFolded: (key, section, folded) => set((s) => ({
    sections: { ...s.sections, [`${key}:${section}`]: !!folded },
  })),
}))

export const deviceKey = (storeKey, nodeId) => `${storeKey}:${nodeId}`

export default useDeviceUiStore
