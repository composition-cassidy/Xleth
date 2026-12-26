// Timeline canvas constants

// Default lane height. 36px puts 15 tracks on screen at 1920x1080 with the detail
// dock collapsed (12-16 is the density floor for a 1080p arrangement), and keeps
// a 32px clip body: a title strip plus content, and above the 30px minimum at
// which clip fade / gain handles appear (clipControlSpec eligibility.minHeight).
// Was 50 (about 10 tracks at 1080p behind the old Audio/Video tab row).
export const DEFAULT_TRACK_HEIGHT = 36
export const MIN_TRACK_HEIGHT = 24
export const MAX_TRACK_HEIGHT = 120
export const TRACK_ZOOM_FACTOR = 1.15

// This is a live ES-module binding because timeline geometry is also consumed by
// pointer-tool modules outside React. TimelineView updates it before rendering.
export let TRACK_HEIGHT = DEFAULT_TRACK_HEIGHT

export function clampTrackHeight(height) {
  const value = Number(height)
  if (!Number.isFinite(value)) return DEFAULT_TRACK_HEIGHT
  return Math.min(MAX_TRACK_HEIGHT, Math.max(MIN_TRACK_HEIGHT, value))
}

export function setTimelineTrackHeight(height) {
  TRACK_HEIGHT = clampTrackHeight(height)
  return TRACK_HEIGHT
}

export function zoomTrackHeight(height, deltaY) {
  if (!Number.isFinite(deltaY) || deltaY === 0) return clampTrackHeight(height)
  const factor = deltaY > 0 ? 1 / TRACK_ZOOM_FACTOR : TRACK_ZOOM_FACTOR
  return clampTrackHeight(Math.round(clampTrackHeight(height) * factor))
}
export const RULER_HEIGHT = 26
// Height of the horizontal timeline scrollbar under the canvas. The header column ends with an
// empty footer of the same height so both vertical scroll viewports are equally tall; otherwise
// the header's max scrollTop is smaller and the headers lag the lanes when scrolled to the bottom.
export const TIMELINE_HSCROLL_HEIGHT = 18
// 232: the name gets 120px or more beside the 24px colour chip and three 24px state
// toggles (M / S / V), which are hit-area floors and cannot shrink. It was 212 until round 3
// (a 62px name: "Grow..."), and 188 with 17px buttons before that. The column is still
// draggable (uiStore.timelineTrackHeaderWidth); this is where it starts.
export const HEADER_WIDTH = 232

// Height of the "Add Track" footer row at the bottom of the header column.
// It lives inside the same scrollable list as the track rows (its own
// trailing "lane"), so the canvas side reserves an equal-height blank
// spacer at the bottom of its scrollable content — otherwise the two
// panels' scrollable content heights diverge and drift out of sync while
// scrolling.
export const ADD_TRACK_ROW_HEIGHT = 37

// Zoom: pixels per beat
export const MIN_PPB = 8       // ~4 bars visible at 1920px
export const MAX_PPB = 50000   // sample-level zoom (≤0.5 spp at 48kHz/140BPM)
export const DEFAULT_PPB = 40
export const ZOOM_FACTOR = 1.15

// Grid
export const BEATS_PER_BAR = 4
export const SUBDIVISIONS = 4  // 16th notes per beat
export const SUB_GRID_THRESHOLD = 80 // ppb above which 16th lines show

// Auto-scroll triggers when playhead exceeds this fraction of visible width
export const AUTO_SCROLL_MARGIN = 0.8

// Default project length in beats (can grow)
export const DEFAULT_LENGTH_BEATS = 128 // 32 bars

// Coordinate helpers
export function beatToPixel(beat, scrollOffset, ppb) {
  return (beat - scrollOffset) * ppb
}

export function beatToGridLinePixel(beat, scrollOffset, ppb) {
  return Math.round(beatToPixel(beat, scrollOffset, ppb)) + 0.5
}

export function beatToPlayheadPixel(beat, scrollOffset, ppb, lineWidth = 2) {
  return beatToGridLinePixel(beat, scrollOffset, ppb) - lineWidth / 2
}

export function pixelToBeat(px, scrollOffset, ppb) {
  return px / ppb + scrollOffset
}

// ── Tick / beat conversions (960 PPQ) ────────────────────────────────────────

export const PPQ = 960
export const CLIP_MIN_WIDTH_PX = 4
export const MIN_DURATION_TICKS_FREE = 60  // ~1/64 note, minimum when alt (free mode) is held

// Beat fraction per granularity key (e.g. '1/16' → 1/4 beat = 240 ticks at PPQ 960)
export const GRANULARITY_BEATS = {
  '1/64': 1 / 16,
  '1/32': 1 / 8,
  '1/16': 1 / 4,
  '1/8':  1 / 2,
  'Beat': 1,
  'Half': 2,
  'Bar':  4,
}

export function snapBeatToGrid(beat, modifiers = {}, granularity = '1/16') {
  if (modifiers.alt)   return beat                      // free (no snap)
  if (modifiers.ctrl)  return Math.round(beat * 2) / 2  // 8th note override
  // Shift triggers duplicate-drag / stretch-resize elsewhere — it must not
  // also silently override the user's chosen snap granularity.
  const div = 1 / (GRANULARITY_BEATS[granularity] ?? GRANULARITY_BEATS['1/16'])
  return Math.round(beat * div) / div
}

// Tick-domain snap — round-to-nearest semantics. Used by quantize operations.
export function snapTickToGrid(tick, modifiers = {}, granularity = '1/16') {
  if (modifiers.alt) return tick
  return Math.round(snapBeatToGrid(tick / PPQ, modifiers, granularity) * PPQ)
}

export function ticksToBeats(ticks) { return ticks / PPQ }
export function beatsToTicks(beats) { return Math.round(beats * PPQ) }
// Unrounded, for thresholds that are compared and never written to the model.
export function beatsToTicksExact(beats) { return beats * PPQ }

// Tick <-> canvas pixel, unrounded. For GEOMETRY only (where is this tick on
// screen, which ticks does the viewport cover). Anything that writes a
// position back to the model must snap or round it: use beatsToTicks().
export function tickToPixel(tick, scrollOffset, ppb) {
  return (tick / PPQ - scrollOffset) * ppb
}
export function pixelToTickExact(px, scrollOffset, ppb) {
  return (px / ppb + scrollOffset) * PPQ
}

export function regionDurationToTicks(startTime, endTime, bpm) {
  const durationBeats = Math.abs(endTime - startTime) * (bpm / 60)
  return Math.round(durationBeats * PPQ)
}

/**
 * findFreePosition — slide a proposed clip position to the right until it
 * doesn't overlap any existing clip on the same track.
 *
 * @param {string} trackId       Track where the new clip will land
 * @param {number} startTicks    Proposed position (in ticks)
 * @param {number} durationTicks Proposed duration
 * @param {Array}  clips         Current clip list
 * @returns {number} Safe position (>= startTicks)
 */
export function findFreePosition(trackId, startTicks, durationTicks, clips) {
  if (!clips || clips.length === 0) return startTicks
  const trackClips = clips
    .filter(c => c.trackId === trackId)
    .sort((a, b) => a.positionTicks - b.positionTicks)
  let candidate = startTicks
  for (const clip of trackClips) {
    const clipEnd = clip.positionTicks + clip.durationTicks
    if (candidate < clipEnd && candidate + durationTicks > clip.positionTicks) {
      candidate = clipEnd
    }
  }
  return candidate
}
