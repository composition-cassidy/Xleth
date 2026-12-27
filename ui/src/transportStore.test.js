/**
 * @vitest-environment jsdom
 *
 * A command changes the shared state at once; only a poll asked for after it may undo that.
 */
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

let store, clock, unsubscribe, engine, replies

beforeEach(async () => {
  vi.useFakeTimers()
  vi.resetModules()
  engine = { isPlaying: false, bpm: 120, positionMs: 0, positionBeats: 0 }
  replies = []
  window.xleth = {
    play: vi.fn(), pause: vi.fn(), stop: vi.fn(),
    // Each poll is answered by hand, with the state at the time it was asked.
    getTransportState: () => new Promise((resolve) => {
      const asked = { ...engine }
      replies.push(() => resolve(asked))
    }),
  }
  store = await import('./transportStore.js')
  ;({ playheadClock: clock } = await import('./services/PlayheadClock.js'))
  unsubscribe = store.subscribe(() => {})
})
afterEach(() => { unsubscribe(); clock.destroy(); clock.isPlaying = false; vi.useRealTimers(); delete window.xleth })

const poll = async () => {
  await vi.advanceTimersByTimeAsync(250)
  replies.splice(0).forEach((reply) => reply())
  await vi.advanceTimersByTimeAsync(0)
}
const playing = () => store.getTransportState().isPlaying

describe('sendTransport', () => {
  it('stop then play within 50 ms', async () => {
    engine.isPlaying = true
    await poll()
    store.sendTransport('stop')
    expect(playing()).toBe(false)
    await vi.advanceTimersByTimeAsync(50)
    store.sendTransport('play')
    expect(playing()).toBe(true)
    expect(window.xleth.stop).toHaveBeenCalledTimes(1)
    expect(window.xleth.play).toHaveBeenCalledTimes(1)
  })

  it('play then pause within 50 ms', async () => {
    store.sendTransport('play')
    await vi.advanceTimersByTimeAsync(50)
    expect(playing()).toBe(true)
    store.sendTransport('pause')
    expect(playing()).toBe(false)
  })

  it('stop puts the playhead at the start at once', async () => {
    engine = { isPlaying: true, bpm: 120, positionMs: 4000, positionBeats: 8 }
    await poll()
    store.sendTransport('stop')
    expect(clock.positionBeats).toBe(0)
    expect(store.getTransportState().positionMs).toBe(0)
  })

  it('ignores a poll reply asked for before the command, however late', async () => {
    await vi.advanceTimersByTimeAsync(250)   // asked while stopped
    store.sendTransport('play')
    replies.splice(0).forEach((reply) => reply())
    await vi.advanceTimersByTimeAsync(0)
    expect(playing()).toBe(true)
  })

  it('takes the engine\'s word when it did not follow the command', async () => {
    store.sendTransport('play')               // the engine stays stopped
    await poll()
    expect(playing()).toBe(false)
    engine.isPlaying = true
    await poll()
    store.sendTransport('stop')               // the engine keeps playing
    await poll()
    expect(playing()).toBe(true)
  })
})
