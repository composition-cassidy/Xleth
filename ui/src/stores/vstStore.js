import { create } from 'zustand'
import usePluginLibraryStore, { toLegacyFailureList, toLegacyPluginList } from './pluginLibraryStore.js'

// Shared state for the plugin system (VST3 + VST2):
// - scanned plugin list (shared between EffectChainPanel submenus and VstBrowser)
// - scan progress (polled by ScanProgressBar)
// - browser panel visibility + which chain double-click targets
//
// P4: reads through pluginLibraryStore (audio_getPluginLibrary) and maps the
// entries to the old getScannedPlugins shape, so every consumer sees exactly
// the list it saw before. The deprecated JSON-string RPCs stay as the fallback
// when the library call is unavailable. P5 removes this store.

const useVstStore = create((set) => ({
  plugins:      [],   // [{ id, name, vendor, category, format, filePath, numInputs, numOutputs, hasEditor }]
  failedPlugins: [],  // persisted scan failures: [{ filePath, path, format, reason, fileTime, firstSeen, lastAttempt, attempts }]
  browserOpen:  false,
  browserStoreKey: null,  // storeKey ('master' | '0' | '1' | ...) for double-click add

  fetchPlugins: async () => {
    if (await usePluginLibraryStore.getState().load()) {
      set({ plugins: toLegacyPluginList(usePluginLibraryStore.getState().entries) })
      return
    }
    try {
      const raw = await window.xleth?.audio?.getScannedPlugins?.()
      if (!raw) return
      const list = JSON.parse(raw)
      set({ plugins: Array.isArray(list) ? list : [] })
    } catch (err) {
      // An invalid payload or a missing RPC used to vanish here as an empty
      // menu. Keep the current list, but say why.
      console.error('[PluginLib] getScannedPlugins failed', err)
    }
  },

  fetchFailed: async () => {
    if (await usePluginLibraryStore.getState().load()) {
      set({ failedPlugins: toLegacyFailureList(usePluginLibraryStore.getState().failures) })
      return
    }
    try {
      const raw = await window.xleth?.audio?.getFailedPlugins?.()
      if (!raw) return
      const list = JSON.parse(raw)
      set({ failedPlugins: Array.isArray(list) ? list : [] })
    } catch (err) {
      console.error('[PluginLib] getFailedPlugins failed', err)
    }
  },

  openBrowser:  (storeKey = null) => set({ browserOpen: true, browserStoreKey: storeKey }),
  closeBrowser: ()                => set({ browserOpen: false }),
}))

export default useVstStore
