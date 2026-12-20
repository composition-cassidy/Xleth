// The waveform's four handles: which one a press takes, how a drag moves it, and
// what a reset writes. Pure: the canvas (SamplerWaveform.jsx) draws and wires
// these, the tests check them.

import { DEFAULT_FINE } from '../../ui-kit/valueDragCore'
import { formatSamplePosition, sampleCountText } from './samplerFormat.js'

// Reach on each side of a handle's line, in CSS px (a 16px target).
export const HANDLE_HIT = 8

export const HANDLE_NAMES = {
  smpStart: 'Trim start', smpEnd: 'Trim end', loopStart: 'Loop start', loopEnd: 'Loop end',
}

// Of a start/end pair, the one within reach and nearest; a tie goes to the side the press is on.
function nearest(x, xs, xe, startId, endId) {
  const ds = Math.abs(x - xs)
  const de = Math.abs(x - xe)
  if (ds > HANDLE_HIT && de > HANDLE_HIT) return null
  if (ds !== de) return ds < de ? startId : endId
  return x < xs ? startId : endId
}

/**
 * The handle a press at (x, y) takes, or null. x positions are canvas px; y is
 * measured from the top of the waveform area, `waveH` tall.
 *
 * Rule: a handle is taken within HANDLE_HIT px of its line. Where a trim and a
 * loop handle are both within reach, TRIM wins, except in the lower half of the
 * waveform while the loop plays: trim caps are at the top, loop flags at the
 * bottom, so each is taken from its own end. A loop that does not play never
 * takes a press from a trim handle.
 */
export function pickHandle({ x, y, waveH, trimStartX, trimEndX, loopStartX, loopEndX, loopActive }) {
  const trim = nearest(x, trimStartX, trimEndX, 'smpStart', 'smpEnd')
  const loop = loopStartX == null ? null : nearest(x, loopStartX, loopEndX, 'loopStart', 'loopEnd')
  if (trim && loop) return loopActive && y >= waveH / 2 ? loop : trim
  return trim || loop
}

// ── Drag: grab-relative, the kit's drag law (ui-kit/valueDragCore) ────────────
// The handle keeps its offset from the pointer. Shift is fine (x0.1); the flag
// is "Shift now or at press", and when it flips the anchor is rebased, so the
// handle never jumps. `usedFine` is kept: a finely placed point is not snapped.
export function beginHandleDrag(value, x, shift) {
  return { x0: x, v0: value, fine: !!shift, initialFine: !!shift, usedFine: !!shift }
}

/** Advance the drag to pointer x; mutates `d` and returns the (unrounded) sample position. */
export function moveHandleDrag(d, x, shift, samplesPerPx) {
  const fineNow = !!shift || d.initialFine
  if (fineNow !== d.fine) {
    d.v0 += (x - d.x0) * samplesPerPx * (d.fine ? DEFAULT_FINE : 1)
    d.x0 = x
    d.fine = fineNow
  }
  if (fineNow) d.usedFine = true
  return d.v0 + (x - d.x0) * samplesPerPx * (d.fine ? DEFAULT_FINE : 1)
}

/**
 * What resetting one handle writes: trim start to the first sample (the end
 * stays where it is), trim end to the end of the sample, loop start to 0, loop
 * end to the end. 0 is the engine's "to the end" for smpLength and loopEnd.
 */
export function resetHandle(handle, { smpStart, smpLength, loopStart, loopEnd, numSamples }) {
  const toEnd = (v) => (v >= numSamples ? 0 : v)
  switch (handle) {
    case 'smpStart': return { smpStart: 0, smpLength: smpLength > 0 ? toEnd(smpStart + smpLength) : 0 }
    case 'smpEnd': return { smpStart, smpLength: 0 }
    case 'loopStart': return { loopStart: 0, loopEnd: toEnd(loopEnd) }
    case 'loopEnd': return { loopStart, loopEnd: 0 }
    default: return null
  }
}

/** "Trim end 649 ms · 31,152 samples · trim 649 ms": the handle's value, and the span it bounds. */
export function handleReadout(handle, { start, end }, rate) {
  const v = handle === 'smpStart' || handle === 'loopStart' ? start : end
  const span = handle.startsWith('smp') ? 'trim' : 'loop'
  return `${HANDLE_NAMES[handle]} ${formatSamplePosition(v, rate)} · ${sampleCountText(v)} · ${span} ${formatSamplePosition(end - start, rate)}`
}
