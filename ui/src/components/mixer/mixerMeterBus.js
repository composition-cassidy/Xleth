// Fan-out from the mixer's ONE existing peak-poll loop (MixerPanel) to the kit
// Meters. It adds no timer: publishMeters() is called right after the loop merges
// a getAllPeaks reply into peaksSnapshot, and each kit Meter then animates its own
// ballistics on requestAnimationFrame (and sleeps when settled).
// The master's max peak is kept here too, fed by the same call.

export const METER_FLOOR_DB = -120

const subscribers = new Map() // key ('master' | String(trackId)) -> Set<push>

export function peakToDb(peak) {
  if (!Number.isFinite(peak) || peak <= 0) return METER_FLOOR_DB
  return Math.max(METER_FLOOR_DB, 20 * Math.log10(peak))
}

/** Subscribe a kit Meter's `push` to one strip. Returns the unsubscribe. */
export function subscribeMeter(key, push) {
  const k = String(key)
  let set = subscribers.get(k)
  if (!set) { set = new Set(); subscribers.set(k, set) }
  set.add(push)
  return () => {
    set.delete(push)
    if (set.size === 0) subscribers.delete(k)
  }
}

/** [L, R] in dB for a snapshot entry; a silent floor when there is no telemetry. */
export function levelsOf(entry) {
  if (!entry || !entry.hasTelemetry) return [METER_FLOOR_DB, METER_FLOOR_DB]
  return [peakToDb(entry.peakL), peakToDb(entry.peakR)]
}

// ── Master max peak ──────────────────────────────────────────────────────────
// The highest master level since the last reset. It lives here, not in the strip, so hiding
// the mixer (which unmounts the strip) does not silently clear an "Over", and so the
// loudness dock's reset can clear it along with its own held values.
let masterPeakHoldDb = METER_FLOOR_DB
const holdListeners = new Set()

function setMasterPeakHold(db) {
  masterPeakHoldDb = db
  for (const fn of holdListeners) fn(db)
}

export function masterPeakHold() {
  return masterPeakHoldDb
}

/** Called with the new hold whenever it rises or is reset (METER_FLOOR_DB). Returns the unsubscribe. */
export function subscribeMasterPeakHold(fn) {
  holdListeners.add(fn)
  return () => { holdListeners.delete(fn) }
}

/** Raise the hold to `db` if it is higher (the engine's exact clip peak, between polls). */
export function raiseMasterPeakHold(db) {
  if (db > masterPeakHoldDb) setMasterPeakHold(db)
}

export function resetMasterPeakHold() {
  setMasterPeakHold(METER_FLOOR_DB)
  // The engine's clipped-sample count (the transport bar's Clip mark) is the same
  // "over since reset", so one reset clears both.
  Promise.resolve(globalThis.window?.xleth?.audio?.resetMasterClip?.()).catch(() => {})
}

/** Push the current snapshot to every subscribed meter. */
export function publishMeters(snapshot) {
  const master = levelsOf(snapshot.master)
  raiseMasterPeakHold(Math.max(master[0], master[1]))
  for (const [key, set] of subscribers) {
    const levels = levelsOf(key === 'master' ? snapshot.master : snapshot.tracks[key])
    for (const push of set) push(levels)
  }
}

export function meterSubscriberCount() {
  let n = 0
  for (const set of subscribers.values()) n += set.size
  return n
}
