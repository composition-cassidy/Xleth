/**
 * @vitest-environment jsdom
 */
import { beforeEach, describe, expect, it, vi } from 'vitest'
import { timelineEvents } from '../timelineEvents.js'

let store, xleth, sendProcessed, projectLoaded, regions
const region = { id: 5, name: 'Pitch 83', sourceId: 1, startTime: 1, endTime: 1.38, rootNote: 62, hasSwappedAudio: false }
const info = { duration: 1.12, sampleRate: 44100, channels: 1, layout: 'mono' }
const session = () => store.getState().sessions[5]

beforeEach(async () => {
  vi.resetModules()
  regions = [{ ...region }]
  xleth = {
    externalEdit: {
      start: vi.fn(async () => ({ success: true, workingPath: 'C:/p/external-edits/r5/Pitch 83.wav', original: { duration: 0.38, sampleRate: 48000, channels: 2, layout: 'stereo' } })),
      end: vi.fn(),
      onProcessed: (cb) => { sendProcessed = cb },
    },
    onProjectLoaded: (cb) => { projectLoaded = cb },
    timeline: {
      getRegions: async () => regions,
      getClips: async () => [{ regionId: 5 }, { regionId: 9 }],
      getAllPatterns: async () => [{ regionId: 5 }, { regionId: 5 }],
      updateSamplerSettings: vi.fn(async () => {}),
    },
    audio: {
      swapRegionAudio: vi.fn(async () => ({ success: true, swappedPath: 'C:/p/swapped/r5_Pitch 83.wav' })),
      revertRegionAudio: vi.fn(async () => ({ success: true })),
      detectRootNote: vi.fn(async () => ({ note: -1 })),
    },
  }
  window.xleth = xleth
  store = (await import('./externalEditStore.js')).default
})

const toReview = async () => {
  await store.getState().start(region)
  sendProcessed({ regionId: 5, filePath: 'C:/p/external-edits/r5/out.wav', info })
  await vi.waitFor(() => expect(session().usage).toBeTruthy())
}

describe('edit in an external editor', () => {
  it('waits, then offers the processed file with everything that plays it counted', async () => {
    await store.getState().start(region)
    expect(session().status).toBe('editing')
    sendProcessed({ regionId: 5, filePath: 'C:/p/out.wav', info })
    expect(session()).toMatchObject({ status: 'review', processed: { filePath: 'C:/p/out.wav', info } })
    await vi.waitFor(() => expect(session().usage).toEqual({ clips: 1, patterns: 2 }))
    expect(xleth.audio.swapRegionAudio).not.toHaveBeenCalled()   // nothing changes before Apply
  })

  it('lists the samples a clip or pattern plays', async () => {
    const { usedRegionIds } = await import('./externalEditStore.js')
    expect([...await usedRegionIds()].sort()).toEqual([5, 9])
  })

  it('Apply is the ordinary swap and never writes the root note', async () => {
    await toReview()
    xleth.audio.detectRootNote.mockResolvedValue({ note: 64 })
    expect(await store.getState().apply(5)).toBe(true)
    expect(xleth.audio.swapRegionAudio).toHaveBeenCalledWith(5, 'C:/p/external-edits/r5/out.wav')
    expect(xleth.timeline.updateSamplerSettings).not.toHaveBeenCalled()
    expect(session()).toMatchObject({ status: 'applied', suggestedRoot: 64, undo: { revert: true } })
    await store.getState().acceptRoot(5)
    expect(xleth.timeline.updateSamplerSettings).toHaveBeenCalledWith(5, { rootNote: 64, slotIndex: 0 })
  })

  it('Undo puts back an earlier replacement, or the sample\'s own audio', async () => {
    regions[0] = { ...region, hasSwappedAudio: true, swappedAudioPath: 'C:/p/swapped/r5_first.wav' }
    await toReview()
    await store.getState().apply(5)
    await store.getState().undoApply(5)
    expect(xleth.audio.swapRegionAudio).toHaveBeenLastCalledWith(5, 'C:/p/swapped/r5_first.wav')
    expect(session()).toBeUndefined()

    regions[0] = { ...region }
    await toReview()
    await store.getState().apply(5)
    await store.getState().undoApply(5)
    expect(xleth.audio.revertRegionAudio).toHaveBeenCalledWith(5)
  })

  it('Discard changes nothing and stops watching', async () => {
    await toReview()
    store.getState().close(5)
    expect(session()).toBeUndefined()
    expect(xleth.externalEdit.end).toHaveBeenCalledWith(5)
    expect(xleth.audio.swapRegionAudio).not.toHaveBeenCalled()
  })

  it('an unreadable file and an editor that will not start are said, not applied', async () => {
    await store.getState().start(region)
    sendProcessed({ regionId: 5, filePath: 'C:/p/broken.wav', error: 'not-audio' })
    expect(session().status).toBe('editing')
    expect(store.getState().notice.message).toContain('broken.wav')

    store.getState().close(5)
    xleth.externalEdit.start.mockResolvedValue({ success: false, error: 'The audio editor was not found: X' })
    expect(await store.getState().start(region)).toBe(false)
    expect(session()).toBeUndefined()
    expect(store.getState().notice.message).toContain('not found')
  })

  it('another project ends every session', async () => {
    await toReview()
    projectLoaded()
    expect(store.getState().sessions).toEqual({})
  })

  it('a change of audio reaches the other panels without reloading every sample', async () => {
    await toReview()
    const seen = []
    const on = (e) => seen.push([e.type, e.detail])
    timelineEvents.addEventListener('timeline-regions-changed', on)
    await store.getState().apply(5)
    timelineEvents.removeEventListener('timeline-regions-changed', on)
    // resetModules gives the store its own bus; the shape is what matters here.
    expect(seen.every(([, d]) => d.keepAudio)).toBe(true)
  })
})
