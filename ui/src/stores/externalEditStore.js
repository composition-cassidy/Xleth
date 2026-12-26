import { create } from 'zustand'
import { timelineEvents } from '../timelineEvents.js'
import useBrowserStore from './browserStore.js'
import { bumpPreviewVersion } from '../components/samplePreview.js'

// Edit in External Editor, renderer half (main: electron-main/external-edit.js).
// One session per sample:
//
//   starting → editing   its audio is open in the user's editor, main is watching the folder
//   review               a saved or exported file settled: compare, audition, Apply or Discard
//   applied              swapped in; Undo puts back what played before, Done forgets the session
//
// Apply IS audio.swapRegionAudio, so the sample keeps its picture, its root note
// and every clip and pattern that plays it. The engine does not put a swap in the
// undo history, which is why the applied state carries its own Undo: it re-swaps
// the previous file (or reverts) with the same two calls the menu uses.

const samePath = (a, b) => {
  const norm = (p) => String(p || '').replace(/\\/g, '/').toLowerCase()
  return norm(a) === norm(b)
}

const safeList = async (fn) => {
  try { return (await fn()) || [] } catch { return [] }
}

/** How many clips and patterns play this sample: all of them follow a swap. */
export async function countSampleUsage(regionId, timeline = window.xleth?.timeline) {
  const [clips, patterns] = await Promise.all([
    safeList(() => timeline?.getClips?.()),
    safeList(() => timeline?.getAllPatterns?.()),
  ])
  return {
    clips: clips.filter((c) => c?.regionId === regionId).length,
    patterns: patterns.filter((p) => p?.regionId === regionId).length,
  }
}

/** Ids of every sample a clip or pattern plays: the same two lists countSampleUsage counts. */
export async function usedRegionIds(timeline = window.xleth?.timeline) {
  const [clips, patterns] = await Promise.all([
    safeList(() => timeline?.getClips?.()),
    safeList(() => timeline?.getAllPatterns?.()),
  ])
  return new Set([...clips, ...patterns].map((x) => x?.regionId))
}

/**
 * What Undo does after an apply, from the region as it was before: play the previous
 * replacement again, or go back to the sample's own audio (also when the new file took
 * the previous one's name, so that one is gone).
 */
export function undoPlanFor(before, appliedPath) {
  if (!before) return null
  if (!before.hasSwappedAudio || !before.swappedAudioPath) return { revert: true }
  return samePath(before.swappedAudioPath, appliedPath) ? { revert: true } : { path: before.swappedAudioPath }
}

function announceAudioChange(regionId) {
  timelineEvents.dispatchEvent(new CustomEvent('timeline-regions-changed', { detail: { regionId, keepAudio: true } }))
  timelineEvents.dispatchEvent(new CustomEvent('timeline-waveform-invalidate', { detail: { regionId } }))
}

let noticeId = 1
let wired = false

