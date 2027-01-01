// @vitest-environment jsdom
// A drop in the same moment as the last drag move must not crash the window.
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { expect, it, vi } from 'vitest'

const row = vi.hoisted(() => ({}))
vi.mock('../EffectModule.jsx', () => ({
  default: (props) => { row[props.effect?.nodeId ?? props.nodeId] = props; return null },
}))

it('dropping an effect before the last move is drawn moves it, without an error', async () => {
  globalThis.IS_REACT_ACT_ENVIRONMENT = true
  const chain = [1, 2, 3].map((nodeId, position) => ({ nodeId, pluginId: 'compressor', position, bypassed: false }))
  window.xleth = {
    audio: { getEffectChain: async () => JSON.stringify(chain), getMasterEffectChain: async () => '[]' },
    onGraphChanged: () => () => {}, onProjectLoaded: () => () => {},
  }
  const { default: EffectChainPanel } = await import('../EffectChainPanel.jsx')
  const { default: useEffectChainStore } = await import('../../../stores/effectChainStore.js')
  const moveEffect = vi.fn()
  useEffectChainStore.setState({ chains: { 7: chain }, moveEffect, fetchChain: vi.fn() })
  const root = createRoot(document.body.appendChild(document.createElement('div')))
  await act(async () => { root.render(<EffectChainPanel trackId={7} />) })
  await act(async () => { row[1].onDragStart(1, 0, { preventDefault() {} }) })
  await act(async () => {
    row[2].onDragOver(1)
    row[3].onDragOver(2)
    document.dispatchEvent(new MouseEvent('mouseup', { bubbles: true }))
  })
  expect(moveEffect.mock.calls[0].slice(1)).toEqual([1, 2])
  await act(async () => { root.unmount() })
})
