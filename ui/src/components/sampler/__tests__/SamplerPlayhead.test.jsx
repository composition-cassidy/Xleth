/**
 * @vitest-environment jsdom
 *
 * The playhead is drawn on its own canvas and fed straight from one poll loop.
 * It used to be React state: every tick re-rendered the whole Sampler and redrew
 * the whole waveform, and every key press or release restarted the poll.
 */
import React, { act, Profiler } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import SamplerPanelContent from '../SamplerPanelContent.jsx'
import { bumpThemeEpoch } from '../../../theming/useThemeEpoch.js'
import { createHarness, makeSlot, REGION_ID } from './samplerHarness.jsx'

const NUM_SAMPLES = 48000 // the harness's slot length
const WIDTH = 800

let h
let commits
let position // what the engine reports for every slot
let requests // the resolve function of every request, in order
let reply // false: requests stay in flight until the test resolves them
let draws // Map(canvas -> { runs, x, visible })

const canvases = () => [...h.container.querySelectorAll('[data-view="main"] canvas')]
const mainDraws = () => draws.get(canvases()[0]).runs
const line = () => { const d = draws.get(canvases()[1]); return d.visible ? d.x : null }
const xOf = (sample, start = 0, len = NUM_SAMPLES) => Math.round(((sample - start) / len) * WIDTH) + 0.5

const advance = async (ms) => { await act(async () => { await vi.advanceTimersByTimeAsync(ms) }) }
const press = (code, type = 'keydown') => act(async () => {
  window.dispatchEvent(new KeyboardEvent(type, { code, bubbles: true, cancelable: true }))
})
const release = (code) => press(code, 'keyup')

const pickLayer2 = () => act(async () => { // slot tabs select on pointer down
  [...h.container.querySelectorAll('[role="tab"]')].find((t) => t.textContent.includes('Layer 2'))
    .dispatchEvent(new Event('pointerdown', { bubbles: true }))
})

const mountPanel = async (regionId) => {
  await act(async () => {
    h.root.render(
      <Profiler id="sampler" onRender={() => { commits += 1 }}>
        <SamplerPanelContent regionId={regionId} onClose={() => {}} />
      </Profiler>)
  })
  await advance(500)
}

beforeEach(async () => {
  vi.useFakeTimers()
  commits = 0
  position = -1
  requests = []
  reply = true
  draws = new Map()
  // jsdom has no layout: without this the waveform measures itself 1 px wide.
  vi.spyOn(Element.prototype, 'clientWidth', 'get').mockReturnValue(WIDTH)
  vi.spyOn(Element.prototype, 'clientHeight', 'get').mockReturnValue(160)
  vi.spyOn(HTMLCanvasElement.prototype, 'getContext').mockImplementation(function getContext() {
    const d = draws.get(this) ?? { runs: 0, x: null, visible: false }
    draws.set(this, d)
    d.runs += 1 // each draw effect asks for its context once per run
    const real = {
      clearRect: () => { d.visible = false },
      moveTo: (x) => { d.x = x },
      stroke: () => { d.visible = true },
      measureText: () => ({ width: 0 }),
    }
    return new Proxy({}, {
      get: (_t, prop) => real[prop] ?? (() => ({ addColorStop: () => {} })),
      set: () => true,
    })
  })

  h = createHarness()
  await h.mount([makeSlot(), makeSlot({ name: 'Layer 2' })])
  window.xleth.waveform = {
    getRegionPeaks: async () => ({
      ready: true, mapped: true, sampleRate: 48000, peaks: new Float32Array([-0.5, 0.5, 0.3, -0.4, 0.4, 0.2]),
    }),
  }
  window.xleth.timeline.getSamplerPlayPositions = vi.fn(() => new Promise((resolve) => {
    const answer = () => resolve({ positions: [position, position] })
    requests.push(answer)
    if (reply) answer()
  }))
  await mountPanel(REGION_ID)
})

afterEach(async () => {
  await h.unmount()
  vi.useRealTimers()
  vi.restoreAllMocks()
})

