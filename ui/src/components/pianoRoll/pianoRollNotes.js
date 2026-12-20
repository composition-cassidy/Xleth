// Note painting for the Piano Roll grid (round 2, step 12.3). Pure functions
// over a 2D context: no React, no tokens (the caller passes the palette).
//
//   Colour   = the owning track's identity colour (the same colour as its
//              arrangement lane, mixer strip and viewer layer). Every note in a
//              pattern plays every sounding sampler slot at once, so there is no
//              per-note slot to colour by; the track is the honest identity.
//   Velocity = fill opacity (never a new colour).
//   Selection= a --ui-select ring, a 1px gap of grid, then the body in a shifted
//              fill (selectionLook). The ring sits on the grid, not on the note,
//              so it reads on every track colour, including one equal to
//              --ui-select; the fill shift still shows at full velocity.
//   Hover    = a 1px ink ring and a faint wash, drawn on the overlay (drawNoteHover).
//              It also marks the note whose Reel block is under the pointer.
//   Seam     = a note stops 1px short of its end, so two butted notes of one pitch
//              read as two (the Reel lane does the same).
//   Label    = Pitch view: the note name. Sample view: the transposition the
//              sampler applies to the reference slot's sample, in semitones
//              ("Root", "+7", "−12"), which is what pitch-sample work reads.
//   Slide    = a ramp glyph at the right end; the note keeps its colour.
//   Voice    = a note pinned to a voice (Clones) shows "V0" (the source) or
//              "V1", "V2"… (its Voice clones) at its right end, before the slide
//              glyph, when the pattern's track has Voice clones. Auto notes show
//              nothing. Text, not colour, carries the pin.
//   Ghosts   = notes of OTHER patterns placed over this pattern's first block:
//              solid grey when they play the same sample region, outlined when
//              they play another sample.

import { ticksToBeats } from '../../constants/timeline.js'
import { contrastRatio, pickLabelInk } from '../../ui-kit/colorMath.ts'
import { PITCH_MAX, pitchLabel } from './pianoRollGeometry.js'
import { drawIcon } from '../../ui-kit/icons/canvas.ts'
import { voicePinMark } from './voicePin.js'

const MINUS = '−'
const HEX6 = /^#[0-9a-f]{6}$/i

/** Semitones the sampler shifts `slot`'s sample by to sound `pitch` (Sampler.h: (midi - root) + tuning). */
export function sampleShiftSemitones(pitch, slot) {
  const root = Number.isFinite(slot?.rootNote) ? slot.rootNote : 60
  const tuning = (slot?.octave || 0) * 12 + (slot?.semitone || 0) + (slot?.coarse || 0) + (slot?.fine || 0) / 100
  return (pitch - root) + tuning
}

export function formatShift(semitones) {
  const r = Math.round(semitones * 100) / 100
  if (r === 0) return 'Root'
  const abs = Math.abs(r)
  const text = Number.isInteger(abs) ? String(abs) : abs.toFixed(1)
  return `${r > 0 ? '+' : MINUS}${text}`
}

export function noteLabel(note, labelMode, refSlot) {
  if (labelMode === 'sample') return formatShift(sampleShiftSemitones(note.pitch, refSlot))
  return pitchLabel(note.pitch)
}

/** 0..1 velocity -> fill alpha. Quiet notes stay visible; full velocity is opaque. */
export function velocityAlpha(velocity) {
  const v = Math.max(0, Math.min(1, velocity ?? 1))
  return 0.3 + 0.7 * v
}

function hexToRgb(hex) {
  const n = parseInt(hex.slice(1), 16)
  return [(n >> 16) & 255, (n >> 8) & 255, n & 255]
}

/** `fg` at `alpha` over `bg`, both #RRGGBB. */
export function mixHex(fg, bg, alpha) {
  if (!HEX6.test(fg) || !HEX6.test(bg)) return HEX6.test(fg) ? fg : '#808080'
  const a = hexToRgb(fg)
  const b = hexToRgb(bg)
  const c = a.map((v, i) => Math.round(v * alpha + b[i] * (1 - alpha)))
  return `#${c.map((v) => v.toString(16).padStart(2, '0')).join('')}`
}

function rgba(hex, alpha) {
  if (!HEX6.test(hex)) return hex
  const [r, g, b] = hexToRgb(hex)
  return `rgba(${r}, ${g}, ${b}, ${alpha.toFixed(3)})`
}