const useExternalEditStore = create((set, get) => {
  const patch = (regionId, partial) => set((s) => (s.sessions[regionId]
    ? { sessions: { ...s.sessions, [regionId]: { ...s.sessions[regionId], ...partial } } }
    : s))
  const drop = (regionId) => set((s) => {
    if (!s.sessions[regionId]) return s
    const { [regionId]: _gone, ...rest } = s.sessions
    return { sessions: rest }
  })
  const notify = (message, level = 'error') => set({ notice: { id: noticeId++, message, level } })

  // Subscribed on first use, once: the processed-file events from main, and a
  // project being loaded or created, which ends every session (its ids are another project's).
  const wire = () => {
    if (wired || typeof window === 'undefined') return
    wired = true
    window.xleth?.externalEdit?.onProcessed?.((payload) => get().handleProcessed(payload))
    window.xleth?.onProjectLoaded?.(() => get().endAll())
  }

  return {
    sessions: {},
    /** { id, message, level }: the review surface shows it as a toast. */
    notice: null,

    async start(region) {
      wire()
      const api = window.xleth?.externalEdit
      if (!api?.start) { notify('Editing in an external editor is not available here.'); return false }
      const id = region.id
      const had = get().sessions[id]
      if (!had) set((s) => ({ sessions: { ...s.sessions, [id]: { regionId: id, name: region.name, status: 'starting' } } }))
      let res
      try { res = await api.start(id) } catch (e) { res = { success: false, error: e?.message } }
      if (!res?.success) {
        // Main has stopped watching: a session with nothing to review is over.
        if (get().sessions[id]?.status !== 'review') drop(id)
        notify(res?.error || 'Could not open the audio editor.')
        return false
      }
      const reviewing = get().sessions[id]?.status === 'review'
      patch(id, {
        name: region.name,
        workingPath: res.workingPath,
        original: res.original,
        ...(reviewing ? {} : { status: 'editing', processed: null, usage: null, undo: null, suggestedRoot: null }),
      })
      return true
    },

    handleProcessed(payload) {
      const session = get().sessions[payload?.regionId]
      if (!session) return
      if (payload.error || !payload.info) {
        const file = String(payload.filePath || '').split(/[\\/]/).pop()
        notify(`${file} could not be read as audio. Save it again from the editor.`)
        return
      }
      bumpPreviewVersion()   // the same file name can hold new audio
      patch(session.regionId, { status: 'review', processed: { filePath: payload.filePath, info: payload.info }, usage: null })
      countSampleUsage(session.regionId).then((usage) => patch(session.regionId, { usage }))
      // The user is coming back from another app: bring the review into view.
      useBrowserStore.getState().setTab('samples')
      notify(`Processed audio for ${session.name} is ready to review in Samples.`, 'info')
    },

    async apply(regionId) {
      const session = get().sessions[regionId]
      if (!session?.processed || session.busy) return false
      patch(regionId, { busy: true })
      const before = (await safeList(() => window.xleth?.timeline?.getRegions?.())).find((r) => r.id === regionId)
      let res
      try { res = await window.xleth?.audio?.swapRegionAudio(regionId, session.processed.filePath) } catch (e) { res = { success: false, error: e?.message } }
      if (!res?.success) {
        patch(regionId, { busy: false })
        notify(`Could not apply the processed audio: ${res?.error || 'the engine did not answer'}`)
        return false
      }
      window.xleth?.externalEdit?.end?.(regionId)
      announceAudioChange(regionId)
      // The root note is never changed here. If the file itself names one (a WAV smpl chunk)
      // that differs from the sample's, it is offered, not applied.
      let suggestedRoot = null
      try {
        const found = await window.xleth?.audio?.detectRootNote?.(res.swappedPath)
        if (found && found.note >= 0 && found.note <= 127 && found.note !== before?.rootNote) suggestedRoot = found.note
      } catch { /* no suggestion */ }
      patch(regionId, { status: 'applied', busy: false, undo: undoPlanFor(before, res.swappedPath), suggestedRoot })
      return true
    },

    /** Put back what the sample played before Apply. */
    async undoApply(regionId) {
      const session = get().sessions[regionId]
      if (!session?.undo || session.busy) return false
      patch(regionId, { busy: true })
      let res
      try {
        res = session.undo.revert
          ? await window.xleth?.audio?.revertRegionAudio(regionId)
          : await window.xleth?.audio?.swapRegionAudio(regionId, session.undo.path)
      } catch (e) { res = { success: false, error: e?.message } }
      if (!res?.success) {
        patch(regionId, { busy: false })
        notify(`Could not undo: ${res?.error || 'the engine did not answer'}`)
        return false
      }
      announceAudioChange(regionId)
      drop(regionId)
      return true
    },

    /** One click on the offered root note: an ordinary, undoable sampler edit. */
    async acceptRoot(regionId) {
      const note = get().sessions[regionId]?.suggestedRoot
      if (note == null) return
      try {
        await window.xleth?.timeline?.updateSamplerSettings(regionId, { rootNote: note, slotIndex: 0 })
        timelineEvents.dispatchEvent(new CustomEvent('timeline-sampler-changed', { detail: { regionId } }))
        patch(regionId, { suggestedRoot: null })
      } catch (e) {
        notify(`Could not set the root note: ${e?.message || e}`)
      }
    },

    /** Discard (nothing changes; the working file stays on disk) or Done after an apply. */
    close(regionId) {
      if (!get().sessions[regionId]) return
      window.xleth?.externalEdit?.end?.(regionId)
      drop(regionId)
    },

    endAll() {
      window.xleth?.externalEdit?.end?.()
      set({ sessions: {} })
    },

    clearNotice: () => set({ notice: null }),
  }
})

export default useExternalEditStore
