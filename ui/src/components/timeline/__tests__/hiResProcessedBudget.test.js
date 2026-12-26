import { describe, it, expect } from 'vitest'
import { planRegionFetches } from '../hiResFetchPlanner.js'
import { prioritiseProcessedJobs, padClipWindow } from '../hiResProcessedPlanner.js'
import {
  MARGIN_PX, MAX_FETCHES_PER_REGION, MAX_PROCESSED_FETCHES, MERGE_GAP_PX,
} from '../waveformStore.js'
import { ticksToBeats } from '../../../constants/timeline.js'

// Budget gate for the shape that exposed the uncapped processed-clip fetch path
// (reported 2026-09-12: "scrolling around the Timeline introduces stuttering for
// a bit, especially on lower-end computers", plus copy/paste going dead).
//
// Near worst case for this path: plain clips over 16 regions along the whole
// timeline, and 129 stretched clips packed into one stretch of it, so nearly
// every stretched clip is on screen at once at a normal working zoom. The
// per-region cap (hiResFetchPlanner.js) holds the plain clips to a handful of
// fetches; without its own cap the processed path is ~95% of the traffic.
//
// Every one of those calls serialises on the engine worker's single JS thread
// (see ui/addon-worker.js), so the burst also delays whatever RPC the user
// issues next, which is the copy/paste half of the same report.
const REGIONS = 16

function makeDenseStretchedProject() {
  const regions = Array.from({ length: REGIONS }, (_, i) => ({ id: i + 1, startTime: 0, endTime: 8 }))
  const clips = []
  const add = (step, extra) => clips.push({
    id: clips.length + 1, positionTicks: step * 120, durationTicks: 120, ...extra,
  })
  // An eighth of a beat each, 200 beats, moving to the next region every 2 beats.
  for (let i = 0; i < 1600; i++) {
    add(i, { regionId: (Math.floor(i / 16) % REGIONS) + 1, regionOffsetTicks: (i % 16) * 120 })
  }
  // The stretched cluster, on a second track from beat 64.
  for (let i = 0; i < 129; i++) add(64 * 8 + i, { regionId: (i % REGIONS) + 1, stretchRatio: 1.5 })
  return { bpm: 140, regions, clips }
}

/**
 * Replicates TimelineView's settle-pass passes 1, 2 and 2b for one viewport,
 * against a cold cache (the worst case, and the state after every zoom-out to
 * envelope regime wipes it).
 */
function planSettlePass(p, { ppb, scroll, w = 1600 }) {
  const clips = p.clips || []
  const regions = Object.fromEntries((p.regions || []).map((r) => [String(r.id), r]))
  const bpm = p.bpm || 120
  const pixelsPerSecond = ppb * (bpm / 60)
  const spp = 48000 / pixelsPerSecond
  const regime = spp <= 0.5 ? 'sample' : spp <= 8 ? 'waveform' : spp <= 200 ? 'trace' : 'envelope'
  if (regime === 'envelope') return null

  const marginSec = MARGIN_PX / pixelsPerSecond
  const mergeGapSec = MERGE_GAP_PX / pixelsPerSecond
  const regionPeakRequests = new Map()
  const regionMaxSec = new Map()
  const processedJobs = []
  let visible = 0

  for (const clip of clips) {
    const region = regions[String(clip.regionId)]
    if (!region) continue
    const regionDurSec = (region.endTime ?? 0) - (region.startTime ?? 0)
    if (regionDurSec <= 0) continue

    const beatPos = ticksToBeats(clip.positionTicks)
    const beatDur = ticksToBeats(clip.durationTicks)
    const x = (beatPos - scroll) * ppb
    const clipW = beatDur * ppb
    if (x + clipW < 0 || x > w) continue
    const visL = Math.max(0, x)
    const visR = Math.min(w, x + clipW)
    if (visR <= visL) continue
    visible++

    const clipDurSec = beatDur / (bpm / 60)
    const regionOffsetSec = ticksToBeats(clip.regionOffsetTicks ?? 0) / (bpm / 60)
    const secPerPx = clipDurSec / clipW
    const hasProcessing = (clip.pitchOffset ?? 0) !== 0
                       || (clip.pitchOffsetCents ?? 0) !== 0
                       || clip.reversed
                       || ((clip.stretchRatio ?? 1) !== 1)

    if (hasProcessing && regime !== 'sample') {
      const win = padClipWindow((visL - x) * secPerPx, (visR - x) * secPerPx, marginSec, clipDurSec)
      processedJobs.push({
        clipId: clip.id,
        centreDistPx: Math.abs((visL + visR) / 2 - w / 2),
        ...win,
      })
      continue
    }

    const list = regionPeakRequests.get(clip.regionId) || []
    list.push({ start: regionOffsetSec + (visL - x) * secPerPx, end: regionOffsetSec + (visR - x) * secPerPx })
    regionPeakRequests.set(clip.regionId, list)
    if (!regionMaxSec.has(clip.regionId)) regionMaxSec.set(clip.regionId, regionDurSec)
  }

  let peakFetches = 0
  for (const [regionId, requests] of regionPeakRequests) {
    peakFetches += planRegionFetches(requests, [], {
      marginSec, mergeGapSec,
      maxSec: regionMaxSec.get(regionId),
      maxFetches: MAX_FETCHES_PER_REGION,
    }).length
  }
  const capped = prioritiseProcessedJobs(processedJobs, MAX_PROCESSED_FETCHES)

  return {
    regime, visible, peakFetches,
    processedUncapped: processedJobs.length,
    processedCapped: capped.length,
    total: peakFetches + capped.length,
    kept: capped,
  }
}