// How far a selected note's fill moves from its track colour, and the least that
// counts as visible: 1.2:1 is about one step of the grey ramp (g3 to g4), which is
// what the Reel lane's selected block moves by.
const SELECT_SHIFT = 0.45
const SELECT_MIN_CONTRAST = 1.2

/**
 * The fill of a SELECTED note, from its track colour alone. The colour moves
 * toward the theme's ink (away from the ground: lighter in dark themes, darker in
 * light ones), like the Reel lane's selected block. A colour already too close
 * to ink for that to show moves toward the ground instead, so the selected fill
 * differs from the unselected one by at least SELECT_MIN_CONTRAST on any colour.
 * All three are #RRGGBB.
 */
export function selectionFill(color, ink, ground) {
  const toInk = mixHex(ink, color, SELECT_SHIFT)
  if (contrastRatio(toInk, color) >= SELECT_MIN_CONTRAST) return toInk
  return mixHex(ground, color, SELECT_SHIFT)
}

/**
 * Build the note style for a redraw: identity colour, label inks per velocity
 * bucket (the label is solved against the composited fill, not the raw hue).
 * `dpr` snaps the selection ring to whole device pixels.
 */
export function noteStyle({ color, palette, labelMode = 'pitch', refSlot = null, voiceCount = 0, dpr = 1 }) {
  const base = HEX6.test(color) ? color : (HEX6.test(palette.value) ? palette.value : '#33CED6')
  const ground = HEX6.test(palette.g0) ? palette.g0 : '#141414'
  const light = HEX6.test(palette.ink) ? palette.ink : '#E6E6E6'
  const dark = HEX6.test(palette.g1) ? palette.g1 : '#1B1B1B'
  const selectFill = selectionFill(base, light, ground)
  const inkCache = new Map()
  return {
    color: base,
    selectFill,
    labelMode,
    refSlot,
    voiceCount,
    select: palette.select,
    hoverRing: light,
    // The wash is the ink that shows on this colour, so a hover reads on light and dark notes.
    hoverWash: rgba(pickLabelInk(base, light, dark).ink, 0.16),
    dpr: dpr > 0 ? dpr : 1,
    font: palette.font,
    ghostFill: palette.g4,
    ghostStroke: palette.boundary,
    inkFor(alpha, selected = false) {
      const key = Math.round(alpha * 20) + (selected ? 100 : 0)
      let ink = inkCache.get(key)
      if (!ink) {
        const fill = mixHex(selected ? selectFill : base, ground, Math.round(alpha * 20) / 20)
        const best = pickLabelInk(fill, light, dark)
        // Near mid lightness neither ramp ink reaches 4.5:1; the absolute ends
        // always do (worst case about 4.58:1), so they are the last resort.
        ink = best.ratio >= 4.5 ? best.ink : pickLabelInk(fill, '#FFFFFF', '#000000').ink
        inkCache.set(key, ink)
      }
      return ink
    },
  }
}

function drawSlideGlyph(ctx, x, y, h, ink) {
  // XLETH's slide glyph (a rising ramp with a cap), from the shared icon table.
  const s = Math.max(6, Math.min(10, h - 2))
  drawIcon(ctx, 'xleth-slide', x, y + (h - s) / 2, s, ink)
}

/** A note's painted width: 1px short of its full width (the seam), unless it is a sliver. */
export function noteDrawWidth(wid) {
  return wid > 3 ? wid - 1 : wid
}

/** A body smaller than this (either way) has no room for ring + gap + fill. */
const RING_GAP_MIN = 8
/** Smaller than this, the whole sliver takes the ring colour (as in the Reel lane). */
const RING_MIN = 4

