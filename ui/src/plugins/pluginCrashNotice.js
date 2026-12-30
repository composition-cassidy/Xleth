// The warning for a plugin that crashes while the project plays. The engine
// bypasses it and carries on, so nothing else would tell the user. A dialog, not
// a toast: the top bar cuts a toast off after a word or two.
import { showConfirm } from '../components/ConfirmDialog.jsx'
import { deviceName } from '../components/devices/deviceNames.js'
import useEffectChainStore from '../stores/effectChainStore.js'
import useMixerStore from '../stores/mixerStore.js'
import useVstStore from '../stores/vstStore.js'
import { subscribe } from '../transportStore.js'

async function warn() {
  const { tracks } = useMixerStore.getState()
  const { fetchChain } = useEffectChainStore.getState()
  const keys = ['master', ...Object.keys(tracks)]
  // Also what puts "crashed" and its Reset button on the plugin's device.
  await Promise.all(keys.map((key) => fetchChain(key)))

  const { chains } = useEffectChainStore.getState()
  const { plugins } = useVstStore.getState()
  const crashed = keys.flatMap((key) => (chains[key] ?? [])
    .filter((fx) => fx.crashed)
    .map((fx) => ({
      key,
      nodeId: fx.nodeId,
      label: `${deviceName(fx, plugins)} on ${key === 'master' ? 'Master' : tracks[key].name}`,
    })))
  if (crashed.length === 0) return

  const reset = await showConfirm({
    title: 'Plugin crashed',
    text: `${crashed.map((fx) => fx.label).join(', ')} crashed and is now bypassed. Everything else keeps playing. Reset turns it back on with its settings.`,
    confirmLabel: 'Reset',
    cancelLabel: 'Leave off',
  })
  if (!reset) return
  for (const { key, nodeId } of crashed) {
    await window.xleth.audio.resetCrashedPlugin(key === 'master' ? -1 : Number(key), nodeId)
    await fetchChain(key)
  }
}

// Returns an unsubscribe function.
export function watchPluginCrashes() {
  let seen = 0
  let queue = Promise.resolve() // one dialog at a time
  return subscribe((state) => {
    const count = state.pluginCrashCount ?? seen
    if (count > seen) queue = queue.then(warn).catch((e) => console.error('[pluginCrashNotice]', e))
    seen = count
  })
}
