/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

const MEASURED = {
  enabled: true, momentary: -13.04, shortTerm: -14.2, integrated: -14.2, momentaryMax: -9, shortTermMax: -12,
  lra: 3.14, truePeakDbtp: -2.5, samplePeakDbfs: -3.9,
}

const RESET_LABEL = 'Reset integrated loudness, range and max true peak'

// A stand-in for the shared transport poll. Call before load().
function mockTransport() {
  const subs = new Set()
  let state = null
  vi.doMock('../../transportStore.js', () => ({
    subscribe: (fn) => {
      subs.add(fn)
      if (state) fn(state)
      return () => { subs.delete(fn) }
    },
    getTransportState: () => state,
  }))
  return {
    emit: (next) => { state = next; for (const fn of subs) fn(next) },
    subscribers: () => subs.size,
  }
}

async function load() {
  const mod = await import('../MasterLoudnessMeter.jsx')
  const { default: useMixerUiStore } = await import('../mixer/mixerUiStore.js')
  return { ...mod, Meter: mod.default, useMixerUiStore }
}

async function mount(Component) {
  const container = document.createElement('div')
  document.body.appendChild(container)
  const root = createRoot(container)
  await act(async () => { root.render(<Component />) })
  return { container, root }
}

const click = (el) => act(async () => { el.dispatchEvent(new MouseEvent('click', { bubbles: true })) })
const readout = (container, label) => {
  const row = Array.from(container.querySelectorAll('[data-hint]')).find(r => r.firstChild?.textContent === label)
  return row?.lastChild.textContent
}

