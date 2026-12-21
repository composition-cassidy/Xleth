/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, describe, expect, it, vi } from 'vitest'
import MasterClipChip, { clipFromReply } from '../MasterClipChip.jsx'
import { masterPeakHold, resetMasterPeakHold } from '../mixer/mixerMeterBus.js'

async function mount() {
  const container = document.createElement('div')
  document.body.appendChild(container)
  const root = createRoot(container)
  await act(async () => { root.render(<MasterClipChip />) })
  await act(async () => {})   // the first poll's reply
  return { container, root }
}

describe('MasterClipChip', () => {
  afterEach(() => { delete window.xleth; document.body.innerHTML = '' })

  it('reads the engine reply: nothing clipped is no chip', () => {
    expect(clipFromReply({ clippedSamples: 0, clipPeak: 0 })).toBeNull()
    expect(clipFromReply(undefined)).toBeNull()
    expect(clipFromReply({ clippedSamples: 312, clipPeak: 2 }).peakDb).toBeCloseTo(6.02, 2)
  })

  it('stays out of the bar until the master clips', async () => {
    window.xleth = { audio: { getMasterPeak: vi.fn().mockResolvedValue({ peakL: 0.5, peakR: 0.5, clippedSamples: 0, clipPeak: 0 }) } }
    const { container, root } = await mount()
    expect(container.querySelector('[data-testid="transport-clip"]')).toBeNull()
    await act(async () => root.unmount())
  })

  it('says how far over in words and numbers, and a click resets it with the engine count', async () => {
    const resetMasterClip = vi.fn().mockResolvedValue(true)
    window.xleth = { audio: {
      getMasterPeak: vi.fn().mockResolvedValue({ peakL: 3.05, peakR: 2, clippedSamples: 312, clipPeak: 3.05 }),
      resetMasterClip,
    } }
    const { container, root } = await mount()
    const chip = container.querySelector('[data-testid="transport-clip"]')
    expect(chip.textContent.replace(/\s/g, '')).toBe('Clip+9.7dB')
    expect(chip.getAttribute('data-hint')).toContain('312 samples')
    // The Master strip's max peak shows the same exact engine peak, not only what its poll caught.
    expect(masterPeakHold()).toBeCloseTo(9.69, 1)

    await act(async () => { chip.click() })
    expect(resetMasterClip).toHaveBeenCalled()
    expect(container.querySelector('[data-testid="transport-clip"]')).toBeNull()
    await act(async () => root.unmount())
  })

  it('a reset from the Master strip or the loudness dock hides it too', async () => {
    window.xleth = { audio: {
      getMasterPeak: vi.fn().mockResolvedValue({ clippedSamples: 5, clipPeak: 1.2 }),
      resetMasterClip: vi.fn().mockResolvedValue(true),
    } }
    const { container, root } = await mount()
    expect(container.querySelector('[data-testid="transport-clip"]')).not.toBeNull()
    await act(async () => { resetMasterPeakHold() })
    expect(container.querySelector('[data-testid="transport-clip"]')).toBeNull()
    await act(async () => root.unmount())
  })
})
