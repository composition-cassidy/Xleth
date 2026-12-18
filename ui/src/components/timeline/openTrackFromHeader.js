import useMixerStore from '../../stores/mixerStore.js'
import { usePanelRegistry } from '../../windowing/registry/PanelRegistry.ts'

/** Track header double-click: select the track's chain; go to the mixer unless Devices is in front. */
export function openTrackFromHeader(trackId) {
  // Devices follows the chain key; the mixer only syncs it from focus while already visible.
  useMixerStore.getState().setSelectedChainKey(String(trackId))
  const { panels, openPanel } = usePanelRegistry.getState()
  const { hidden, collapsed, mode, docked } = panels.devices
  const devicesInFront = !hidden && !collapsed && (mode !== 'docked' || docked.tabActive)
  if (!devicesInFront) openPanel('mixer')
}