// A selected note: ring, a gap the grid shows through, then the shifted fill.
// `rowY` / `rowH` are the note's whole pitch row. The ring takes the row's own
// 1px margins top and bottom, so the body gives up one pixel there, not two, and
// the label keeps its room. A row or note too small for a gap keeps the plain
// body with the ring on its edge. Edges are snapped to device pixels and drawn
// as filled bars (no half-pixel stroke), so the ring is crisp at 100 / 125 /
// 150 % and during a drag.
function drawSelectedBody(ctx, x, rowY, w, rowH, alpha, style) {
  const dpr = style.dpr || 1
  const t = Math.max(1, Math.round(dpr)) / dpr
  const gap = w >= RING_GAP_MIN && rowH >= RING_GAP_MIN
  const y = gap ? rowY : rowY + 1
  const h = gap ? rowH : Math.max(1, rowH - 2)
  const x0 = Math.round(x * dpr) / dpr
  const y0 = Math.round(y * dpr) / dpr
  const rw = Math.max(t, Math.round((x + w) * dpr) / dpr - x0)
  const rh = Math.max(t, Math.round((y + h) * dpr) / dpr - y0)
  if (rw < RING_MIN || rh < RING_MIN) {
    ctx.fillStyle = style.select
    ctx.fillRect(x0, y0, rw, rh)
    return
  }
  const inset = gap ? t * 2 : 0
  ctx.fillStyle = rgba(style.selectFill, alpha)
  ctx.fillRect(x0 + inset, y0 + inset, rw - inset * 2, rh - inset * 2)
  ctx.fillStyle = style.select
  ctx.fillRect(x0, y0, rw, t)
  ctx.fillRect(x0, y0 + rh - t, rw, t)
  ctx.fillRect(x0, y0 + t, t, rh - t * 2)
  ctx.fillRect(x0 + rw - t, y0 + t, t, rh - t * 2)
}

/**
 * The hover mark for one note, drawn on the overlay over the note itself: a
 * faint wash and (unless the note already wears the selection ring) a 1px ink
 * ring. `edge` adds a grip at the right end: the pointer is on the resize zone.
 * Also marks the note whose Reel block is under the pointer in the arrangement.
 */
export function drawNoteHover(ctx, w, h, note, ppb, pps, scrollX, scrollY, style, { selected = false, edge = false } = {}) {
  const x = ticksToBeats(note.positionTicks) * ppb - scrollX
  const dw = noteDrawWidth(Math.max(2, ticksToBeats(note.durationTicks) * ppb))
  const y = (PITCH_MAX - note.pitch) * pps - scrollY + 1
  const bodyH = Math.max(1, pps - 2)
  if (x + dw < 0 || x > w || y + bodyH < 0 || y > h) return
  ctx.fillStyle = style.hoverWash
  ctx.fillRect(x, y, dw, bodyH)
  if (!selected && dw >= 3 && bodyH >= 3) {
    ctx.lineWidth = 1
    ctx.strokeStyle = style.hoverRing
    ctx.strokeRect(x + 0.5, y + 0.5, dw - 1, bodyH - 1)
  }
  if (edge && dw >= 8 && bodyH >= 6) {
    // In the label ink, which is solved against this note's own fill.
    ctx.fillStyle = style.inkFor(Math.min(1, velocityAlpha(note.velocity) + (selected ? 0.25 : 0)), selected)
    const inset = selected ? 3 : 2
    ctx.fillRect(x + dw - inset - 2, y + inset, 2, bodyH - inset * 2)
  }
}

/**
 * Draw notes. `hiddenIds` are lifted off this layer while being dragged (the
 * overlay draws them at their preview position through this same function).
 */
export function drawNotes(ctx, w, h, notes, selectedNoteIds, ppb, pps, scrollX, scrollY, style, hiddenIds) {
  const bodyH = Math.max(1, pps - 2)
  const labelPx = bodyH >= 13 ? 11 : 10
  const showLabels = bodyH >= 10
  if (showLabels) {
    ctx.font = `500 ${labelPx}px ${style.font}`
    ctx.textBaseline = 'middle'
    ctx.textAlign = 'left'
  }
  for (let i = 0; i < notes.length; i++) {
    const note = notes[i]
    if (hiddenIds?.has(note.id)) continue
    const x = ticksToBeats(note.positionTicks) * ppb - scrollX
    const wid = Math.max(2, ticksToBeats(note.durationTicks) * ppb)
    const y = (PITCH_MAX - note.pitch) * pps - scrollY
    if (x + wid < 0 || x > w || y + pps < 0 || y > h) continue

    const selected = selectedNoteIds?.has(note.id)
    const alpha = Math.min(1, velocityAlpha(note.velocity) + (selected ? 0.25 : 0))
    // The seam: 1px short of the end, so butted notes of one pitch read as two.
    const dw = noteDrawWidth(wid)
    if (selected) {
      drawSelectedBody(ctx, x, y, dw, pps, alpha, style)
    } else {
      ctx.fillStyle = rgba(style.color, alpha)
      ctx.fillRect(x, y + 1, dw, bodyH)
      ctx.lineWidth = 1
      ctx.strokeStyle = style.color
      ctx.strokeRect(x + 0.5, y + 1.5, dw - 1, bodyH - 1)
    }

    if (!showLabels) continue
    const ink = style.inkFor(alpha, selected)
    const glyphW = note.isSlide && wid >= 14 ? 10 : 0
    if (glyphW) drawSlideGlyph(ctx, x + dw - glyphW, y + 1, bodyH, ink)
    const text = noteLabel(note, style.labelMode, style.refSlot)
    const room = wid - 6 - glyphW
    if (room <= 0) continue
    const tw = ctx.measureText?.(text)?.width ?? 0
    // The voice pin sits at the right end. The note name wins when both do not fit.
    const mark = style.voiceCount > 0 ? voicePinMark(note, style.voiceCount) : null
    const mw = mark ? (ctx.measureText?.(mark)?.width ?? 0) : 0
    const nameFits = tw <= room
    const markFits = mark && (nameFits ? tw + 4 + mw <= room : mw <= room)
    if (!nameFits && !markFits) continue
    ctx.fillStyle = ink
    if (nameFits) ctx.fillText(text, x + 3, y + pps / 2 + 0.5)
    if (markFits) ctx.fillText(mark, x + wid - 3 - glyphW - mw, y + pps / 2 + 0.5)
  }
}

