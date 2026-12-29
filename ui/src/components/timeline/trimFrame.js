/**
 * trimFrame — the source picture shown beside a clip edge while it is trimmed:
 * the first frame the clip plays at its left edge, the last one at its right.
 *
 * Pictures come straight from the engine's still decoder and are not kept: every
 * step of every trim would fill the saved thumbnail cache (sampleStills.js).
 */

import { ticksToBeats } from '../../constants/timeline.js'
import { getClipRegionWaveformStartSec } from './timelineDrawing.js'

export const TRIM_FRAME_W = 160
export const TRIM_FRAME_H = 90

/**
 * The source frame number a clip shows at one of its ends. Mirrors the engine's
 * sourceTimeForCacheSeconds + clampVideoSourceTime (ClipVideoModulationTiming.cpp).
 * shortcut: vibrato and scratch are ignored, port their integrators if trims on such clips need them.
 */
export function trimFrameNumber({ clip, edge, region, fps, bpm }) {
  const ratio = Math.abs((clip.stretchRatio || 1) - 1) <= 1e-4 ? 1 : clip.stretchRatio
  const start = region.startTime + getClipRegionWaveformStartSec(clip, region, bpm)
  const played = Math.min((ticksToBeats(clip.durationTicks) * 60) / bpm / ratio, region.endTime - start)
  // Reversed, a clip opens on the end of its segment. The end itself is one sample out.
  const time = (edge === 'left') === !clip.reversed ? start : start + Math.max(0, played - 1 / 48000)
  const clamped = Math.max(region.startTime, Math.min(time, region.endTime - 0.5 / fps))
  return Math.floor(clamped * fps + 1e-6)
}

// Sources already asked to open. Once per loaded project, whatever the answer
// was: the engine closes its sources when another project is loaded.
const opened = new Set()
globalThis.window?.xleth?.onProjectLoaded?.(() => opened.clear())

async function fetchImage({ source, frame }) {
  const video = window.xleth?.video
  // The decoder answers with the first frame AT or AFTER the time it is given, so
  // ask for the frame's own start; the hair on top keeps its floor() on this frame.
  const get = () => video.getFrameAtTime(source.id, frame / source.fps + 1e-7, TRIM_FRAME_W, TRIM_FRAME_H)
  try {
    let url = await get()
    const sourceKey = `${source.id}|${source.filePath}`
    if (!url && !opened.has(sourceKey)) {
      opened.add(sourceKey)
      console.log(`[LiveDrag] Opening source ${source.id} for trim pictures`)
      if ((await video.openSource(source.id))?.success) url = await get()
    }
    if (!url) return null
    return await new Promise((resolve) => {
      const img = new Image()
      img.onload = () => resolve(img)
      img.onerror = () => resolve(null)
      img.src = url
    })
  } catch {
    return null
  }
}

/**
 * One request at a time; the newest wish is the next one asked for, and an answer
 * to an older wish is dropped. `want()` is called on every overlay repaint.
 *
 * @param {() => void} onFrame  a new picture is ready to paint
 * @returns {(wish: {source, frame: number, edgeKey: string} | null) => HTMLImageElement | null}
 *   the picture to paint now. Until the wished one arrives that is the last one
 *   of the same edge, so the picture does not blink while the edge moves.
 */
export function createTrimFrames(onFrame) {
  const same = (a, b) => a?.edgeKey === b?.edgeKey && a?.frame === b?.frame
  let wanted = null
  let settled = null
  let shown = null
  let busy = false

  async function pump() {
    if (busy) return
    busy = true
    while (wanted && !same(wanted, settled)) {
      const job = wanted
      const image = await fetchImage(job)
      if (!same(job, wanted)) continue
      settled = job
      shown = image
      onFrame()
    }
    busy = false
  }

  return function want(wish) {
    if (wish?.edgeKey !== wanted?.edgeKey) { shown = null; settled = null }
    wanted = wish
    if (wish) pump()
    return shown
  }
}
