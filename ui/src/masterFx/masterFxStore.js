// The master video channel as the UI holds it. One list, fetched from the
// engine and replaced by every write's post-state. Each commit is ONE engine
// undo step (timeline.setMasterFx swaps the whole list).

import { useEffect } from 'react'
import { create } from 'zustand'
import { timelineEvents } from '../timelineEvents.js'
import { REFRESH_EVENTS } from '../lensRoam/useLensRoam.js'
import { masterFxFromWire, masterFxToWire, patchMasterFx } from './masterFxModel.js'

const TAG = '[MasterFx]'
const EMPTY = Object.freeze([])

export const useMasterFxStore = create((set, get) => ({
  list: EMPTY,

  async refresh() {
    const fn = window.xleth?.timeline?.getMasterFx
    if (typeof fn !== 'function') return
    try {
      const res = await fn()
      if (Array.isArray(res)) set({ list: res.length ? masterFxFromWire(res) : EMPTY })
    } catch (err) {
      console.error(`${TAG} refresh failed:`, err?.message ?? err)
    }
  },

  /** Replace the whole list. Resolves to { changed, masterFx } or null when the write failed. */
  async commit(next) {
    const fn = window.xleth?.timeline?.setMasterFx
    if (typeof fn !== 'function') {
      console.warn(`${TAG} timeline.setMasterFx is unavailable; nothing sent`)
      return null
    }
    try {
      const res = await fn(masterFxToWire(next))
      const list = masterFxFromWire(res)
      set({ list: list.length ? list : EMPTY })
      return { changed: true, masterFx: list }
    } catch (err) {
      console.error(`${TAG} setMasterFx failed:`, err?.message ?? err)
      get().refresh()
      return null
    }
  },

  /** Lay { [fxId]: fields } over the current list and commit it. */
  patch(patches) {
    return get().commit(patchMasterFx(get().list, patches))
  },
}))

/** The list, kept in step with project load, undo and redo. */
export function useMasterFx() {
  const list = useMasterFxStore((s) => s.list)
  useEffect(() => {
    const on = () => useMasterFxStore.getState().refresh()
    on()
    REFRESH_EVENTS.forEach((e) => timelineEvents.addEventListener(e, on))
    const offLoad = window.xleth?.onProjectLoaded?.(on)
    return () => {
      REFRESH_EVENTS.forEach((e) => timelineEvents.removeEventListener(e, on))
      if (typeof offLoad === 'function') offLoad()
    }
  }, [])
  return list
}
