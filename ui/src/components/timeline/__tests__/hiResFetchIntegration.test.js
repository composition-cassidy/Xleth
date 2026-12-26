import { describe, it, expect } from 'vitest'
import { planRegionFetches } from '../hiResFetchPlanner.js'
import { hiResCoversWindow } from '../hiResCoverage.js'
import { insertEntry } from '../hiResRegionCache.js'
import { MARGIN_PX, MAX_FETCHES_PER_REGION, MERGE_GAP_PX } from '../waveformStore.js'
import { beatsToTicks, ticksToBeats } from '../../../constants/timeline.js'

// End-to-end check of the shape that motivated the coalescing planner: one long
// region chopped into ~100 short clips. Computes each visible clip's source
// window with the timeline's own arithmetic, then runs the real planner with
// the real limits.
const BPM = 140
const CLIP_BEATS = 0.25
const REGION_SEC = 60
const CLIPS_PER_HALF = 52
const PPB = 229
const VIEW_W = 1600

const secToTicks = (sec) => beatsToTicks(sec * (BPM / 60))

// First half: four phrases of the source, repeated in turn, so windows bunch up.
// Second half: a scramble 2 s apart in the source, so nothing can merge.
function makeChoppedProject() {
  const clipSec = CLIP_BEATS / (BPM / 60)
  const phraseStarts = [2, 14, 27, 41]
  const clips = []
  for (let i = 0; i < CLIPS_PER_HALF * 2; i++) {
    const sourceSec = i < CLIPS_PER_HALF
      ? phraseStarts[Math.floor(i / 4) % 4] + (i % 4) * clipSec
      : (i * 2 * 7) % REGION_SEC
    clips.push({
      id: i + 1, regionId: 1,
      positionTicks: beatsToTicks(i * CLIP_BEATS), durationTicks: beatsToTicks(CLIP_BEATS),
      regionOffsetTicks: secToTicks(sourceSec),
    })
  }
  return clips
}

function planViewport(scroll) {
  const requested = []
  for (const clip of makeChoppedProject()) {
    const x = (ticksToBeats(clip.positionTicks) - scroll) * PPB
    const clipW = ticksToBeats(clip.durationTicks) * PPB
    const visL = Math.max(0, x)
    const visR = Math.min(VIEW_W, x + clipW)
    if (visR <= visL) continue // off-screen: the fetch effect skips these too

    const regionOffsetSec = ticksToBeats(clip.regionOffsetTicks) / (BPM / 60)
    const secPerPx = 1 / (PPB * (BPM / 60))
    requested.push({
      start: regionOffsetSec + (visL - x) * secPerPx,
      end: regionOffsetSec + (visR - x) * secPerPx,
    })
  }
  const pixelsPerSecond = PPB * (BPM / 60)
  const planned = planRegionFetches(requested, [], {
    marginSec: MARGIN_PX / pixelsPerSecond,
    mergeGapSec: MERGE_GAP_PX / pixelsPerSecond,
    maxSec: REGION_SEC,
    maxFetches: MAX_FETCHES_PER_REGION,
  })
  return { requested, planned }
}

describe('100 clips on one region: coalesced hi-res fetch planning', () => {
  it('collapses per-clip requests on repeated phrases into far fewer fetches', () => {
    const { requested, planned } = planViewport(0)

    expect(requested.length).toBeGreaterThan(20)
    expect(planned.length).toBeGreaterThan(0)
    expect(planned.length).toBeLessThan(requested.length)
    // One fetch per phrase, not one per clip.
    expect(planned.length).toBe(4)

    // Every clip's window is still coverable: merging must never leave a
    // visible clip permanently unable to get hi-res data.
    for (const w of requested) {
      const covered = planned.some((m) => m.start <= w.start + 1e-9 && m.end >= w.end - 1e-9)
      expect(covered).toBe(true)
    }
  })

  it('never exceeds six fetches, however scattered the visible clips are', () => {
    const { requested, planned } = planViewport(CLIPS_PER_HALF * CLIP_BEATS)

    expect(requested.length).toBeGreaterThan(20)
    expect(planned.length).toBe(6)
  })

  it('a full settle-pass simulation never overwrites one clip window with another', () => {
    // Simulates the OLD bug directly: two clips on the same region wanting
    // genuinely different windows. Old code: hiResCache[regionId] = objectB
    // clobbers objectA outright. New code: both entries coexist.
    let cache = {} // regionId -> entries[]
    const regionId = 'r1'

    const windows = [{ start: 0, end: 2 }, { start: 10, end: 12 }, { start: 20, end: 22 }]
    for (const w of windows) {
      const existing = cache[regionId] || []
      // Simulates one job's fetch resolving and writing.
      cache[regionId] = insertEntry(existing, { startSec: w.start, endSec: w.end, peaks: [w.start] }, 12)
    }

    expect(cache[regionId].length).toBe(3)
    for (const w of windows) {
      const found = cache[regionId].find((e) => hiResCoversWindow(e.startSec, e.endSec, w.start, w.end))
      expect(found).toBeTruthy()
      expect(found.startSec).toBe(w.start)
    }
  })
})
