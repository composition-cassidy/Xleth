// @vitest-environment jsdom
import { afterEach, describe, expect, it, vi } from 'vitest'

const poll = vi.hoisted(() => ({ send: null }))
vi.mock('../transportStore.js', () => ({
  subscribe: (fn) => { poll.send = fn; return () => { poll.send = null } },
}))

const showConfirm = vi.hoisted(() => vi.fn())
vi.mock('../components/ConfirmDialog.jsx', () => ({ showConfirm }))

import useEffectChainStore from '../stores/effectChainStore.js'
import useMixerStore from '../stores/mixerStore.js'
import { watchPluginCrashes } from './pluginCrashNotice.js'

const initialFetch = useEffectChainStore.getState().fetchChain
afterEach(() => {
  useEffectChainStore.setState({ chains: {}, fetchChain: initialFetch })
  delete window.xleth
})

describe('plugin crash notice', () => {
  it('re-reads the chains, asks once per crash and resets only on yes', async () => {
    useMixerStore.setState({ tracks: { 7: { id: 7, name: 'Lead' } } })
    const engine = {
      master: [{ nodeId: 4, pluginId: 'VST3-a', displayName: 'Pro-Q 4', crashed: true }],
      7: [{ nodeId: 1, pluginId: 'VST3-b', displayName: 'Saturn 2', crashed: false }],
    }
    const fetchChain = vi.fn(async (key) => useEffectChainStore.setState((s) => ({
      chains: { ...s.chains, [key]: engine[key] },
    })))
    useEffectChainStore.setState({ chains: {}, fetchChain })
    const resetCrashedPlugin = vi.fn(async () => { engine.master = [{ ...engine.master[0], crashed: false }] })
    window.xleth = { audio: { resetCrashedPlugin } }
    const stop = watchPluginCrashes()

    poll.send({ pluginCrashCount: 0 })
    poll.send({})
    expect(fetchChain).not.toHaveBeenCalled()

    showConfirm.mockResolvedValueOnce(true)
    poll.send({ pluginCrashCount: 1 })
    poll.send({ pluginCrashCount: 1 })
    await vi.waitFor(() => expect(fetchChain.mock.calls.map(([key]) => key)).toEqual(['master', '7', 'master']))
    expect(showConfirm).toHaveBeenCalledTimes(1)
    expect(showConfirm.mock.lastCall[0].text).toMatch(/^Pro-Q 4 on Master crashed/)
    expect(resetCrashedPlugin.mock.calls).toEqual([[-1, 4]])

    engine[7] = [{ ...engine[7][0], crashed: true }]
    showConfirm.mockResolvedValueOnce(false)
    poll.send({ pluginCrashCount: 2 })
    await vi.waitFor(() => expect(showConfirm).toHaveBeenCalledTimes(2))
    expect(showConfirm.mock.lastCall[0].text).toMatch(/^Saturn 2 on Lead crashed/)
    await Promise.resolve()
    expect(resetCrashedPlugin).toHaveBeenCalledTimes(1)

    stop()
    expect(poll.send).toBeNull()
  })
})
