import { describe, expect, it, vi } from 'vitest'
import {
  buildGhostNotes, drawNoteHover, drawNotes, formatShift, mixHex, noteDrawWidth, noteLabel, noteStyle,
  sampleShiftSemitones, selectionFill, velocityAlpha,
} from '../pianoRollNotes.js'
import { contrastRatio } from '../../../ui-kit/colorMath.ts'

const PALETTE = {
  g0: '#141414', g1: '#1B1B1B', g4: '#3A3A3A', boundary: '#747474', ink: '#E6E6E6',
  value: '#33CED6', select: '#33CED6', font: 'sans-serif',
}

describe('Sample view label', () => {
  it('is the transposition the sampler applies: (pitch - root) + slot tuning', () => {
    expect(sampleShiftSemitones(67, { rootNote: 60 })).toBe(7)
    expect(sampleShiftSemitones(60, { rootNote: 60, octave: -1 })).toBe(-12)
    expect(sampleShiftSemitones(60, { rootNote: 62, semitone: 2, fine: 50 })).toBe(0.5)
    expect(sampleShiftSemitones(60, null)).toBe(0)   // no slot: root assumed C4
  })

  it('formats with a true minus and says Root at zero', () => {
    expect(formatShift(0)).toBe('Root')
    expect(formatShift(7)).toBe('+7')
    expect(formatShift(-12)).toBe('−12')
    expect(formatShift(0.5)).toBe('+0.5')
  })

  it('switches between pitch and sample labels', () => {
    const note = { pitch: 64 }
    expect(noteLabel(note, 'pitch', { rootNote: 60 })).toBe('E4')
    expect(noteLabel(note, 'sample', { rootNote: 60 })).toBe('+4')
  })
})

describe('note style', () => {
  it('maps velocity to opacity, never below 0.3', () => {
    expect(velocityAlpha(0)).toBeCloseTo(0.3)
    expect(velocityAlpha(1)).toBeCloseTo(1)
    expect(velocityAlpha(undefined)).toBeCloseTo(1)
  })

  it('solves the label ink against the composited fill, at least 4.5:1', () => {
    for (const color of ['#58B2CE', '#8D72E3', '#C7C368', '#DB6E3B', '#D76A8F']) {
      const style = noteStyle({ color, palette: PALETTE })
      for (const a of [0.3, 0.6, 1]) {
        const fill = mixHex(color, PALETTE.g0, Math.round(a * 20) / 20)
        expect(contrastRatio(fill, style.inkFor(a))).toBeGreaterThanOrEqual(4.5)
      }
    }
  })

  it('falls back to the value colour when the pattern is not placed', () => {
    expect(noteStyle({ color: null, palette: PALETTE }).color).toBe('#33CED6')
  })

  it('draws a label only when it fits, and rings the selection in the select colour', () => {
    const { ctx, calls } = recordingCtx()
    const style = noteStyle({ color: '#58B2CE', palette: PALETTE })
    const notes = [
      { id: 1, positionTicks: 0, durationTicks: 960, pitch: 60, velocity: 1 },   // 80px wide
      { id: 2, positionTicks: 960, durationTicks: 60, pitch: 60, velocity: 1 },  // 5px wide
    ]
    drawNotes(ctx, 800, 400, notes, new Set([1]), 80, 14, 0, (131 - 70) * 14, style)
    const texts = calls.filter((c) => c[0] === 'fillText').map((c) => c[1])
    expect(texts).toEqual(['C4'])
    expect(filledIn(calls, '#33CED6').length).toBe(4)   // the four bars of the ring
  })
})

// A 2D context that records every call and every property write, in order.
function recordingCtx() {
  const calls = []
  const ctx = new Proxy({}, {
    get: (t, p) => (p in t ? t[p] : p === 'measureText' ? (s) => ({ width: s.length * 6 }) : (...a) => calls.push([p, ...a])),
    set: (t, p, v) => { t[p] = v; calls.push(['set', p, v]); return true },
  })
  return { ctx, calls }
}

/** The fillRect calls made while fillStyle was `colour`, as [x, y, w, h]. */
function filledIn(calls, colour) {
  const out = []
  let fill = null
  for (const c of calls) {
    if (c[0] === 'set' && c[1] === 'fillStyle') fill = c[2]
    else if (c[0] === 'fillRect' && fill === colour) out.push(c.slice(1))
  }
  return out
}