/** Ghost blocks: solid grey (same sample region) or outlined (another sample). Never hit-tested. */
export function drawGhosts(ctx, w, h, ghosts, ppb, pps, scrollX, scrollY, style) {
  if (!ghosts?.length) return
  const bodyH = Math.max(1, pps - 2)
  ctx.lineWidth = 1
  for (const g of ghosts) {
    const x = ticksToBeats(g.positionTicks) * ppb - scrollX
    const wid = Math.max(2, ticksToBeats(g.durationTicks) * ppb)
    const y = (PITCH_MAX - g.pitch) * pps - scrollY
    if (x + wid < 0 || x > w || y + pps < 0 || y > h) continue
    if (g.kind === 'same') {
      ctx.fillStyle = style.ghostFill
      ctx.fillRect(x, y + 1, wid, bodyH)
    } else {
      ctx.strokeStyle = style.ghostStroke
      ctx.strokeRect(x + 0.5, y + 1.5, wid - 1, bodyH - 1)
    }
  }
}

/**
 * Notes of other patterns that sound while this pattern's FIRST block plays,
 * mapped into this pattern's tick space. Blocks loop when loopEnabled and
 * longer than their pattern; a block's offset trims its left edge.
 *   blocks: getPatternBlocks() rows; patternsById: { [id]: getPattern() }.
 */
export function buildGhostNotes({ patternId, pattern, blocks, patternsById, maxNotes = 4000 }) {
  const out = []
  if (patternId == null || !Array.isArray(blocks) || !pattern) return out
  const anchor = blocks
    .filter((b) => b.patternId === patternId)
    .sort((a, b) => a.positionTicks - b.positionTicks)[0]
  if (!anchor) return out
  const winStart = anchor.positionTicks
  const winEnd = anchor.positionTicks + anchor.durationTicks
  const toLocal = (T) => T - anchor.positionTicks + (anchor.offsetTicks || 0)
  const region = pattern.regionId
  for (const b of blocks) {
    if (b.patternId === patternId) continue
    const bStart = b.positionTicks
    const bEnd = b.positionTicks + b.durationTicks
    if (bEnd <= winStart || bStart >= winEnd) continue
    const other = patternsById?.[b.patternId]
    if (!other?.notes?.length) continue
    const kind = region != null && region >= 0 && other.regionId === region ? 'same' : 'other'
    const len = other.lengthTicks > 0 ? other.lengthTicks : 0
    const offset = b.offsetTicks || 0
    // Timeline T of pattern tick u in loop k: bStart + (u + k*len) - offset.
    const loops = b.loopEnabled && len > 0 ? Math.ceil((b.durationTicks + offset) / len) : 1
    for (let k = 0; k < loops; k++) {
      for (const n of other.notes) {
        const u = n.positionTicks + k * len
        if (u < offset || u >= offset + b.durationTicks) continue
        const T = bStart + (u - offset)
        if (T >= winEnd || T + n.durationTicks <= winStart) continue
        const end = Math.min(T + n.durationTicks, bEnd)
        out.push({ positionTicks: toLocal(T), durationTicks: Math.max(1, end - T), pitch: n.pitch, kind, patternId: b.patternId })
        if (out.length >= maxNotes) return out
      }
    }
  }
  return out
}