describe('MasterLoudnessMeter dock', () => {
  beforeEach(() => {
    vi.resetModules()
    globalThis.IS_REACT_ACT_ENVIRONMENT = true
    localStorage.clear()
    // Most of these tests look inside the dock, so it starts opened (a renderer-only choice).
    localStorage.setItem('xleth.mixer.loudnessDockOpen', '1')
    window.xleth = {
      audio: {
        setMasterLoudnessEnabled: vi.fn(),
        resetMasterLoudness: vi.fn(async () => {}),
        getMasterLoudness: vi.fn(async () => MEASURED),
      },
    }
    vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockReturnValue(null)
  })
  afterEach(() => {
    document.body.innerHTML = ''
    delete window.xleth
    delete globalThis.IS_REACT_ACT_ENVIRONMENT
    vi.doUnmock('../../transportStore.js')
    vi.restoreAllMocks()
  })

  it('when off: says so, draws no bars, and every value is a dash with its unit', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)

    expect(container.textContent).toContain('Metering is off')
    expect(container.querySelector('canvas')).toBeNull()
    expect(readout(container, 'Integrated')).toBe('—LUFS')
    expect(readout(container, 'Range')).toBe('—LU')
    expect(readout(container, 'Max true peak')).toBe('—dBTP')
    expect(container.textContent).not.toMatch(/placeholder|0 db|-6 db/i)
    await act(async () => root.unmount())
  })

  it('shows the target and ceiling as labelled values with true minus signs, not a middle-dot string', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)

    expect(readout(container, 'Target')).toBe('−14.0LUFS')
    expect(readout(container, 'Ceiling')).toBe('−1.0dBTP')
    expect(container.textContent).not.toContain('·')
    await act(async () => root.unmount())
  })

  it('when on and measured: real values through formatValue, bars drawn, no Over flag under the ceiling', async () => {
    const { Meter, pollMasterLoudness } = await load()
    localStorage.setItem('xleth.meter.loudnessEnabled', '1')
    const { container, root } = await mount(Meter)
    await act(async () => { await pollMasterLoudness() })

    expect(readout(container, 'Momentary')).toBe('−13.0LUFS')
    expect(readout(container, 'Integrated')).toBe('−14.2LUFS')
    expect(readout(container, 'Range')).toBe('3.1LU')
    expect(readout(container, 'Max true peak')).toBe('−2.5dBTP')
    // Sample peak is its own readout in its own unit, never folded into the true peak.
    expect(readout(container, 'Max sample peak')).toBe('−3.9dBFS')
    expect(container.querySelector('canvas')).not.toBeNull()
    expect(container.textContent).not.toContain('Over')
    await act(async () => root.unmount())
  })

  it('flags a true peak over the target ceiling in words, not only colour', async () => {
    const { Meter, pollMasterLoudness } = await load()
    window.xleth.audio.getMasterLoudness.mockResolvedValue({ ...MEASURED, truePeakDbtp: -0.2 })
    localStorage.setItem('xleth.meter.loudnessEnabled', '1')
    const { container, root } = await mount(Meter)
    await act(async () => { await pollMasterLoudness() })

    expect(container.textContent).toContain('Over')
    await act(async () => root.unmount())
  })

  it('an unmeasured sentinel never reads as a level', async () => {
    const { Meter, pollMasterLoudness } = await load()
    window.xleth.audio.getMasterLoudness.mockResolvedValue({
      ...MEASURED, momentary: -200, shortTerm: -200, integrated: -200, truePeakDbtp: -200,
    })
    localStorage.setItem('xleth.meter.loudnessEnabled', '1')
    const { container, root } = await mount(Meter)
    await act(async () => { await pollMasterLoudness() })

    expect(readout(container, 'Integrated')).toBe('—LUFS')
    expect(readout(container, 'Max true peak')).toBe('—dBTP')
    expect(container.textContent).not.toContain('Over')
    await act(async () => root.unmount())
  })

  it('turning it on persists the choice and tells the engine', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)
    const toggle = Array.from(container.querySelectorAll('button[aria-pressed]')).find(b => b.textContent === 'Off')
    await click(toggle)

    expect(localStorage.getItem('xleth.meter.loudnessEnabled')).toBe('1')
    expect(window.xleth.audio.setMasterLoudnessEnabled).toHaveBeenLastCalledWith(true)
    expect(toggle.textContent).toBe('On')
    await act(async () => root.unmount())
  })

  it('offers the platform targets (not "none") and writes the key the export dialog shares', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)
    await click(container.querySelector('button[aria-label="Loudness target"]'))
    const labels = Array.from(document.querySelectorAll('[role="option"]')).map(o => o.textContent)
    expect(labels).toEqual(['YouTube', 'Spotify', 'Apple Music', 'Custom'])

    await click(Array.from(document.querySelectorAll('[role="option"]')).find(o => o.textContent === 'Apple Music'))
    expect(localStorage.getItem('xleth.export.loudnessTarget')).toBe('apple_music')
    expect(readout(container, 'Target')).toBe('−16.0LUFS')
    await act(async () => root.unmount())
  })

  it('reset asks the engine to reset and clears the readouts', async () => {
    const { Meter, pollMasterLoudness } = await load()
    localStorage.setItem('xleth.meter.loudnessEnabled', '1')
    const { container, root } = await mount(Meter)
    await act(async () => { await pollMasterLoudness() })
    await click(container.querySelector(`button[aria-label="${RESET_LABEL}"]`))

    expect(window.xleth.audio.resetMasterLoudness).toHaveBeenCalled()
    expect(readout(container, 'Integrated')).toBe('—LUFS')
    await act(async () => root.unmount())
  })

  // The recording behind this: "True peak +4.9 dBTP Over" still on screen two minutes into a
  // quiet passage. It is a max since reset, and nothing on the panel said so.
  it('keeps live values apart from held ones, and puts the reset on the held group', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)
    const group = (name) => container.querySelector(`[role="group"][aria-label="${name}"]`)
    const labels = (el) => Array.from(el.querySelectorAll('[class*="readoutLabel"]')).map(n => n.textContent)

    expect(group('Live loudness').textContent).toMatch(/^Live/)
    expect(labels(group('Live loudness'))).toEqual(['Momentary', 'Short-term'])
    expect(group('Loudness since reset').textContent).toMatch(/^Since reset/)
    expect(labels(group('Loudness since reset'))).toEqual(['Integrated', 'Range', 'Max true peak', 'Max sample peak'])
    expect(group('Loudness since reset').querySelector(`button[aria-label="${RESET_LABEL}"]`)).not.toBeNull()
    // The header no longer carries a reset that could be read as "reset the whole meter".
    expect(container.querySelector('header').querySelector(`button[aria-label="${RESET_LABEL}"]`)).toBeNull()
    await act(async () => root.unmount())
  })

  it('says the held peak is held, and that target and ceiling are reference marks, not enforced', async () => {
    const { Meter } = await load()
    const { container, root } = await mount(Meter)
    const hintOf = (label) => Array.from(container.querySelectorAll('[data-hint]'))
      .find(r => r.firstChild?.textContent === label).getAttribute('data-hint')

    expect(hintOf('Max true peak')).toMatch(/held until you reset/i)
    const reference = container.querySelector('[role="group"][aria-label="Reference marks, not enforced"]')
    expect(reference.textContent).toMatch(/^Reference only/)
    expect(Array.from(reference.querySelectorAll('[class*="readoutLabel"]')).map(n => n.textContent)).toEqual(['Target', 'Ceiling'])
    expect(hintOf('Reference only')).toMatch(/not enforced/i)
    expect(hintOf('Reference only')).toMatch(/export dialog's Loudness normalization/i)
    expect(hintOf('Ceiling')).toMatch(/not a limiter/i)
    // The meter's target is its own: the old hint claimed the export dialog shared it.
    expect(container.querySelector('button[aria-label="Loudness target"]').getAttribute('data-hint')).toMatch(/set separately/i)
    await act(async () => root.unmount())
  })

  it('one reset clears the Master strip max peak as well, so no "Over" is left behind', async () => {
    const { Meter } = await load()
    const bus = await import('../mixer/mixerMeterBus.js')
    bus.publishMeters({ tracks: {}, master: { hasTelemetry: true, peakL: 1, peakR: 1 } })
    expect(bus.masterPeakHold()).toBeCloseTo(0, 6)
    const { container, root } = await mount(Meter)

    await click(container.querySelector(`button[aria-label="${RESET_LABEL}"]`))

    expect(bus.masterPeakHold()).toBe(bus.METER_FLOOR_DB)
    await act(async () => root.unmount())
  })

  describe('Reset on play', () => {
    const resetOnPlayBox = (container) => Array.from(container.querySelectorAll('label'))
      .find(l => l.textContent === 'Reset on play').querySelector('input')
    const emit = (transport, isPlaying) => act(async () => { transport.emit({ isPlaying }) })

    it('is off by default (the held values keep accumulating across plays, as before) and watches nothing', async () => {
      const transport = mockTransport()
      localStorage.setItem('xleth.meter.loudnessEnabled', '1')
      const { Meter } = await load()
      const { container, root } = await mount(Meter)

      expect(resetOnPlayBox(container).checked).toBe(false)
      expect(transport.subscribers()).toBe(0)
      await emit(transport, true)
      expect(window.xleth.audio.resetMasterLoudness).not.toHaveBeenCalled()
      await act(async () => root.unmount())
    })

    it('when ticked it persists, and resets on stopped to playing only: not while playing on (a loop wrap)', async () => {
      const transport = mockTransport()
      localStorage.setItem('xleth.meter.loudnessEnabled', '1')
      const { Meter } = await load()
      const { container, root } = await mount(Meter)
      const reset = window.xleth.audio.resetMasterLoudness

      await click(resetOnPlayBox(container))
      expect(localStorage.getItem('xleth.meter.loudnessResetOnPlay')).toBe('1')
      expect(resetOnPlayBox(container).checked).toBe(true)

      await emit(transport, false)
      expect(reset).not.toHaveBeenCalled()
      await emit(transport, true)
      expect(reset).toHaveBeenCalledTimes(1)
      await emit(transport, true)   // later polls of the same pass, loop wraps included
      await emit(transport, true)
      expect(reset).toHaveBeenCalledTimes(1)
      await emit(transport, false)  // stop or pause
      await emit(transport, true)   // a fresh play
      expect(reset).toHaveBeenCalledTimes(2)

      await click(resetOnPlayBox(container))
      expect(localStorage.getItem('xleth.meter.loudnessResetOnPlay')).toBe('0')
      expect(transport.subscribers()).toBe(0)
      await act(async () => root.unmount())
    })

    it('ticking it while already playing does not reset the pass in progress', async () => {
      const transport = mockTransport()
      localStorage.setItem('xleth.meter.loudnessEnabled', '1')
      transport.emit({ isPlaying: true })
      const { Meter } = await load()
      const { container, root } = await mount(Meter)

      await click(resetOnPlayBox(container))
      await emit(transport, true)

      expect(window.xleth.audio.resetMasterLoudness).not.toHaveBeenCalled()
      await act(async () => root.unmount())
    })

    it('keeps resetting on play after the dock is gone (the engine meters while the mixer is hidden)', async () => {
      const transport = mockTransport()
      localStorage.setItem('xleth.meter.loudnessEnabled', '1')
      localStorage.setItem('xleth.meter.loudnessResetOnPlay', '1')
      const { Meter } = await load()
      const { root } = await mount(Meter)
      await emit(transport, false)
      await act(async () => root.unmount())

      await emit(transport, true)

      expect(window.xleth.audio.resetMasterLoudness).toHaveBeenCalledTimes(1)
    })

    it('does nothing while metering is off', async () => {
      const transport = mockTransport()
      localStorage.setItem('xleth.meter.loudnessResetOnPlay', '1')
      const { Meter } = await load()
      const { root } = await mount(Meter)

      expect(transport.subscribers()).toBe(0)
      await act(async () => root.unmount())
    })
  })

  it('while metering is off and the dock was never opened it is a rail; the rail opens it and the choice is kept', async () => {
    localStorage.removeItem('xleth.mixer.loudnessDockOpen')
    const { Meter, useMixerUiStore } = await load()
    const { container, root } = await mount(Meter)

    const rail = container.querySelector('[data-testid="loudness-rail"]')
    expect(rail).not.toBeNull()
    expect(rail.textContent).toBe('LoudnessOff')
    expect(container.textContent).not.toContain('Momentary')
    expect(container.querySelector('canvas')).toBeNull()

    await click(rail.querySelector('button'))
    expect(container.querySelector('[data-testid="loudness-rail"]')).toBeNull()
    expect(container.textContent).toContain('Metering is off')
    expect(useMixerUiStore.getState().loudnessDockOpen).toBe(true)
    expect(localStorage.getItem('xleth.mixer.loudnessDockOpen')).toBe('1')

    await click(container.querySelector('button[aria-label="Collapse the loudness dock"]'))
    expect(container.querySelector('[data-testid="loudness-rail"]')).not.toBeNull()
    expect(localStorage.getItem('xleth.mixer.loudnessDockOpen')).toBe('0')
    await act(async () => root.unmount())
  })

  it('while metering is on the dock is open whatever the rail choice was, and offers no collapse', async () => {
    localStorage.removeItem('xleth.mixer.loudnessDockOpen')
    localStorage.setItem('xleth.meter.loudnessEnabled', '1')
    const { Meter } = await load()
    const { container, root } = await mount(Meter)

    expect(container.querySelector('[data-testid="loudness-rail"]')).toBeNull()
    expect(container.textContent).toContain('Momentary')
    expect(container.querySelector('button[aria-label="Collapse the loudness dock"]')).toBeNull()
    await act(async () => root.unmount())
  })
})

describe('loudness helpers', () => {
  it('maps LUFS to a bar fraction and keeps the sentinel empty', async () => {
    const { levelToFraction, levelText, isMeasured } = await load()
    expect(levelToFraction(-50)).toBe(0)
    expect(levelToFraction(0)).toBe(1)
    expect(levelToFraction(-25)).toBeCloseTo(0.5, 9)
    expect(levelToFraction(-200)).toBe(0)
    expect(levelToFraction(5)).toBe(1)
    expect(isMeasured(-200)).toBe(false)
    expect(levelText(-23)).toBe('−23.0')
    expect(levelText(-200)).toBe('—')
  })
})