describe('selected notes', () => {
  // Track colours across the wheel, plus the cases a fixed outline loses on:
  // a colour equal to the select colour, near-white, near-black, and the pink
  // of the recording this fix came from.
  const COLOURS = ['#58B2CE', '#8D72E3', '#C7C368', '#DB6E3B', '#D76A8F', '#E85BB0', '#33CED6', '#FFFFFF', '#F4F0D0', '#101010', '#FFE94A', '#3A7D44']

  it('shifts the fill visibly on every track colour, in light and dark themes', () => {
    for (const [ink, ground] of [['#E6E6E6', '#141414'], ['#1A1A1A', '#F2F2F2']]) {
      for (const color of COLOURS) {
        const fill = selectionFill(color, ink, ground)
        expect(contrastRatio(fill, color), `${color} on ${ground}`).toBeGreaterThanOrEqual(1.2)
      }
    }
  })

  it('moves toward ink (lighter in a dark theme), and away from it only when there is no room', () => {
    const lum = (hex) => contrastRatio(hex, '#000000')
    expect(lum(selectionFill('#D76A8F', '#E6E6E6', '#141414'))).toBeGreaterThan(lum('#D76A8F'))
    expect(lum(selectionFill('#FFFFFF', '#E6E6E6', '#141414'))).toBeLessThan(lum('#FFFFFF'))
  })

  it('keeps the label readable on the shifted fill', () => {
    for (const color of COLOURS) {
      const style = noteStyle({ color, palette: PALETTE })
      for (const a of [0.55, 1]) {
        const fill = mixHex(style.selectFill, PALETTE.g0, Math.round(a * 20) / 20)
        expect(contrastRatio(fill, style.inkFor(a, true)), color).toBeGreaterThanOrEqual(4.5)
      }
    }
  })

  it('is a ring on the grid, a gap, then the body: the ring never touches the note colour', () => {
    // A note whose colour IS the select colour: a plain outline would vanish.
    const { ctx, calls } = recordingCtx()
    const style = noteStyle({ color: '#33CED6', palette: PALETTE })
    const note = { id: 1, positionTicks: 0, durationTicks: 960, pitch: 60, velocity: 1 }   // x 0..80, row y 140..154
    drawNotes(ctx, 800, 400, [note], new Set([1]), 80, 14, 0, (131 - 70) * 14, style)
    const ring = filledIn(calls, '#33CED6')
    // The ring is the row's outer pixel all round (79 wide: one short for the seam).
    expect(ring).toEqual([[0, 140, 79, 1], [0, 153, 79, 1], [0, 141, 1, 12], [78, 141, 1, 12]])
    const body = calls.filter((c) => c[0] === 'fillRect').map((c) => c.slice(1)).filter((r) => !ring.some((b) => b.join() === r.join()))
    // The body starts 2px in: one pixel of grid shows between it and the ring.
    expect(body).toEqual([[2, 142, 75, 10]])
  })

  it('snaps the ring to device pixels at a fractional zoom and scale', () => {
    const { ctx, calls } = recordingCtx()
    const style = noteStyle({ color: '#D76A8F', palette: PALETTE, dpr: 1.5 })
    const note = { id: 1, positionTicks: 100, durationTicks: 960, pitch: 60, velocity: 1 }
    drawNotes(ctx, 800, 400, [note], new Set([1]), 77.3, 14, 3.7, (131 - 70) * 14, style)
    for (const [x, y, w, h] of filledIn(calls, '#33CED6')) {
      for (const v of [x, y, x + w, y + h]) expect(Math.abs(v * 1.5 - Math.round(v * 1.5))).toBeLessThan(1e-6)
    }
  })

  it('a sliver too small for a ring takes the select colour whole', () => {
    const { ctx, calls } = recordingCtx()
    const style = noteStyle({ color: '#D76A8F', palette: PALETTE })
    const note = { id: 1, positionTicks: 0, durationTicks: 30, pitch: 60, velocity: 1 }   // 2.5px wide
    drawNotes(ctx, 800, 400, [note], new Set([1]), 80, 14, 0, (131 - 70) * 14, style)
    expect(filledIn(calls, '#33CED6')).toHaveLength(1)
  })
})

