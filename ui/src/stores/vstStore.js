import { create } from 'zustand'
import usePluginLibraryStore from './pluginLibraryStore.js'

// The scanned third-party list in the old getScannedPlugins shape
// ({ id, name, vendor, category, format, filePath, numInputs, numOutputs, hasEditor }),
// for the components that resolve a chain node's pluginId to a name or a vendor
// (EffectDevice, EffectModule, InsertList, FxChainMenuLayer, FxGraphPanel).
//
// P5: a read-only adapter over pluginLibraryStore. The add-effect menus and the
// scan panel that used to live on it are gone (components/plugins/PluginBrowser,
// PluginManager), and so is the audio_getScannedPlugins fallback: the list only
// ever comes from audio_getPluginLibrary.

const useVstStore = create(() => ({
  plugins: usePluginLibraryStore.getState().plugins,
  fetchPlugins: () => usePluginLibraryStore.getState().ensureLoaded(),
}))

usePluginLibraryStore.subscribe((s, prev) => {
  if (s.plugins !== prev.plugins) useVstStore.setState({ plugins: s.plugins })
})

export default useVstStore
