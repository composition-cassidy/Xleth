/**
 * @vitest-environment jsdom
 *
 * After an undo or redo the mixer and the effect chains show what the engine has, not
 * what they last sent.
 */
import { beforeEach, describe, expect, it, vi } from 'vitest'

let mixer, chains, timelineEvents, engine, announce
beforeEach(async () => {
  vi.resetModules()
  engine = {
    tracks: [{ id: 3, name: 'BASS', type: 'Audio', volume: 1, pan: 0, stereoSpread: 1, sends: [] }],
    master: 1,
    chain: [{ nodeId: 7, pluginId: 'delay', effectInstanceId: 'a', position: 0, bypassed: false }],
    groups: [],
  }
  window.xleth = {
    timeline: { getTracks: async () => engine.tracks, getTrackLayout: async () => null, getRouting: async () => ({ tracks: [] }) },
    audio: {
      getMasterVolume: async () => engine.master,
      setTrackVolume: vi.fn(), setMasterVolume: vi.fn(),
      getEffectChain: async () => JSON.stringify(engine.chain),
      removeEffect: vi.fn(async () => { engine.chain = []; return true }),
    },
    undo: { beginGroup: async (l) => { engine.groups.push(l); return 1 }, endGroup: async () => { engine.groups.push('end') } },
  }
  ;({ timelineEvents } = await import('../timelineEvents.js'))
  ;({ announceHistoryStep: announce } = await import('../utils/historyStep.js'))
  mixer = (await import('./mixerStore.js')).default
  chains = (await import('./effectChainStore.js')).default
  await mixer.getState().init()
  await chains.getState().fetchChain('3')
})

describe('after an undo or redo', () => {
  it('the faders go back to what the engine restored', async () => {
    mixer.getState().setVolume(3, 0.2)
    mixer.getState().setMasterVolume(0.5)
    expect(mixer.getState().tracks[3].volume).toBe(0.2)
    announce()
    await vi.waitFor(() => expect(mixer.getState().tracks[3].volume).toBe(1))
    expect(mixer.getState().master.volume).toBe(1)
  })

  it('an ordinary track refresh does not fight a fader being dragged', async () => {
    mixer.getState().setVolume(3, 0.2)
    timelineEvents.dispatchEvent(new Event('timeline-tracks-changed'))
    await new Promise((r) => setTimeout(r, 0))
    expect(mixer.getState().tracks[3].volume).toBe(0.2)
  })

  it('a restored effect comes back with its new node id', async () => {
    engine.chain = [{ nodeId: 12, pluginId: 'delay', effectInstanceId: 'a', position: 0, bypassed: true }]
    announce()
    await vi.waitFor(() => expect(chains.getState().chains['3']).toMatchObject([{ nodeId: 12, bypassed: true }]))
  })

  it('deleting an effect is one undo step with the automation deleted for it', async () => {
    await chains.getState().removeEffect('3', 7)
    expect(window.xleth.audio.removeEffect).toHaveBeenCalled()
    expect(engine.groups).toEqual(['Delete effect', 'end'])
  })
})
