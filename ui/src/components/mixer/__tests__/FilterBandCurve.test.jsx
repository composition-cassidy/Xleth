// @vitest-environment jsdom
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, expect, it, vi } from 'vitest'
import FilterBandCurve from '../FilterBandCurve.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true
const LO = { id: 'locut', min: 20, max: 500 }
const HI = { id: 'hicut', min: 1000, max: 20000 }
let root

afterEach(() => act(() => root.unmount()))

// The plot is 200 px wide after its 6 px pads, over 20 Hz..20 kHz (3 decades).
function mount(props) {
  const host = document.createElement('div')
  document.body.appendChild(host)
  root = createRoot(host)
  act(() => root.render(<FilterBandCurve loHz={80} hiHz={12000} loParam={LO} hiParam={HI} title="t" {...props} />))
  const canvas = host.querySelector('canvas')
  canvas.getBoundingClientRect = () => ({ left: 0, top: 0, width: 212, height: 68 })
  const fire = (type, x) => act(() => {
    canvas.dispatchEvent(new MouseEvent(type, { bubbles: true, cancelable: true, clientX: x }))
  })
  return fire
}
const xOf = (hz) => 6 + 200 * (Math.log(hz / 20) / Math.log(1000))

it('drags the nearer handle, by its own param id, clamped to its own range', () => {
  const onPreview = vi.fn(); const onCommit = vi.fn()
  const fire = mount({ onPreview, onCommit })
  fire('pointerdown', xOf(80))
  fire('pointermove', xOf(5000))
  fire('pointerup', xOf(5000))
  expect(onPreview).toHaveBeenLastCalledWith('locut', 500)
  expect(onCommit).toHaveBeenCalledWith('locut', expect.any(Number))
  fire('pointerdown', xOf(12000))
  fire('pointermove', xOf(100))
  expect(onPreview).toHaveBeenLastCalledWith('hicut', 1000)
})

it('a click between the handles never jumps the value', () => {
  const onPreview = vi.fn()
  const fire = mount({ onPreview })
  fire('pointerdown', xOf(200))
  fire('pointermove', xOf(200))
  expect(onPreview.mock.calls[0][0]).toBe('locut')
  expect(onPreview.mock.calls[0][1]).toBeCloseTo(80, 3)
})
