// @vitest-environment jsdom
// After an import the panels must be told, or the new tracks stay invisible.
import React, { act } from 'react'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import MidiImportDialog from './MidiImportDialog.jsx'
import { ToastProvider } from '../Toast.jsx'
import { timelineEvents } from '../../timelineEvents.js'
import { HISTORY_EVENTS } from '../../utils/historyStep.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let root, host, log, listeners

beforeEach(() => {
  log = []
  listeners = HISTORY_EVENTS.map((type) => [type, () => log.push(type)])
  for (const [type, fn] of listeners) timelineEvents.addEventListener(type, fn)
  host = document.body.appendChild(document.createElement('div'))
  root = createRoot(host)
})

afterEach(async () => {
  await act(async () => root.unmount())
  host.remove()
  for (const [type, fn] of listeners) timelineEvents.removeEventListener(type, fn)
  delete window.xleth
})

const settled = (check) => vi.waitFor(async () => { await act(async () => {}); check() })

async function runImport(executeImport) {
  window.xleth = {
    timeline: { getBPM: async () => 120, getRegions: async () => [], getSources: async () => [] },
    midi: {
      parseSummary: async () => ({
        ok: true, sourceTempo: 120,
        tracks: [{ index: 0, name: 'Lead', noteCount: 4, isDrum: false, uniqueNoteNumbers: [60] }],
      }),
      getReimportTargets: async () => [],
      importFull: async () => ({
        metadata: { sourceTempo: 120, outputTracks: [{ name: 'Lead' }] }, noteData: new ArrayBuffer(0),
      }),
      executeImport,
    },
  }
  await act(async () => {
    root.render(<ToastProvider><MidiImportDialog isOpen onClose={() => {}} initialFilePath="C:/song.mid" /></ToastProvider>)
  })
  const button = await vi.waitFor(() => {
    const hit = [...document.querySelectorAll('button')].find((b) => /^Import 1 track$/.test(b.textContent.trim()))
    expect(hit?.disabled).toBe(false)
    return hit
  })
  await act(async () => { button.click() })
}

it('tells every panel to read again, once the engine has the tracks', async () => {
  const executeImport = vi.fn(async () => { log.push('import') })
  await runImport(executeImport)
  await settled(() => expect(log.length).toBeGreaterThan(1))
  expect(log).toEqual(['import', ...HISTORY_EVENTS])
})

it('announces nothing when the import fails', async () => {
  const executeImport = vi.fn(async () => { throw new Error('engine refused') })
  vi.spyOn(console, 'error').mockImplementation(() => {})
  await runImport(executeImport)
  await settled(() => expect(document.body.textContent).toContain('engine refused'))
  expect(executeImport).toHaveBeenCalled()
  expect(log).toEqual([])
})
