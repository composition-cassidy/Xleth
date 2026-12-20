/**
 * @vitest-environment jsdom
 *
 * Space belongs to the transport wherever the user last clicked. It used to go dead
 * after clicking a checkbox, open a dropdown AND toggle playback, and flutter when held.
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { Select } from '../ui-kit'
import TransportBar from './TransportBar.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let container, root
beforeEach(async () => {
  window.xleth = {
    play: vi.fn(), pause: vi.fn(), stop: vi.fn(),
    settings: { get: vi.fn(async () => null) },
    timeline: { getTempoLocked: vi.fn(async () => false) },
  }
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
  await act(async () => {
    root.render(
      <>
        <TransportBar />
        <input type="checkbox" id="box" />
        <input type="text" id="name" />
        <Select ariaLabel="Mode" value={1} options={[{ value: 1, label: 'One' }, { value: 2, label: 'Two' }]} onChange={() => {}} />
      </>,
    )
  })
})
afterEach(() => { act(() => root.unmount()); container.remove(); delete window.xleth; vi.restoreAllMocks() })

const space = (el, init = {}) => {
  const e = new KeyboardEvent('keydown', { key: ' ', code: 'Space', bubbles: true, cancelable: true, ...init })
  act(() => { el.dispatchEvent(e) })
  return e
}

describe('Space', () => {
  it('plays after a checkbox was clicked, and does not toggle it', () => {
    const box = container.querySelector('#box')
    vi.spyOn(box, 'matches').mockReturnValue(false)   // focused with the mouse: no focus ring
    expect(space(box).defaultPrevented).toBe(true)
    expect(window.xleth.play).toHaveBeenCalledTimes(1)
  })

  it('stays the checkbox\'s own when it was reached with the keyboard', () => {
    const box = container.querySelector('#box')
    vi.spyOn(box, 'matches').mockReturnValue(true)
    expect(space(box).defaultPrevented).toBe(false)
    expect(window.xleth.play).not.toHaveBeenCalled()
  })

  it('plays from a closed dropdown without opening it', () => {
    const trigger = container.querySelector('[aria-label="Mode"]')
    space(trigger)
    expect(window.xleth.play).toHaveBeenCalledTimes(1)
    expect(trigger.getAttribute('aria-expanded')).not.toBe('true')
  })

  it('is text in a text field', () => {
    space(container.querySelector('#name'))
    expect(window.xleth.play).not.toHaveBeenCalled()
  })

  it('held down is one press', () => {
    space(document.body)
    space(document.body, { repeat: true })
    space(document.body, { repeat: true })
    expect(window.xleth.play).toHaveBeenCalledTimes(1)
  })
})
