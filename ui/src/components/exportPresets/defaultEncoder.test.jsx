// @vitest-environment jsdom
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, describe, expect, it, vi } from 'vitest'
import YouTubeTab from './YouTubeTab.jsx'
import DiscordTab from './DiscordTab.jsx'
import { defaultExportPresets } from './presets.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let root, host
afterEach(() => { act(() => root.unmount()); host.remove(); delete window.xleth })

async function open(Tab, preset, def) {
  window.xleth = { videoExport: {
    getAvailableEncoders: async () => [
      { name: 'other', displayName: 'Another one' },
      { name: def, displayName: `Name of ${def}` },
    ],
    getDefaultEncoder: async () => def,
    computeDurationSeconds: async () => 10,
  } }
  const onChange = vi.fn()
  host = document.body.appendChild(document.createElement('div'))
  root = createRoot(host)
  await act(async () => {
    root.render(<Tab settings={defaultExportPresets()[preset]} onChange={onChange} running={false} />)
  })
  return onChange
}

describe.each([['YouTube', YouTubeTab, 'youtube'], ['Discord', DiscordTab, 'discord']])('%s tab', (_, Tab, preset) => {
  it('saves the default encoder', async () => {
    expect(await open(Tab, preset, 'h264_nvenc')).toHaveBeenCalledWith({ hwEncoder: 'h264_nvenc' })
  })

  it('shows x264 as the default without saving it as the choice', async () => {
    expect(await open(Tab, preset, 'libx264')).not.toHaveBeenCalled()
    expect(host.textContent).toContain('Name of libx264')
  })
})