describe('Sampler playhead canvas', () => {
  it('moves the line without redrawing the waveform or rendering the Sampler', async () => {
    await press('KeyZ')
    const drawsBefore = mainDraws()
    const commitsBefore = commits
    for (const p of [1000, 9000, 20000, 41000]) {
      position = p
      await advance(33)
      expect(line()).toBe(xOf(p))
    }
    expect(mainDraws()).toBe(drawsBefore)
    expect(commits).toBe(commitsBefore)
  })

  it('takes no pointer events, and matches the waveform canvas size', () => {
    const [main, overlay] = canvases()
    expect(overlay.style.pointerEvents).toBe('none')
    expect([overlay.width, overlay.height]).toEqual([main.width, main.height])
    expect([overlay.style.width, overlay.style.height]).toEqual([main.style.width, main.style.height])
  })

  it('redraws the line at once on zoom and theme change, with no new report', async () => {
    await press('KeyZ')
    position = 12000
    await advance(33)
    // Wheel in about the left edge: the window becomes [0, 80 %].
    await act(async () => {
      canvases()[0].dispatchEvent(new WheelEvent('wheel', { deltaY: -100, clientX: 0, bubbles: true, cancelable: true }))
    })
    expect(line()).toBe(xOf(12000, 0, NUM_SAMPLES * 0.8))
    const runs = draws.get(canvases()[1]).runs
    await act(async () => { bumpThemeEpoch() })
    expect(draws.get(canvases()[1]).runs).toBe(runs + 1)
    expect(line()).toBe(xOf(12000, 0, NUM_SAMPLES * 0.8))
  })
})

describe('Sampler playhead poll', () => {
  it('runs one loop however many keys are pressed and released', async () => {
    position = 5000
    await press('KeyZ')
    // A press or release every 11 ms used to restart the 33 ms timer for ever.
    for (let i = 0; i < 15; i++) {
      await advance(11)
      await press('KeyX')
      await advance(11)
      await release('KeyX')
      await advance(11)
    }
    expect(requests).toHaveLength(15)
  })

  it('never has two requests in flight, even across a stop and a new note', async () => {
    reply = false
    position = 5000
    await press('KeyZ')
    await advance(330)
    await press('KeyX')
    await release('KeyX')
    await advance(330)
    expect(requests).toHaveLength(1)
    await pickLayer2() // stops the loop
    await press('KeyX')
    await advance(330)
    expect(requests).toHaveLength(1)
    // The stale reply draws nothing; the new loop then asks for itself.
    await act(async () => { requests[0]() })
    expect(line()).toBeNull()
    await advance(33)
    expect(requests).toHaveLength(2)
  })

  it('follows the release tail, then clears the line and stops', async () => {
    position = 5000
    await press('KeyZ')
    await advance(33)
    await release('KeyZ')
    position = 8000
    await advance(33)
    expect(line()).toBe(xOf(8000))
    position = -1
    await advance(33)
    expect(line()).toBeNull()
    const asked = requests.length
    await advance(1000)
    expect(requests).toHaveLength(asked)
  })

  it('keeps going for a note tapped while the last silent reply was in flight', async () => {
    reply = false
    await press('KeyZ')
    await release('KeyZ')
    await advance(33)
    await press('KeyZ')
    await release('KeyZ')
    await act(async () => { requests[0]() })
    await advance(33)
    expect(requests).toHaveLength(2)
  })

  it.each([
    ['slot', pickLayer2],
    ['view', async () => { await h.view('Playback'); await h.view('Sample') }],
    ['region', () => {
      const get = window.xleth.timeline.getRegions // a sample that exists, or the panel says it was removed
      window.xleth.timeline.getRegions = async () => { const [r] = await get(); return [r, { ...r, id: REGION_ID + 1 }] }
      return mountPanel(REGION_ID + 1)
    }],
  ])('another %s clears the line and stops the poll', async (_what, change) => {
    position = 5000
    await press('KeyZ')
    await advance(33)
    expect(line()).toBe(xOf(5000))
    await change()
    expect(line()).toBeNull()
    const asked = requests.length
    await advance(1000)
    expect(requests).toHaveLength(asked)
  })

  it('stops when the panel closes', async () => {
    position = 5000
    await press('KeyZ')
    await advance(33)
    await act(async () => { h.root.render(null) })
    const asked = requests.length
    await advance(1000)
    expect(requests).toHaveLength(asked)
  })
})
