// Waveform peaks for the timeline: what to fetch, when, and what to draw from.
//
// Two tiers, both stride-3 [min, max, rms]:
//   base    one entry per audio, the whole of it at BASE_SPP samples a column.
//           Enough to draw every zoom coarser than that without another fetch.
//   detail  windows around the viewport, fetched after a zoom or scroll settles
//           and only while the base is coarser than the screen.
//
// Both are keyed by waveKey(): clips cut from one region share its entries; a
// stretched, pitched or reversed clip plays its own rendered buffer, so it gets
// its own. Every entry carries the exact time range its columns span, and the
// drawer places columns by that range only.
import { ticksToBeats } from '../../constants/timeline.js'
import { getRegionPlaybackDurationSec } from './regionDuration.js'
import { hiResCoversWindow } from './hiResCoverage.js'
import { planRegionFetches } from './hiResFetchPlanner.js'
import { insertEntry } from './hiResRegionCache.js'
import { padClipWindow, prioritiseProcessedJobs } from './hiResProcessedPlanner.js'

const BASE_SPP = 64
// shortcut: the engine returns at most 16000 columns, so audio past ~21 s gets a
// coarser base and leans on detail windows; tile the base if that ever shows.
const MAX_COLS = 16000
const ASSUMED_SR = 48000

const RETRY_MIN_MS = 150
const RETRY_MAX_MS = 5000
// Audio the engine says it does not have is asked for this many times. A later
// refreshRegion() (its audio finished loading) starts over.
const UNMAPPED_TRIES = 10

const SETTLE_MS = 80
// In pixels, so they scale with zoom.
export const MARGIN_PX = 150
export const MERGE_GAP_PX = 300
const MAX_WINDOWS_PER_KEY = 12
export const MAX_FETCHES_PER_REGION = 6
export const MAX_PROCESSED_FETCHES = 24
const DETAIL_BACKOFF_MS = 1500

// getRegionPeaks slot: the region's own audio. Clips do not play the sampler's
// flags or PREP bake, so slot 0 would draw something they do not sound like.
export const CLIP_AUDIO_SLOT = -1

export function clipHasProcessing(clip) {
  return (clip.pitchOffset ?? 0) !== 0
      || (clip.pitchOffsetCents ?? 0) !== 0
      || !!clip.reversed
      || (clip.stretchRatio ?? 1) !== 1
}

export function waveKey(clip) {
  return clipHasProcessing(clip) ? `c${clip.id}` : String(clip.regionId)
}

/** Identifies the rendered buffer a processed clip plays. */
export function clipWaveSig(clip, region, bpm) {
  return [
    regionWaveSig(region), clip.regionId, clip.pitchOffset ?? 0, clip.pitchOffsetCents ?? 0, !!clip.reversed,
    clip.stretchRatio ?? 1, clip.stretchMethod ?? 0, !!clip.formantPreserve, clip.regionOffsetTicks ?? 0,
    clip.syllableIndex ?? -1, region.syllables?.[clip.syllableIndex]?.startTime ?? 0,
    clip.durationTicks, bpm,
  ].join('|')
}

function regionWaveSig(region) {
  return [
    region.sourceId, region.startTime, region.endTime,
    !!region.hasSwappedAudio, region.swappedAudioPath ?? '', region.swappedAudioDurationSec ?? 0,
  ].join('|')
}

const colSecOf = (e) => (e.endSec - e.startSec) / e.cols

/** Seconds per column worth having at this zoom; finer than a sample is not. */
export function wantedColSec(secPerPx, dpr, sampleRate) {
  return Math.max(secPerPx / dpr, 1 / (sampleRate || ASSUMED_SR))
}

/**
 * The entry to draw [startSec, endSec) from: the finest that covers it, else
 * the base. Only time inside the audio has to be covered.
 */
export function pickEntry(base, windows, startSec, endSec) {
  let best = base
  const end = Math.min(endSec, base.endSec)
  for (const e of windows || []) {
    if (colSecOf(e) < colSecOf(best) && hiResCoversWindow(e.startSec, e.endSec, startSec, end)) best = e
  }
  return best
}

