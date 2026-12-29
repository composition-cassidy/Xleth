// @vitest-environment jsdom
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { drawTrimFrame } from './timelineDrawing.js'
import { createTrimFrames, trimFrameNumber } from './trimFrame.js'

// The module subscribes on import, so the preload stub has to exist before it.
const projectLoaded = vi.hoisted(() => {
  const listeners = []
  window.xleth = { onProjectLoaded: (cb) => listeners.push(cb) }
  return () => listeners.forEach((cb) => cb())
})

// 120 BPM: 1920 ticks is one second. The sample is seconds 2 to 6 of a 30 fps file.
const region = { startTime: 2, endTime: 6, syllables: [{ startTime: 1 }] }
const frames = (clip) => ['left', 'right'].map((edge) => trimFrameNumber({
  clip: { durationTicks: 1920, regionOffsetTicks: 0, ...clip }, edge, region, fps: 30, bpm: 120 }))

describe('trimFrameNumber', () => {
  it.each([
    ['plain', {}, [60, 89]],
    ['trimmed on the left', { regionOffsetTicks: 960 }, [75, 104]],
    ['a syllable', { syllableIndex: 0 }, [90, 119]],
    ['stretched: twice as long, half the source', { stretchRatio: 2 }, [60, 74]],
    ['reversed: opens on the end of its segment', { reversed: true }, [89, 60]],
    ['reversed and stretched', { reversed: true, stretchRatio: 2 }, [74, 60]],
    ['longer than its sample', { durationTicks: 19200 }, [60, 179]],
    ['reversed and longer than its sample', { durationTicks: 19200, reversed: true }, [179, 60]],
  ])('%s', (_name, clip, expected) => expect(frames(clip)).toEqual(expected))
})

describe('createTrimFrames', () => {
  const settle = () => new Promise((r) => setTimeout(r))
  let replies, video, id = 0, source
  const wish = (frame, edgeKey = '1:left') => ({ source, frame, edgeKey })
  beforeEach(() => {
    vi.spyOn(console, 'log').mockImplementation(() => {})
    vi.stubGlobal('Image', class { set src(url) { this.url = url; queueMicrotask(() => this.onload()) } })
    source = { id: ++id, filePath: 'a.mp4', fps: 30 }      // opening is remembered per source
    replies = []
    video = {
      getFrameAtTime: vi.fn(() => new Promise((resolve) => replies.push(resolve))),
      openSource: vi.fn(async () => ({ success: true })),
    }
    window.xleth = { video }
  })
  afterEach(() => { delete window.xleth; vi.unstubAllGlobals(); vi.restoreAllMocks() })
  const asked = () => video.getFrameAtTime.mock.calls.map(([, t]) => Math.floor(t * 30))

  it('asks one at a time, newest next, and drops the answer to an old wish', async () => {
    const onFrame = vi.fn()
    const want = createTrimFrames(onFrame)
    for (const f of [10, 11, 12, 13]) want(wish(f))
    await settle()
    expect(asked()).toEqual([10])
    replies[0]('ten'); await settle()
    expect(asked()).toEqual([10, 13])
    expect(onFrame).not.toHaveBeenCalled()
    replies[1]('thirteen'); await settle()
    expect(onFrame).toHaveBeenCalledTimes(1)
    expect(want(wish(13)).url).toBe('thirteen')
    expect(asked()).toHaveLength(2)                        // a repaint asks for nothing
    expect(want(wish(14)).url).toBe('thirteen')            // no blink on the way to 14
    expect(want(wish(14, '1:right'))).toBe(null)           // but never on another edge
  })

  it('drops an answer that comes after the drag', async () => {
    const onFrame = vi.fn()
    const want = createTrimFrames(onFrame)
    want(wish(10)); want(null)
    replies[0]('ten'); await settle()
    expect(onFrame).not.toHaveBeenCalled()
    expect(want(null)).toBe(null)
  })

  it.each([
    ['refused', async () => ({ success: false })],
    ['thrown', async () => { throw new Error('no') }],
    ['fine, still no picture', async () => ({ success: true })],
  ])('opens a source at most once: %s', async (_name, open) => {
    video.openSource.mockImplementation(open)
    video.getFrameAtTime.mockResolvedValue(null)
    for (const want of [createTrimFrames(() => {}), createTrimFrames(() => {})]) {
      for (const f of [1, 2, 3]) { want(wish(f)); await settle() }
    }
    expect(video.openSource).toHaveBeenCalledTimes(1)
  })

  it('asks a reopened project for its sources again', async () => {
    video.getFrameAtTime.mockResolvedValue(null)
    const want = createTrimFrames(() => {})
    want(wish(1)); await settle()
    projectLoaded()
    want(wish(2)); await settle()
    expect(video.openSource).toHaveBeenCalledTimes(2)
  })
})

describe('drawTrimFrame', () => {
  const view = { left: 0, right: 800, top: 100, bottom: 500 }
  it.each([
    ['above the row, over the kept side of a left edge', { edgeX: 300, right: false, rowTop: 300 }, [300, 204]],
    ['above the row, over the kept side of a right edge', { edgeX: 300, right: true, rowTop: 300 }, [140, 204]],
    ['below a row with no room above', { edgeX: 300, right: false, rowTop: 110 }, [300, 152]],
    ['inside the view at its right end', { edgeX: 790, right: false, rowTop: 300 }, [639, 204]],
  ])('%s', (_name, at, expected) => {
    const ctx = { fillRect: vi.fn(), drawImage: vi.fn() }
    drawTrimFrame(ctx, { width: 160, height: 90 }, { ...at, view })
    expect(ctx.drawImage.mock.calls[0].slice(1)).toEqual([...expected, 160, 90])
  })
})
