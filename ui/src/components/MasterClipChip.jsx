import { useEffect, useState } from 'react'
import { formatValue } from '../ui-kit'
import { METER_FLOOR_DB, raiseMasterPeakHold, resetMasterPeakHold, subscribeMasterPeakHold } from './mixer/mixerMeterBus.js'
import styles from './MasterClipChip.module.css'

const POLL_MS = 250

/** { samples, peakDb } from an audio.getMasterPeak reply, or null when nothing has clipped. */
export function clipFromReply(reply) {
  const samples = Number(reply?.clippedSamples)
  const peak = Number(reply?.clipPeak)
  if (!(samples > 0) || !(peak > 0)) return null
  return { samples, peakDb: 20 * Math.log10(peak) }
}

const sameClip = (a, b) => a === b || (a && b && a.samples === b.samples && a.peakDb === b.peakDb)

/**
 * "Clip +5.9 dB" in the transport bar once the master output has gone over 0 dBFS since the
 * last reset, so an over is seen with the Mixer closed. The engine counts the samples its safety
 * clamp cut flat; nothing here changes the sound. Click resets it together with the Master
 * strip's max peak (one reset for every "over" on the master).
 */
export default function MasterClipChip() {
  const [clip, setClip] = useState(null)

  useEffect(() => {
    let live = true
    let timer = 0
    let resets = 0
    const tick = async () => {
      const asked = resets
      try {
        const next = clipFromReply(await window.xleth?.audio?.getMasterPeak?.())
        // A reply that left before a reset would bring back what the reset cleared.
        if (live && asked === resets) {
          setClip((prev) => (sameClip(prev, next) ? prev : next))
          // The engine holds the exact peak; the Master strip's poll only sees one block in each.
          if (next) raiseMasterPeakHold(next.peakDb)
        }
      } catch { /* keep what is shown; the next poll tries again */ }
      if (live) timer = setTimeout(tick, POLL_MS)
    }
    tick()
    // A reset from the Master strip or the loudness dock hides the chip at once.
    const unsub = subscribeMasterPeakHold((db) => { if (db <= METER_FLOOR_DB) { resets += 1; setClip(null) } })
    return () => { live = false; clearTimeout(timer); unsub() }
  }, [])

  if (!clip) return null
  const level = formatValue(clip.peakDb, 'dB', { decimals: 1, signed: true })
  const count = clip.samples.toLocaleString('en-US')
  return (
    <button
      type="button"
      className={styles.chip}
      data-testid="transport-clip"
      aria-label={`Master clipped: ${count} samples since reset, peak ${level}. Activate to reset`}
      data-hint={`The master output went over 0 dBFS and was cut flat: ${count} sample${clip.samples === 1 ? '' : 's'} since the last reset, peaking at ${level}. Playback is not limited or changed.`}
      data-hint-mods="Click: reset, with the Master strip's max peak"
      onClick={() => { setClip(null); resetMasterPeakHold() }}
    >
      <span className={styles.word}>Clip</span>
      <span className={styles.level}>{level}</span>
    </button>
  )
}
