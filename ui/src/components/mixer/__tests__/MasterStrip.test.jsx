/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

async function loadMasterStripFixture() {
  const masterModule = await import('../MasterStrip.jsx')
  const { default: useMixerStore } = await import('../../../stores/mixerStore.js')
  return { MasterStrip: masterModule.default, useMixerStore }
}

async function renderMasterStrip(Component) {
  const container = document.createElement('div')
  document.body.appendChild(container)
  const root = createRoot(container)
  await act(async () => {
    root.render(<Component />)
  })
  return { container, root }
}

describe('MasterStrip', () => {
  beforeEach(() => {
    vi.resetModules()
    globalThis.IS_REACT_ACT_ENVIRONMENT = true
    window.xleth = { audio: { setMasterVolume: vi.fn() } }
    vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockReturnValue(null)
  })

  afterEach(() => {
    document.body.innerHTML = ''
    delete window.xleth
    delete globalThis.IS_REACT_ACT_ENVIRONMENT
    vi.restoreAllMocks()
  })

  it('renders the master with an empty insert list and selects master on click', async () => {
    const { MasterStrip, useMixerStore } = await loadMasterStripFixture()
    useMixerStore.setState({ master: { volume: 1 }, selectedChainKey: null })

    const { container, root } = await renderMasterStrip(MasterStrip)
    const strip = container.querySelector('[data-testid="master-strip"]')

    expect(strip.textContent).toContain('Master')
    // The head holds "M"; the full name sits in its own row under it, like a track's.
    const name = strip.querySelector('[data-testid="strip-name"]')
    expect(name.textContent).toBe('Master')
    expect(name.previousElementSibling.className).toMatch(/head/)
    expect(strip.querySelector('[class*="numRow"]').textContent).toBe('M')
    expect(strip.querySelector('[data-testid="mixer-inserts"]')).toBeNull()

    await act(async () => {
      strip.dispatchEvent(new MouseEvent('click', { bubbles: true }))
    })

    expect(useMixerStore.getState().selectedChainKey).toBe('master')
    expect(strip.getAttribute('data-selected')).toBe('true')
    await act(async () => {
      root.unmount()
    })
  })


  it('does not render track M/S/V controls, pan or width on the master strip', async () => {
    const { MasterStrip, useMixerStore } = await loadMasterStripFixture()
    useMixerStore.setState({ master: { volume: 1 }, selectedChainKey: null })

    const { container, root } = await renderMasterStrip(MasterStrip)
    const names = Array.from(container.querySelectorAll('[aria-pressed], [role="slider"]'))
      .map(el => el.getAttribute('aria-label'))

    // The only toggle is the route arrow ("route the selected track to Master").
    const pressed = Array.from(container.querySelectorAll('[aria-pressed]')).map(el => el.getAttribute('aria-label'))
    expect(pressed).toEqual(['Route to Master'])
    expect(names).not.toContain('Pan')
    expect(names).not.toContain('Width')
    expect(names).toContain('Master volume')
    await act(async () => {
      root.unmount()
    })
  })

  // The readout is a hold, not the live level. It used to live in the strip, so hiding the
  // mixer cleared an "Over" that the loudness dock beside it still showed.
  describe('max peak', () => {
    const master = (peak) => ({ tracks: {}, master: { hasTelemetry: true, peakL: peak, peakR: peak } })

    async function setup() {
      const fixture = await loadMasterStripFixture()
      const bus = await import('../mixerMeterBus.js')
      fixture.useMixerStore.setState({ master: { volume: 1 }, selectedChainKey: null })
      return { ...fixture, bus }
    }
    const peakOf = (container) => container.querySelector('[data-testid="master-peak"]')

    it('is labelled as a max, holds through a quiet passage, and says Over at 0 dB without losing its label', async () => {
      const { MasterStrip, bus } = await setup()
      const { container, root } = await renderMasterStrip(MasterStrip)
      expect(peakOf(container).textContent).toBe('Max peak—Over')
      expect(peakOf(container).hasAttribute('data-over')).toBe(false)

      await act(async () => { bus.publishMeters(master(0.5)) })
      expect(peakOf(container).textContent).toMatch(/−6\.0\sdB/)
      expect(peakOf(container).hasAttribute('data-over')).toBe(false)

      await act(async () => { bus.publishMeters(master(1)) })
      await act(async () => { bus.publishMeters(master(0.05)) })
      expect(peakOf(container).textContent).toMatch(/^Max peak0\.0\sdBOver$/)
      expect(peakOf(container).getAttribute('data-over')).toBe('true')
      expect(peakOf(container).getAttribute('aria-label')).toMatch(/max peak since reset: 0\.0\sdB, over\. Activate to reset/i)
      await act(async () => { root.unmount() })
    })

    it('survives the strip being unmounted (the mixer hidden), and one click clears it', async () => {
      const { MasterStrip, bus } = await setup()
      const first = await renderMasterStrip(MasterStrip)
      await act(async () => { bus.publishMeters(master(1)) })
      await act(async () => { first.root.unmount() })

      const { container, root } = await renderMasterStrip(MasterStrip)
      expect(peakOf(container).getAttribute('data-over')).toBe('true')

      await act(async () => { peakOf(container).dispatchEvent(new MouseEvent('click', { bubbles: true })) })
      expect(bus.masterPeakHold()).toBe(bus.METER_FLOOR_DB)
      expect(peakOf(container).textContent).toBe('Max peak—Over')
      expect(peakOf(container).hasAttribute('data-over')).toBe(false)
      await act(async () => { root.unmount() })
    })

    it('clearing the clip light on the meter clears the max peak too', async () => {
      const { MasterStrip, bus } = await setup()
      const { container, root } = await renderMasterStrip(MasterStrip)
      const clipLight = () => container.querySelector('button[aria-label="Master: clipped. Click to clear"]')
      await act(async () => { bus.publishMeters(master(1)) })
      // The light latches on the meter's next animation frame; act() flushes it on the way out.
      await act(async () => { await new Promise(resolve => setTimeout(resolve, 60)) })
      expect(clipLight()).not.toBeNull()

      await act(async () => { clipLight().dispatchEvent(new MouseEvent('click', { bubbles: true })) })

      expect(bus.masterPeakHold()).toBe(bus.METER_FLOOR_DB)
      expect(clipLight()).toBeNull()
      await act(async () => { root.unmount() })
    })
  })

  it('shows the master level in dB with a unit', async () => {
    const { MasterStrip, useMixerStore } = await loadMasterStripFixture()
    useMixerStore.setState({ master: { volume: 0.5 }, selectedChainKey: null })

    const { container, root } = await renderMasterStrip(MasterStrip)
    const fader = Array.from(container.querySelectorAll('[role="slider"]'))
      .find(el => el.getAttribute('aria-label') === 'Master volume')

    expect(fader.getAttribute('aria-valuetext')).toContain('−6.0 dB')
    await act(async () => {
      root.unmount()
    })
  })
})
