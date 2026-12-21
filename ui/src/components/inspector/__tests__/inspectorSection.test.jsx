/**
 * @vitest-environment jsdom
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it } from 'vitest'
import InspectorSection from '../InspectorSection.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let container
let root
beforeEach(() => {
  window.localStorage.clear()
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})
afterEach(() => { act(() => root.unmount()); container.remove() })

const mount = () => act(() => {
  root.render(<InspectorSection id="clip.playback" title="Playback"><p data-testid="body">rows</p></InspectorSection>)
})

describe('InspectorSection', () => {
  it('folds from its header, and the fold outlives a remount (stepping to another clip)', async () => {
    await mount()
    const fold = container.querySelector('button[aria-expanded]')
    expect(fold.textContent).toBe('Playback')
    expect(fold.getAttribute('aria-expanded')).toBe('true')
    await act(() => fold.click())
    expect(container.querySelector('[data-testid="body"]')).toBeNull()
    expect(fold.getAttribute('aria-expanded')).toBe('false')
    act(() => root.unmount())
    root = createRoot(container)
    await mount()
    expect(container.querySelector('[data-testid="body"]')).toBeNull()
    await act(() => container.querySelector('button[aria-expanded]').click())
    expect(container.querySelector('[data-testid="body"]')).not.toBeNull()
  })
})
