// The loop seam as the engine plays it (Sampler.cpp, the xfade clamp and the
// Forward wrap). Pure: the waveform draws from these, the tests check them.

/**
 * Crossfade length in samples, clamped as the engine clamps it: at most half
 * the loop, the fade-out read [loopEnd - N, loopEnd] stays inside the trim, and
 * so does the fade-in source [loopStart, loopStart + N]. Ping-pong (mode 1)
 * reflects instead of jumping, so it has none.
 */
export function crossfadeLength({ crossfadeSamples, loopStart, loopEnd, trimStart, trimEnd, loopMode = 0 }) {
  if (loopMode === 1 || !(crossfadeSamples > 0)) return 0
  let n = Math.min(crossfadeSamples, Math.floor(Math.max(0, loopEnd - loopStart) / 2))
  n = Math.min(n, Math.max(0, loopEnd - trimStart))
  n = Math.min(n, Math.max(0, trimEnd - loopStart))
  return Math.max(0, Math.floor(n))
}

/**
 * What plays over [loopEnd - n, loopEnd] on a Forward loop, as one waveform
 * column [min, max, rms] for the samples [s0, s1) of `raw` (the whole slot):
 * the outgoing audio there by cos, the incoming audio (read n samples on from
 * loopStart) by sin, an equal-power quarter-sine. Null when the column misses
 * the zone.
 */
export function seamColumn(raw, loopStart, loopEnd, n, s0, s1) {
  const base = loopEnd - n
  const a = Math.max(base, Math.floor(s0))
  const b = Math.min(loopEnd, raw.length, Math.ceil(s1))
  if (!(n > 0) || a >= b) return null
  let lo = Infinity
  let hi = -Infinity
  let sq = 0
  for (let i = a; i < b; i++) {
    const p = ((i - base) / n) * (Math.PI / 2)
    const v = raw[i] * Math.cos(p) + raw[loopStart + (i - base)] * Math.sin(p)
    if (v < lo) lo = v
    if (v > hi) hi = v
    sq += v * v
  }
  return [lo, hi, Math.sqrt(sq / (b - a))]
}
