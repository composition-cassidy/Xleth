// How a clip's pan (-1..1) reads and is typed, for the Inspector, the clip menu
// and the timeline chip.

import { parsePan } from '../mixer/mixerMath.js'

/** "50% L", "C", "50% R". */
export function formatClipPan(pan) {
  const pct = Math.round(Math.abs(pan ?? 0) * 100)
  if (!pct) return 'C'
  return `${pct}% ${pan < 0 ? 'L' : 'R'}`
}

/** Accepts what formatClipPan prints, plus everything the mixer's pan accepts. Null when it is not a pan. */
export function parseClipPan(text) {
  const s = String(text).replace('%', '').trim()
  const m = /^(\d+(?:\.\d+)?)\s*([lr])$/i.exec(s)
  return parsePan(m ? `${m[2]}${m[1]}` : s)
}

/** The clip menu's choices for a whole selection. */
export const CLIP_PAN_CHOICES = [
  { label: 'Left 100%', pan: -1 },
  { label: 'Left 50%', pan: -0.5 },
  { label: 'Centre', pan: 0 },
  { label: 'Right 50%', pan: 0.5 },
  { label: 'Right 100%', pan: 1 },
]
