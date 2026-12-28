// zprSourceFrame — resolves the backdrop image for the ZPR spatial viewport.
//
// The viewport draws a camera window OVER THE SOURCE, so the backdrop must be
// the UNTRANSFORMED source frame. That rules out the composited preview: the
// shared-memory frame already has this very ZPR baked into it, and overlaying
// the rect on an already-transformed image would double-apply the transform.
//
// window.xleth.video.getFrameAtTime(sourceId, seconds, maxW, maxH) is the right
// tap — a per-source, on-demand JPEG extraction (engine Video_GetFrame ->
// FrameServer::getFrameJPEG) that is completely decoupled from the transport
// playback loop, touches neither the preview shared memory nor the LRU render
// frame cache, and already ships wired end to end (MidiSampleRail uses it).
//
// Everything here is best-effort. A request that fails, races, or finds no clip
// resolves to null and the viewport keeps drawing its checkerboard — the render
// loop is never blocked on a frame (see the DO-NOT list).

import { ticksToBeats } from '../../../constants/timeline.js'
import { sourceTicksForTimelineTicks } from '../../timeline/clipSourceDomain.js'
import { getLensRoam } from '../../../lensRoam/lensRoamApi.js'
import { resolveClipLens } from '../../../lensRoam/lensKeyModel.js'
import { LENS_IDENTITY } from '../../../lensRoam/lensRoamModel.js'
import { applySweepLayer, sweepLayerAt } from '../../../lensRoam/roamKeyModel.js'

/** Clip covering `tick`, else the nearest earlier clip, else the first. */
export function pickClipAtTick(clips, tick) {
  if (!Array.isArray(clips) || clips.length === 0) return null
  let covering = null
  let latestBefore = null
  for (const c of clips) {
    const start = c.positionTicks ?? 0
    const end = start + (c.durationTicks ?? 0)
    if (tick >= start && tick < end) {
      if (!covering || start > covering.positionTicks) covering = c
    }
    if (start <= tick && (!latestBefore || start > latestBefore.positionTicks)) latestBefore = c
  }
  return covering || latestBefore || clips.slice().sort((a, b) => a.positionTicks - b.positionTicks)[0]
}

/**
 * Absolute time (seconds) inside the source file for a clip at project `tick`.
 *
 * regionOffsetTicks is SOURCE time — the engine trims raw PCM before the
 * stretcher runs — so the timeline distance into the clip is converted with
 * sourceTicksForTimelineTicks before the two are added. Adding them directly is
 * exactly the domain error clipSourceDomain.js exists to prevent.
 *
 * This only picks which frame to show behind the rect; it does not feed the
 * transform, so clamping to the region is enough precision here.
 */
export function sourceTimeForClip(clip, region, tick, bpm) {
  if (!clip || !region) return 0
  const safeBpm = Number.isFinite(bpm) && bpm > 0 ? bpm : 120
  const secPerBeat = 60 / safeBpm

  const intoClipTicks = Math.max(0, (tick ?? 0) - (clip.positionTicks ?? 0))
  const intoSourceTicks =
    (clip.regionOffsetTicks ?? 0) + sourceTicksForTimelineTicks(intoClipTicks, clip.stretchRatio)

  const t = (region.startTime ?? 0) + ticksToBeats(intoSourceTicks) * secPerBeat
  const end = Number.isFinite(region.endTime) && region.endTime > (region.startTime ?? 0)
    ? region.endTime
    : t
  return Math.max(region.startTime ?? 0, Math.min(end, t))
}

/** The clip's PanCrop framing at `tick`: its Lens keys, under the track's Sweep. */
async function lensAt(trackId, clip, tick) {
  const start = clip.positionTicks ?? 0
  const t = Math.max(0, Math.min((tick ?? 0) - start, clip.durationTicks ?? 0))
  const { resolved } = resolveClipLens({
    base: { ...LENS_IDENTITY, ...clip.lens?.base }, keys: clip.lens?.keys, t,
  })
  const res = await getLensRoam({ trackIds: [trackId] })
  return applySweepLayer(resolved, sweepLayerAt(res?.tracks?.[0]?.sweep, start + t))
}

/**
 * Resolve { dataUrl, lens } for a track at a project tick.
 *
 * Returns { dataUrl: null } rather than throwing whenever anything is missing,
 * so the caller can render the placeholder without a try/catch at every site.
 */
export async function resolveTrackSourceFrame(trackId, tick, bpm, maxW = 640, maxH = 640) {
  const api = typeof window !== 'undefined' ? window.xleth?.timeline : null
  const video = typeof window !== 'undefined' ? window.xleth?.video : null
  const empty = { dataUrl: null, lens: null, sourceId: null }
  if (!api || typeof video?.getFrameAtTime !== 'function') return empty

  try {
    const clips = await api.getClipsOnTrack?.(trackId)
    const clip = pickClipAtTick(clips, tick)
    if (!clip) return empty

    const regions = await api.getRegions?.()
    const region = Array.isArray(regions)
      ? regions.find(r => r.id === clip.regionId)
      : null
    if (!region) return empty

    const sources = await api.getSources?.()
    const source = Array.isArray(sources)
      ? sources.find(s => s.id === region.sourceId)
      : null
    if (!source || source.hasVideo === false) return empty

    const seconds = sourceTimeForClip(clip, region, tick, bpm)
    const dataUrl = await video.getFrameAtTime(region.sourceId, seconds, maxW, maxH)
    if (!dataUrl) return { ...empty, sourceId: region.sourceId }

    return { dataUrl, lens: await lensAt(trackId, clip, tick), sourceId: region.sourceId }
  } catch (e) {
    console.warn('[XformView] source frame resolve failed:', e?.message || e)
    return empty
  }
}
