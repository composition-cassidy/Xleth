import { timelineEvents } from '../timelineEvents.js'
import { DEVICE_NAMES } from '../components/devices/deviceNames.js'

// Undo and redo act on ONE engine history whichever editor the key was pressed in,
// so a step can change anything undoable: a Ctrl+Z in the Piano Roll may take back a
// clip move. Every event here makes the panels that draw that data read it again.
export const HISTORY_EVENTS = [
  'timeline-tracks-changed', 'timeline-track-layout-changed', 'timeline-grid-changed',
  'timeline-clips-changed', 'timeline-regions-changed', 'timeline-sources-changed',
  'timeline-patterns-changed', 'timeline-pattern-blocks-changed',
  'timeline-automation-changed', 'timeline-sampler-changed',
]

/** Tell every panel a history step happened. `detail.history` marks it as one. */
export function announceHistoryStep() {
  for (const type of HISTORY_EVENTS) {
    timelineEvents.dispatchEvent(new CustomEvent(type, { detail: { history: true } }))
  }
}

/**
 * Tell the engine when the pointer is down, anywhere. One press is one undo step for
 * the fader or knob it drags, however long the user stops to listen in the middle
 * (engine: UndoManager, "Live edits"). Returns a function that removes it.
 */
export function installUndoGestures(target = window) {
  const send = (active) => target.xleth?.undo?.setGesture?.(active)
  const down = () => send(true)
  const up = () => send(false)
  // Capture also hears every element lose focus, which pressing a knob causes.
  const left = (e) => { if (!e.target?.nodeType) send(false) }   // the window, not an element in it
  const listeners = [['pointerdown', down], ['pointerup', up], ['pointercancel', up], ['blur', left]]
  for (const [type, fn] of listeners) target.addEventListener(type, fn, true)
  return () => { for (const [type, fn] of listeners) target.removeEventListener(type, fn, true) }
}

/**
 * The engine's description as the user would say it: without internal ids ("Move Clip
 * id=12 ..." reads "Move Clip") and with a stock effect by its name on screen.
 */
export function historyLabel(description) {
  return String(description ?? '')
    .replace(/\beffect "([^"]+)"/, (_all, id) => DEVICE_NAMES[id] ?? id)
    .replace(/\s*(?:\((?:track|pattern|region)\b|\bid=).*$/i, '')
    .replace(/^((?:Rename|Remove|Convert|Assign|Route) (?:Track|Pattern)) \d+/, '$1')
    .trim()
}

/**
 * "3 clips and 1 pattern block" from [[3, 'clip'], [1, 'pattern block'], [0, 'note']].
 * Zero counts drop out; '' when nothing is left. Used to say what Delete, Copy,
 * Paste and Duplicate acted on, since the key goes to the panel under the pointer.
 */
export function countPhrase(parts) {
  const words = parts
    .filter(([n]) => n > 0)
    .map(([n, noun]) => `${n} ${noun}${n === 1 ? '' : 's'}`)
  if (words.length <= 1) return words[0] ?? ''
  return `${words.slice(0, -1).join(', ')} and ${words[words.length - 1]}`
}

/**
 * Run one undo or redo and return the line to show for it ("Undo: Move Clip").
 * There is one history for the whole app, so the edit it takes back can be in a panel
 * that is not on screen.
 */
export async function runHistoryStep(which, xl = window.xleth) {
  const undo = xl?.undo
  const redo = which === 'redo'
  const can = await (redo ? undo?.canRedo?.() : undo?.canUndo?.())
  if (can === false) return redo ? 'Nothing to redo' : 'Nothing to undo'
  const description = await (redo ? undo?.getRedoDescription?.() : undo?.getUndoDescription?.())
  await undo?.[which]?.()
  const label = historyLabel(description)
  return `${redo ? 'Redo' : 'Undo'}${label ? `: ${label}` : ''}`
}