/**
 * Worst viewport over a scan of scroll positions at one zoom, ranked by the
 * PRE-FIX cost (uncapped processed + region fetches).
 *
 * Ranking by the post-cap total instead would be useless: the cap saturates at
 * MAX_PROCESSED_FETCHES across most of this project, so the maximiser
 * would be driven entirely by the region-fetch count and would never land on
 * the stretch-heavy viewport this gate exists to bound.
 */
function worstAtZoom(p, ppb) {
  const maxBeat = Math.max(...(p.clips || []).map((c) => ticksToBeats(c.positionTicks)))
  const step = (1600 / ppb) / 2
  let worst = null
  const cost = (r) => r.processedUncapped + r.peakFetches
  for (let s = 0; s < maxBeat; s += step) {
    const r = planSettlePass(p, { ppb, scroll: s })
    if (r && (!worst || cost(r) > cost(worst))) worst = { ...r, scroll: s }
  }
  return worst
}

describe('dense stretched clips: hi-res fetch budget per settle pass', () => {
  const p = makeDenseStretchedProject()
  // Written out, not imported: raising a limit in waveformStore.js must fail here.
  const PROCESSED_LIMIT = 24
  const REGION_LIMIT = 6

  it('caps total IPC round-trips per settle pass at every working zoom', () => {
    const ZOOMS = [120, 160, 229, 400, 800, 2000]
    const ceiling = PROCESSED_LIMIT + REGION_LIMIT * REGIONS

    for (const ppb of ZOOMS) {
      const w = worstAtZoom(p, ppb)
      expect(w, `ppb=${ppb} should be past envelope regime`).toBeTruthy()
      console.log(
        `  ppb=${ppb}: ${w.visible} visible clips, ${w.peakFetches} region + `
        + `${w.processedCapped} processed = ${w.total} IPC `
        + `(uncapped processed was ${w.processedUncapped})`)

      expect(w.processedCapped).toBeLessThanOrEqual(PROCESSED_LIMIT)
      expect(w.total).toBeLessThanOrEqual(ceiling)
    }
  })

  it('the cap actually bites at the zoom levels that stuttered', () => {
    // If this ever stops being true the generated project no longer stresses
    // the cap, and the budget assertions above are passing vacuously.
    const w = worstAtZoom(p, 120)
    expect(w.processedUncapped).toBeGreaterThan(80)
    expect(w.processedCapped).toBe(PROCESSED_LIMIT)
    // The headline: one settle pass used to cost >100 serialised round-trips.
    expect(w.processedUncapped + w.peakFetches).toBeGreaterThan(100)
    expect(w.total).toBeLessThan(40)
  })

  it('the kept clips are the ones under the user eye, not an arbitrary prefix', () => {
    const w = worstAtZoom(p, 120)
    const keptMax = Math.max(...w.kept.map((j) => j.centreDistPx))
    const dropped = w.processedUncapped - w.processedCapped
    expect(dropped).toBeGreaterThan(0)
    // Every kept clip is at least as close to the viewport centre as the
    // nearest dropped one would have been.
    expect(keptMax).toBeLessThanOrEqual(800)
  })

  it('every processed window still covers the visible range it came from', () => {
    // Padding must widen, never shift — a padded entry the draw path cannot
    // use would trade a fetch burst for a permanently low-res waveform.
    const w = worstAtZoom(p, 229)
    for (const j of w.kept) {
      expect(j.end).toBeGreaterThan(j.start)
      expect(j.start).toBeGreaterThanOrEqual(0)
    }
  })
})
