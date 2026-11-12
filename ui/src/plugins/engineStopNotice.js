// The engine-death notice at RUN time (P5 E; P2 left it in the RPC error only).
//
// When the engine worker dies mid plugin load, Electron main (electron-main/
// worker.js) rejects every pending call, and every later one, with
//   "XLETH's engine stopped while loading <name> by <vendor> (<phase>, exit code N)"
// (later calls prefix it with "Engine not ready: "). The insert paths pass their
// errors here; the first one that carries that sentence becomes ONE error toast
// through the app's existing ToastProvider (XlethRoot registers showToast).
// The startup notice for the same crash (next launch, plugin quarantined) is
// XlethRoot's reportLastPluginLoadCrash; this is the "it just happened" half.

const PATTERN = /XLETH's engine stopped while loading (.+?)(?: \((?:[^()]*), exit code [^)]*\))?$/

let notify = null
const shown = new Set()

export function setEngineStopNotifier(fn) {
  notify = fn
  return () => { if (notify === fn) notify = null }
}

// → the toast text when `err` is an engine-death error, else null.
export function engineStopText(err) {
  const msg = String(err?.message ?? err ?? '')
  const at = msg.indexOf("XLETH's engine stopped while loading ")
  if (at < 0) return null
  const m = PATTERN.exec(msg.slice(at).trim())
  const what = (m ? m[1] : msg.slice(at + 37)).trim()
  return `XLETH's engine stopped while loading ${what}. Restart XLETH to keep working; the plugin will be quarantined.`
}

// True when the error was an engine death (shown once per plugin).
export function reportEngineStopFromError(err) {
  const text = engineStopText(err)
  if (!text) return false
  if (shown.has(text)) return true
  shown.add(text)
  console.error(`[PluginUI] ${text}`)
  notify?.(text, 'error')
  return true
}

export function __resetEngineStopNotice() {
  shown.clear()
  notify = null
}