describe('note seams and hover', () => {
  it('stops 1px short so two butted notes of one pitch show a seam', () => {
    expect(noteDrawWidth(80)).toBe(79)
    expect(noteDrawWidth(3)).toBe(3)   // a sliver keeps its width
    const { ctx, calls } = recordingCtx()
    const style = noteStyle({ color: '#58B2CE', palette: PALETTE })
    const notes = [
      { id: 1, positionTicks: 0, durationTicks: 960, pitch: 60, velocity: 1 },
      { id: 2, positionTicks: 960, durationTicks: 960, pitch: 60, velocity: 1 },
    ]
    drawNotes(ctx, 800, 400, notes, new Set(), 80, 14, 0, (131 - 70) * 14, style)
    const bodies = calls.filter((c) => c[0] === 'fillRect').map((c) => c.slice(1))
    expect(bodies).toEqual([[0, 141, 79, 12], [80, 141, 79, 12]])   // x = 79 is left unpainted
  })

  it('hover is a wash plus an ink ring; a selected note keeps its own ring; the edge adds a grip', () => {
    const style = noteStyle({ color: '#58B2CE', palette: PALETTE })
    const note = { id: 1, positionTicks: 0, durationTicks: 960, pitch: 60, velocity: 1 }
    const args = [800, 400, note, 80, 14, 0, (131 - 70) * 14, style]

    const plain = recordingCtx()
    drawNoteHover(plain.ctx, ...args)
    expect(plain.calls.filter((c) => c[0] === 'fillRect')).toHaveLength(1)
    expect(plain.calls.some((c) => c[0] === 'set' && c[1] === 'strokeStyle' && c[2] === PALETTE.ink)).toBe(true)
    expect(plain.calls.filter((c) => c[0] === 'strokeRect')).toHaveLength(1)

    const selected = recordingCtx()
    drawNoteHover(selected.ctx, ...args, { selected: true })
    expect(selected.calls.filter((c) => c[0] === 'strokeRect')).toHaveLength(0)

    const edge = recordingCtx()
    drawNoteHover(edge.ctx, ...args, { edge: true })
    const grip = edge.calls.filter((c) => c[0] === 'fillRect')[1].slice(1)
    expect(grip).toEqual([75, 143, 2, 8])   // 2px bar inside the right end
  })

  it('draws nothing for a note outside the viewport', () => {
    const style = noteStyle({ color: '#58B2CE', palette: PALETTE })
    const { ctx, calls } = recordingCtx()
    drawNoteHover(ctx, 800, 400, { id: 1, positionTicks: 960 * 40, durationTicks: 960, pitch: 60 }, 80, 14, 0, (131 - 70) * 14, style)
    expect(calls.filter((c) => c[0] === 'fillRect' || c[0] === 'strokeRect')).toHaveLength(0)
  })
})

describe('ghost notes', () => {
  const pattern = { id: 1, regionId: 5, lengthTicks: 3840, notes: [] }
  const blocks = [
    { id: 10, trackId: 1, patternId: 1, positionTicks: 3840, durationTicks: 3840, offsetTicks: 0, loopEnabled: false },
    { id: 11, trackId: 2, patternId: 2, positionTicks: 1920, durationTicks: 7680, offsetTicks: 0, loopEnabled: true },
    { id: 12, trackId: 3, patternId: 3, positionTicks: 3840, durationTicks: 3840, offsetTicks: 480, loopEnabled: false },
    { id: 13, trackId: 4, patternId: 4, positionTicks: 9000, durationTicks: 960, offsetTicks: 0, loopEnabled: false },
  ]
  const patternsById = {
    2: { id: 2, regionId: 5, lengthTicks: 1920, notes: [{ positionTicks: 0, durationTicks: 240, pitch: 60 }] },
    3: { id: 3, regionId: 9, lengthTicks: 3840, notes: [{ positionTicks: 480, durationTicks: 240, pitch: 72 }, { positionTicks: 0, durationTicks: 240, pitch: 50 }] },
    4: { id: 4, regionId: 5, lengthTicks: 960, notes: [{ positionTicks: 0, durationTicks: 240, pitch: 40 }] },
  }

  it('maps overlapping patterns into this pattern\'s ticks, solid for the same sample, outline for another', () => {
    const ghosts = buildGhostNotes({ patternId: 1, pattern, blocks, patternsById })
    // Pattern 2 loops every 1920 from timeline 1920: hits at 3840 and 5760 -> local 0 and 1920.
    const same = ghosts.filter((g) => g.kind === 'same').map((g) => g.positionTicks)
    expect(same).toEqual([0, 1920])
    // Pattern 3 is trimmed by 480: its note at 480 lands on the block start; the note at 0 is cut.
    const other = ghosts.filter((g) => g.kind === 'other')
    expect(other).toEqual([expect.objectContaining({ positionTicks: 0, durationTicks: 240, pitch: 72, kind: 'other' })])
    // Pattern 4 does not overlap the anchor block.
    expect(ghosts.some((g) => g.pitch === 40)).toBe(false)
  })

  it('is empty when the pattern is not placed', () => {
    expect(buildGhostNotes({ patternId: 7, pattern, blocks, patternsById })).toEqual([])
  })
})

vi.mock('../../../theming/tokenValue.ts', () => ({ tokenValue: () => '' }))
