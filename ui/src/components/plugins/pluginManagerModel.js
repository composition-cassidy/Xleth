// Pure helpers for the PluginManager (P5). Failure reasons come from P1 (the
// scanner: crash, timeout, no-types-found, exception, unknown-format) and P2
// (the PE preflight: not-64bit, arm64, no-entry-point, not-a-binary, unreadable).

import { formatLabel } from './pluginBrowserModel.js'

// "Can't load": the file itself rules it out. Retrying changes nothing, except
// for an unreadable file (it may have been locked or mid-install).
export const CANT_LOAD_REASONS = new Set(['not-64bit', 'arm64', 'no-entry-point', 'not-a-binary', 'unreadable', 'unknown-format'])
// "Misbehaved": the plugin loaded into the scanner and then failed; worth a retry.
export const MISBEHAVED_REASONS = new Set(['crash', 'timeout', 'exception', 'no-types-found'])

export function reasonText(reason, format) {
  switch (reason) {
    case 'not-64bit': return '32-bit plugin — XLETH is 64-bit only.'
    case 'arm64': return 'ARM64 build — XLETH runs as x64 and cannot load it.'
    case 'no-entry-point': return `Not a ${formatLabel(format) || 'plugin'} binary: the file has no plugin entry point.`
    case 'not-a-binary': return 'Not a Windows plugin binary: the file is damaged, truncated or not a DLL.'
    case 'unreadable': return 'The file could not be opened (missing, locked, or no permission).'
    case 'unknown-format': return 'Not a plugin format XLETH scans.'
    case 'crash': return 'Crashed the scanner while it was being read.'
    case 'timeout': return 'Did not answer the scanner within 10 seconds.'
    case 'exception': return 'Threw an error while it was being read.'
    case 'no-types-found': return 'Loaded, but reported no plugins inside.'
    default: return `Failed to scan (${reason || 'unknown reason'}).`
  }
}

export function canRetry(reason) {
  return reason === 'unreadable' || MISBEHAVED_REASONS.has(reason)
}

export function baseName(path) {
  const p = String(path ?? '')
  const parts = p.split(/[\\/]/).filter(Boolean)
  return parts.length ? parts[parts.length - 1] : p
}

// failures → { cantLoad, misbehaved }, each sorted by file name. A reason the
// UI has never heard of counts as misbehaved (retry is the useful default).
export function groupFailures(failures = []) {
  const cantLoad = []
  const misbehaved = []
  for (const f of failures) {
    if (!f || typeof f.path !== 'string') continue
    if (CANT_LOAD_REASONS.has(f.reason)) cantLoad.push(f)
    else misbehaved.push(f)
  }
  const byName = (a, b) => baseName(a.path).localeCompare(baseName(b.path), undefined, { sensitivity: 'base' })
  return { cantLoad: cantLoad.sort(byName), misbehaved: misbehaved.sort(byName) }
}

// Format choices for a duplicate family: one per distinct format, in variant
// (format) order. setPreferredFormat chooses by format, so two variants of the
// same format collapse into one choice (P4 "Found, not fixed").
export function formatChoices(family) {
  const seen = new Set()
  const out = []
  for (const v of family?.variants ?? []) {
    if (seen.has(v.format)) continue
    seen.add(v.format)
    out.push({ value: v.format, label: formatLabel(v.format) })
  }
  return out
}

// One line for the scan readout.
export function scanSummary(p) {
  if (!p) return ''
  const parts = []
  if (p.total > 0) parts.push(`${p.done ?? p.scanned ?? 0} of ${p.total}`)
  if (p.skippedUnchanged > 0) parts.push(`${p.skippedUnchanged} unchanged`)
  if (p.failedNew > 0) parts.push(`${p.failedNew} new ${p.failedNew === 1 ? 'failure' : 'failures'}`)
  return parts.join(' · ')
}

export const SCAN_REFUSAL_TEXT = {
  'scan-in-progress': 'A scan is running. Wait for it to finish or cancel it first.',
  'scanner-missing': 'The plugin scanner is missing from this install. Reinstall XLETH or rebuild the scanner.',
  'bad-mode': 'The engine refused the scan mode.',
  'nothing-to-retry': 'Nothing to retry: the list changed since it was shown.',
  'unknown-format': 'That format is not registered in this build.',
  'write-failed': 'The folder list could not be saved.',
  'bad-args': 'The engine refused the request.',
}
