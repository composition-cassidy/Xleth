/**
 * Singleton transport-state poller.
 * Shared interval serves all consumers — eliminates duplicate IPC traffic.
 *
 * Fixed 250ms (4 Hz). Previously dual-rate (33ms stopped / 200ms playing):
 * the 33ms stopped rate is a full IPC round-trip 30×/sec on the JUCE message
 * thread. Under complex projects this caused audio underruns.
 * PlayheadClock handles smooth 60fps display interpolation during playback;
 * seeking responsiveness is acceptable at 250ms (one poll = one position update).
 */

import { playheadClock } from './services/PlayheadClock.js'

let currentState = null
const listeners = new Set()
let intervalId = null
let commandCount = 0

const POLL_MS = 250  // 4 Hz — pipe-friendly; PlayheadClock interpolates display

function startPolling() {
  if (intervalId !== null) return
  intervalId = setInterval(async () => {
    try {
      const sentAt = commandCount
      const s = await window.xleth?.getTransportState()
      // A reply asked for before a command still describes the old state.
      if (s && sentAt === commandCount) {
        currentState = s

        // Feed the arranger/edit playhead from raw musical timeline time.
        // `position*` is presentation-latency compensated for video/output
        // diagnostics; using it here makes stopped seeks visibly jump left.
        playheadClock.syncFromEngine(
          s.rawPositionMs ?? s.positionMs,
          s.bpm,
          s.isPlaying,
          s.rawPositionBeats ?? s.positionBeats,
        )

        for (const fn of listeners) fn(s)
      }
    } catch { /* engine not ready */ }
  }, POLL_MS)
}

function stopPolling() {
  if (intervalId === null) return
  clearInterval(intervalId)
  intervalId = null
}

/** Subscribe to transport updates. Returns an unsubscribe function. */
export function subscribe(callback) {
  listeners.add(callback)
  if (listeners.size === 1) startPolling()
  if (currentState) callback(currentState)
  return () => {
    listeners.delete(callback)
    if (listeners.size === 0) stopPolling()
  }
}

/**
 * Play, pause or stop. The shared state changes at once, so a second press
 * before the next poll acts on it; that poll corrects it if the engine did not
 * follow.
 */
export function sendTransport(command) {
  window.xleth?.[command]?.()
  commandCount += 1

  const bpm = currentState?.bpm ?? playheadClock.bpm
  const stop = command === 'stop'
  const ms = stop ? 0 : playheadClock.positionMs
  const beats = stop ? 0 : playheadClock.positionBeats
  const isPlaying = command === 'play'
  currentState = {
    ...currentState,
    bpm,
    isPlaying,
    positionMs: ms,
    positionBeats: beats,
    rawPositionMs: ms,
    rawPositionBeats: beats,
  }
  // The clock starts on the next poll; pause and stop freeze it now.
  if (stop) playheadClock.seekLocally(0, bpm, false, 0)
  else if (!isPlaying) playheadClock.syncFromEngine(ms, bpm, false, beats, { source: 'local' })
  for (const fn of listeners) fn(currentState)
}

/** Read the latest cached state synchronously (no IPC). */
export function getTransportState() {
  return currentState
}