// The engine floors both times to samples and clamps the end to the audio, then
// spreads the columns over what is left, so that is the range they span.
function toEntry(data, startSec, endSec) {
  const sr = data.sampleRate
  if (!(sr > 0)) return null
  const s0 = Math.floor(startSec * sr)
  const s1 = Math.min(Math.floor(endSec * sr), data.totalSamples)
  if (!(s1 > s0)) return null
  return {
    peaks: data.peaks, stride: 3, cols: Math.floor(data.peaks.length / 3),
    startSec: s0 / sr, endSec: s1 / sr, sampleRate: sr,
  }
}

/**
 * @param {object} opts
 * @param {() => object} opts.api   the waveform RPCs ({ getRegionPeaks, getClipPeaks })
 * @param {() => void} opts.redraw  coalesced repaint of the clip layer
 * @param {() => void} opts.onBase  new base entries landed; detail may now be wanted
 */
export function createWaveformStore({ api, redraw, onBase }) {
  const base = {}
  const detail = {}
  const blockedUntil = new Map()  // processed key -> ms, its buffer was not resident
  const sampleIds = new Map()     // regionId -> engine sample its peaks were last refreshed for
  let wanted = new Map()
  let retryTimer = null
  let settleTimer = null
  let retryMs = RETRY_MIN_MS
  let running = false
  let rerun = false
  let generation = 0

  const request = (job, start, end, cols) => (job.clipId != null
    ? api()?.getClipPeaks?.(job.clipId, start, end, cols)
    : api()?.getRegionPeaks?.(job.regionId, start, end, cols, -1, CLIP_AUDIO_SLOT))

  // One pass over everything missing. An entry that is not ready is skipped,
  // never waited on: one region with no audio must not blank every other clip.
  async function fetchBase() {
    clearTimeout(retryTimer)
    retryTimer = null
    if (running) { rerun = true; return }
    running = true
    let landed = false
    do {
      rerun = false
      for (const [key, job] of wanted) {
        if (job.done || job.misses >= UNMAPPED_TRIES || wanted.get(key) !== job) continue
        let data = null
        try {
          const cols = Math.max(1, Math.min(MAX_COLS, Math.ceil(job.durSec * ASSUMED_SR / BASE_SPP)))
          data = await request(job, 0, job.durSec, cols)
        } catch (e) {
          console.warn(`[Timeline] Waveform fetch failed for ${key}:`, e.message)
        }
        if (wanted.get(key) !== job) continue  // edited or removed meanwhile
        if (!data?.ready) {
          if (!data || data.mapped === false) job.misses++
          continue
        }
        job.done = true
        const entry = toEntry(data, 0, job.durSec)
        if (!entry) continue
        base[key] = { ...entry, sig: job.sig }
        delete detail[key]
        landed = true
        redraw()
      }
    } while (rerun)
    running = false
    if (landed) onBase()

    let waiting = false
    for (const job of wanted.values()) if (!job.done && job.misses < UNMAPPED_TRIES) waiting = true
    if (!waiting) return
    retryTimer = setTimeout(fetchBase, retryMs)
    retryMs = Math.min(RETRY_MAX_MS, retryMs * 1.5)
  }

  function restart() {
    retryMs = RETRY_MIN_MS
    fetchBase()
  }

  /** Match the base tier to the clips on the timeline. */
  function sync(clips, regions, bpm) {
    const next = new Map()
    const want = (key, job) => {
      const prev = wanted.get(key)
      next.set(key, prev?.sig === job.sig ? prev : { ...job, done: false, misses: 0 })
    }
    for (const clip of clips) {
      const region = regions[clip.regionId]
      const durSec = getRegionPlaybackDurationSec(region)
      if (!(durSec > 0)) continue
      // Always the region too: it stands in while a processed clip renders.
      const regionKey = String(clip.regionId)
      if (!next.has(regionKey)) want(regionKey, { regionId: clip.regionId, durSec, sig: regionWaveSig(region) })
      if (clipHasProcessing(clip)) {
        const clipDur = ticksToBeats(clip.durationTicks) * 60 / bpm
        if (clipDur > 0) {
          want(`c${clip.id}`, {
            clipId: clip.id, regionId: clip.regionId, durSec: clipDur, sig: clipWaveSig(clip, region, bpm),
          })
        }
      }
    }
    wanted = next
    for (const key of Object.keys(base)) {
      if (!wanted.has(key)) { delete base[key]; delete detail[key]; blockedUntil.delete(key) }
    }
    restart()
  }

  /**
   * A region's audio was (re)loaded: refetch it and every processed clip cut from
   * it. Old peaks stay up until new ones land. Sample ids are never reused, so
   * one already drawn means nothing changed.
   */
  function refreshRegion(regionId, sampleId) {
    const own = wanted.get(String(regionId))
    if (!own) return
    if (sampleId != null) {
      if (own.done && sampleIds.get(regionId) === sampleId) return
      sampleIds.set(regionId, sampleId)
    }
    for (const [key, job] of wanted) {
      if (job.regionId === regionId) wanted.set(key, { ...job, done: false, misses: 0 })
    }
    clearTimeout(retryTimer)
    retryMs = RETRY_MIN_MS
    retryTimer = setTimeout(fetchBase, 30)  // a project load reports regions in a burst
  }

  /**
   * Fetch detail for what is on screen, once the view has been still a moment.
   * `visible` is called then: [{ clip, startSec, endSec, centreDistPx }] in the
   * time of the audio each clip plays.
   */
  function fetchDetail({ visible, secPerPx, dpr }) {
    clearTimeout(settleTimer)
    settleTimer = setTimeout(async () => {
      const gen = ++generation
      const marginSec = MARGIN_PX * secPerPx
      const now = Date.now()
      const byRegion = new Map()
      const processed = []

      for (const { clip, startSec, endSec, centreDistPx } of visible()) {
        const key = waveKey(clip)
        const b = base[key]
        if (!b) continue  // onBase() brings us back when it lands
        const colSec = wantedColSec(secPerPx, dpr, b.sampleRate) * 1.01
        if (colSecOf(b) <= colSec) continue
        const end = Math.min(endSec, b.endSec)
        if (!(end > startSec)) continue
        // Covering the time is not enough: a window fetched while zoomed out
        // covers every closer view of itself, at the wrong resolution.
        const fine = (detail[key] || []).filter((e) => colSecOf(e) <= colSec)
        if (clipHasProcessing(clip)) {
          if (b.sig !== wanted.get(key)?.sig || now < (blockedUntil.get(key) ?? 0)) continue
          if (fine.some((e) => hiResCoversWindow(e.startSec, e.endSec, startSec, end))) continue
          processed.push({
            key, clipId: clip.id, centreDistPx, b, ...padClipWindow(startSec, end, marginSec, b.endSec),
          })
        } else {
          const r = byRegion.get(key) || { regionId: clip.regionId, b, fine, requests: [] }
          r.requests.push({ start: startSec, end })
          byRegion.set(key, r)
        }
      }

      const jobs = prioritiseProcessedJobs(processed, MAX_PROCESSED_FETCHES)
      for (const [key, r] of byRegion) {
        for (const win of planRegionFetches(r.requests, r.fine, {
          marginSec, mergeGapSec: MERGE_GAP_PX * secPerPx, maxSec: r.b.endSec,
          maxFetches: MAX_FETCHES_PER_REGION,
        })) jobs.push({ key, regionId: r.regionId, b: r.b, ...win })
      }

      await Promise.allSettled(jobs.map(async (job) => {
        const sr = job.b.sampleRate
        const s0 = Math.floor(job.start * sr)
        const s1 = Math.ceil(job.end * sr)
        const cols = Math.min(MAX_COLS, s1 - s0, Math.ceil(((s1 - s0) / sr) * dpr / secPerPx))
        // Half a sample in, so the engine's floor lands on s0 and s1 exactly.
        const start = (s0 + 0.5) / sr
        const end = (s1 + 0.5) / sr
        const data = await request(job, start, end, Math.max(1, cols))
        if (gen !== generation || base[job.key] !== job.b) return
        if (!data?.ready) {
          if (job.clipId != null) blockedUntil.set(job.key, Date.now() + DETAIL_BACKOFF_MS)
          return
        }
        const entry = toEntry(data, start, end)
        if (!entry) return
        detail[job.key] = insertEntry(detail[job.key], entry, MAX_WINDOWS_PER_KEY)
        redraw()
      }))
    }, SETTLE_MS)
  }

  function dispose() {
    clearTimeout(retryTimer)
    clearTimeout(settleTimer)
    generation++
    wanted = new Map()
  }

  return { base, detail, sync, refreshRegion, fetchDetail, dispose }
}
