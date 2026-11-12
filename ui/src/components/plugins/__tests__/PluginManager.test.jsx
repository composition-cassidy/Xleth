/**
 * @vitest-environment jsdom
 *
 * PluginManager (P5, Settings > Plugins). Mounts the REAL component against a
 * stubbed window.xleth and asserts on the IPC payloads:
 *   - search folders are engine-owned per format (the P1 localStorage migration
 *     moved here from the deleted VstBrowser), and a refusal shows inline;
 *   - scans carry a mode and no paths;
 *   - Problems groups by meaning: Misbehaved (retry), Can't load (no retry
 *     except unreadable, 32-bit says so), Quarantined (Allow again).
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import PluginManager from '../PluginManager.jsx'
import usePluginLibraryStore from '../../../stores/pluginLibraryStore.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const KEY = 'xleth.vstSearchPaths'
let container
let root
let audio
let engineUser

const flush = async () => {
  for (let i = 0; i < 6; i++) await act(async () => { await Promise.resolve() })
}

const LIB = () => ({
  entries: [],
  failures: [
    { format: 'VST', path: 'C:\VST\Old32.dll', reason: 'not-64bit', attempts: 1 },
    { format: 'VST3', path: 'C:\VST3\Locked.vst3', reason: 'unreadable', attempts: 1 },
    { format: 'VST3', path: 'C:\VST3\Crashy.vst3', reason: 'crash', attempts: 2 },
    { format: 'VST3', path: 'C:\VST3\Slow.vst3', reason: 'timeout', attempts: 1 },
  ],
  quarantined: [
    { format: 'VST3', uniqueId: 'e783521a', deprecatedUid: '5923c135', name: 'BadOnCreate', vendor: 'Xleth Test', phase: 'instantiate', context: 'insert', crashes: 1 },
  ],
})

beforeEach(() => {
  engineUser = ['D:\Engine\VST3']
  audio = {
    getPluginLibrary: vi.fn(async () => LIB()),
    getScanProgress: vi.fn(async () => ({ scanning: false, done: 0, total: 0 })),
    getPluginSearchPaths: vi.fn(async () => ({
      VST3: { defaults: ['C:\Program Files\Common Files\VST3'], user: [...engineUser], useDefaults: true },
      VST: { defaults: ['C:\Program Files\VSTPlugins'], user: [], useDefaults: true },
    })),
    setPluginSearchPaths: vi.fn(async (_fmt, user) => { engineUser = [...user]; return { ok: true } }),
    scanPlugins: vi.fn(async () => ({ ok: true })),
    retryFailedPlugins: vi.fn(async () => ({ ok: true, removed: 1 })),
    unquarantinePlugin: vi.fn(async () => ({ ok: true, removed: true, resolved: 0, failed: 0 })),
  }
  window.xleth = { audio, pluginLibrary: { getLibraryMeta: vi.fn(async () => null) } }
  localStorage.clear()
  usePluginLibraryStore.setState({ status: 'idle' })
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})

afterEach(() => {
  act(() => root.unmount())
  container.remove()
  delete window.xleth
  localStorage.clear()
})

const button = (re) => [...container.querySelectorAll('button')].find((b) => re.test(b.textContent))

describe('PluginManager folders', () => {
  it('shows every registered format, VST as VST2, with defaults read-only', async () => {
    await act(async () => { root.render(<PluginManager />) })
    await flush()
    expect(container.textContent).toContain('VST3')
    expect(container.textContent).toContain('VST2')
    expect(container.textContent).toContain('C:\Program Files\VSTPlugins')
    expect(button(/Add VST2 folder/)).toBeTruthy()
  })

  it('migrates the legacy localStorage list into VST3.user once, then deletes the key', async () => {
    localStorage.setItem(KEY, JSON.stringify(['D:\Legacy\VST3', 'D:\Engine\VST3']))
    await act(async () => { root.render(<PluginManager />) })
    await flush()
    expect(audio.setPluginSearchPaths).toHaveBeenCalledTimes(1)
    expect(audio.setPluginSearchPaths).toHaveBeenCalledWith('VST3', ['D:\Engine\VST3', 'D:\Legacy\VST3'], true)
    expect(localStorage.getItem(KEY)).toBeNull()
    expect(container.textContent).toContain('D:\Legacy\VST3')
  })

  it('shows the scan-in-progress refusal inline when a folder change is refused', async () => {
    await act(async () => { root.render(<PluginManager />) })
    await flush()
    audio.setPluginSearchPaths.mockResolvedValueOnce({ ok: false, error: 'scan-in-progress' })
    const remove = [...container.querySelectorAll('button')].find((b) => b.getAttribute('aria-label') === 'Remove D:\Engine\VST3')
    await act(async () => { remove.click() })
    await flush()
    expect(container.querySelector('[role="alert"]')?.textContent).toMatch(/scan is running/i)
  })
})

describe('PluginManager scan', () => {
  it('scans for changes (incremental) or fully, never with paths', async () => {
    await act(async () => { root.render(<PluginManager />) })
    await flush()
    await act(async () => { button(/Scan for changes/).click() })
    expect(audio.scanPlugins).toHaveBeenLastCalledWith({ mode: 'incremental' })
  })
})

describe('PluginManager problems', () => {
  it('groups failures by meaning and offers retry only where it can help', async () => {
    await act(async () => { root.render(<PluginManager />) })
    await flush()
    const text = container.textContent
    expect(text).toContain('Misbehaved')
    expect(text).toContain('Can’t load')
    expect(text).toContain('Quarantined')
    expect(text).toContain('32-bit plugin — XLETH is 64-bit only.')
    // Crashy + Slow (misbehaved) + Locked (unreadable) have Retry; Old32 does not.
    expect([...container.querySelectorAll('button')].filter((b) => b.textContent === 'Retry')).toHaveLength(3)

    await act(async () => { button(/Retry all/).click() })
    await flush()
    expect(audio.retryFailedPlugins).toHaveBeenCalledWith(['C:\VST3\Crashy.vst3', 'C:\VST3\Slow.vst3'])

    await act(async () => { button(/Allow again/).click() })
    await flush()
    expect(audio.unquarantinePlugin).toHaveBeenCalledWith('VST3', 'e783521a', '5923c135')
  })
})
