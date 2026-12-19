import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { clipWaveSig, createWaveformStore, pickEntry } from '../waveformStore.js'

const SR = 48000
const region = (id, over = {}) => ({ id, sourceId: 1, startTime: 0, endTime: 2, ...over })
const clip = (id, regionId, over = {}) => ({ id, regionId, positionTicks: 0, durationTicks: 3840, ...over })

const peaksFor = (cols) => ({
  ready: true, mapped: true, sampleRate: SR, totalSamples: 2 * SR, peaks: new Float32Array(cols * 3),
})
const NOT_READY = { ready: false, mapped: true, sampleRate: 0, totalSamples: 0, peaks: new Float32Array(0) }
const UNMAPPED = { ...NOT_READY, mapped: false }

let answers, getRegionPeaks, getClipPeaks, onBase, store
const flush = () => vi.advanceTimersByTimeAsync(0)

beforeEach(() => {
  vi.useFakeTimers()
  answers = {}
  getRegionPeaks = vi.fn(async (id, s, e, cols) => answers[id] ?? peaksFor(cols))
  getClipPeaks = vi.fn(async (id, s, e, cols) => answers[`c${id}`] ?? peaksFor(cols))
  onBase = vi.fn()
  store = createWaveformStore({ api: () => ({ getRegionPeaks, getClipPeaks }), redraw: vi.fn(), onBase })
})
afterEach(() => { store.dispose(); vi.useRealTimers() })

const at = (secPerPx, startSec = 0.5, endSec = 1) => ({
  secPerPx, dpr: 1,
  visible: () => [{ clip: clip(1, 1), startSec, endSec, centreDistPx: 0 }],
})

describe('base tier', () => {
  it('a region with no audio does not blank the clips after it', async () => {
    answers[1] = UNMAPPED
    store.sync([clip(1, 1), clip(2, 2)], { 1: region(1), 2: region(2) }, 120)
    await flush()
    expect(store.base[1]).toBeUndefined()
    expect(store.base[2]).toBeTruthy()
  })

  it('picks up audio that becomes ready later, and stops asking once it has it', async () => {
    answers[1] = NOT_READY
    store.sync([clip(1, 1)], { 1: region(1) }, 120)
    await flush()
    expect(store.base[1]).toBeUndefined()
    delete answers[1]
    await vi.advanceTimersByTimeAsync(200)
    expect(store.base[1]).toBeTruthy()
    expect(onBase).toHaveBeenCalled()
    const calls = getRegionPeaks.mock.calls.length
    await vi.advanceTimersByTimeAsync(60000)
    expect(getRegionPeaks.mock.calls.length).toBe(calls)
  })

  it('gives up on missing audio until that region reports it was loaded', async () => {
    answers[1] = UNMAPPED
    store.sync([clip(1, 1)], { 1: region(1) }, 120)
    await vi.advanceTimersByTimeAsync(120000)
    const calls = getRegionPeaks.mock.calls.length
    expect(calls).toBeLessThanOrEqual(10)
    await vi.advanceTimersByTimeAsync(60000)
    expect(getRegionPeaks.mock.calls.length).toBe(calls)
    delete answers[1]
    store.refreshRegion(1)
    await vi.advanceTimersByTimeAsync(50)
    expect(store.base[1]).toBeTruthy()
  })

  it('asks only for regions on the timeline, and once per region', async () => {
    store.sync([clip(1, 1), clip(2, 1)], { 1: region(1), 2: region(2) }, 120)
    await flush()
    expect(getRegionPeaks).toHaveBeenCalledTimes(1)
  })

  it('gives a stretched clip its own peaks and refetches them when the stretch changes', async () => {
    const regions = { 1: region(1) }
    store.sync([clip(1, 1, { stretchRatio: 1.5 })], regions, 120)
    await flush()
    expect(store.base.c1).toBeTruthy()
    store.sync([clip(1, 1, { stretchRatio: 1.7 })], regions, 120)
    await flush()
    expect(getClipPeaks).toHaveBeenCalledTimes(2)
    store.sync([clip(1, 1)], regions, 120)
    expect(store.base.c1).toBeUndefined()
  })

  it('draws the audio clips play, not the sampler-processed slot', async () => {
    store.sync([clip(1, 1)], { 1: region(1) }, 120)
    await flush()
    expect(getRegionPeaks.mock.calls[0][5]).toBe(-1)
  })

  describe('a pitched clip refetches when what it plays changes', () => {
    const pitched = [clip(1, 1, { pitchOffset: 3, syllableIndex: 0 })]
    const syl = (startTime) => region(1, { syllables: [{ startTime }] })
    beforeEach(async () => {
      store.sync(pitched, { 1: syl(0) }, 120)
      await flush()
      getClipPeaks.mockClear()
    })

    it.each([
      ['audio swap', { 1: { ...syl(0), hasSwappedAudio: true, swappedAudioPath: 'a.wav' } }, 120],
      ['syllable move', { 1: syl(0.25) }, 120],
      ['tempo', { 1: syl(0) }, 140],
    ])('%s', async (_name, regions, bpm) => {
      store.sync(pitched, regions, bpm)
      await flush()
      expect(getClipPeaks).toHaveBeenCalledTimes(1)
      expect(store.base.c1.sig).toBe(clipWaveSig(pitched[0], regions[1], bpm))
    })

    it('new audio under the same path, but not the same audio reported again', async () => {
      store.refreshRegion(1, 7)
      await vi.advanceTimersByTimeAsync(50)
      expect(getClipPeaks).toHaveBeenCalledTimes(1)
      store.refreshRegion(1, 7)
      await vi.advanceTimersByTimeAsync(50)
      expect(getClipPeaks).toHaveBeenCalledTimes(1)
      store.refreshRegion(1, 8)
      await vi.advanceTimersByTimeAsync(50)
      expect(getClipPeaks).toHaveBeenCalledTimes(2)
    })
  })
})

describe('detail tier', () => {
  const settle = async (view) => { store.fetchDetail(view); await vi.advanceTimersByTimeAsync(100) }
  beforeEach(async () => {
    store.sync([clip(1, 1)], { 1: region(1) }, 120)
    await flush()
    getRegionPeaks.mockClear()
  })

  it('fetches nothing while the base is fine enough', async () => {
    await settle(at(64 / SR))
    expect(getRegionPeaks).not.toHaveBeenCalled()
  })

  it('refetches on zooming in, though the earlier window covers the time', async () => {
    await settle(at(32 / SR))
    await settle(at(4 / SR, 0.7, 0.75))
    expect(getRegionPeaks).toHaveBeenCalledTimes(2)
    const e = pickEntry(store.base[1], store.detail[1], 0.7, 0.75)
    expect((e.endSec - e.startSec) / e.cols * SR).toBeLessThanOrEqual(4.05)
  })

  it('reuses a window that is fine enough after a small pan', async () => {
    await settle(at(32 / SR))
    await settle(at(32 / SR, 0.51, 1.01))
    expect(getRegionPeaks).toHaveBeenCalledTimes(1)
  })

  it('never asks for more columns than there are samples', async () => {
    await settle(at(0.1 / SR, 0.5, 0.5 + 100 / SR))
    const [, s, e, cols] = getRegionPeaks.mock.calls[0]
    expect(cols).toBe(Math.round((e - s) * SR))
  })
})
