// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import MasterFxSection from './MasterFxSection.jsx'
import { useMasterFxStore } from '../../masterFx/masterFxStore.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

describe('MasterFxSection', () => {
  let container, root
  const wire = [{ id: 1, enabled: true, type: 'pixelate', intensity: 1, pixelateMaxBlockPx: 32, keys: [] }]
  beforeEach(() => {
    window.xleth = { timeline: { getMasterFx: vi.fn(async () => wire), setMasterFx: vi.fn(async (l) => l) } }
    useMasterFxStore.setState({ list: [] })
    container = document.createElement('div')
    document.body.appendChild(container)
    root = createRoot(container)
  })
  afterEach(() => { act(() => root.unmount()); container.remove(); delete window.xleth })

  it('lists an effect with its Intensity and its settings, values shown', async () => {
    await act(async () => { root.render(<MasterFxSection />) })
    await act(async () => { await Promise.resolve(); await Promise.resolve() })
    const text = container.textContent
    expect(text).toContain('Pixelate')
    expect(text).toMatch(/100\s?%/)
    expect(text).toMatch(/32\s?px/)
  })
})
