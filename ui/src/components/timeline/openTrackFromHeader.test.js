import { beforeEach, describe, expect, it, vi } from 'vitest'
import useMixerStore from '../../stores/mixerStore.js'
import { usePanelRegistry } from '../../windowing/registry/PanelRegistry.ts'
import { openTrackFromHeader } from './openTrackFromHeader.js'

const openPanel = vi.fn()
const devices = (tabActive) => usePanelRegistry.setState((s) => ({
  openPanel,
  panels: {
    ...s.panels,
    devices: { ...s.panels.devices, hidden: false, collapsed: false, mode: 'docked', docked: { ...s.panels.devices.docked, tabActive } },
  },
}))

describe('openTrackFromHeader', () => {
  beforeEach(() => openPanel.mockClear())

  it('stays on Devices when its tab is in front', () => {
    devices(true)
    openTrackFromHeader(4)
    expect(useMixerStore.getState().selectedChainKey).toBe('4')
    expect(openPanel).not.toHaveBeenCalled()
  })

  it('opens the mixer when Devices is behind another tab', () => {
    devices(false)
    openTrackFromHeader(5)
    expect(useMixerStore.getState().selectedChainKey).toBe('5')
    expect(openPanel).toHaveBeenCalledWith('mixer')
  })
})
