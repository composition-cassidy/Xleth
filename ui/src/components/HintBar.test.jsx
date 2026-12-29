/* @vitest-environment jsdom */
import { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, describe, expect, it, vi } from 'vitest'
import HintBar, { resolveHint } from './HintBar.jsx'
import { ToastProvider, ToastStatusText } from './Toast.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

async function renderBar() {
  const mount = document.createElement('div')
  document.body.appendChild(mount)
  const root = createRoot(mount)
  await act(async () => root.render(<ToastProvider><HintBar /><ToastStatusText /></ToastProvider>))
  return { mount, root }
}

function el(html) {
  const host = document.createElement('div')
  host.innerHTML = html
  document.body.appendChild(host)
  return host
}

describe('hint bar', () => {
  afterEach(() => {
    document.body.innerHTML = ''
    delete window.xleth
  })

  it('prefers data-hint, then aria-label, then title, from the nearest documented ancestor', () => {
    const host = el(`
      <button data-hint="Play" data-hint-mods="Space" aria-label="Play button" title="t"><svg id="a"></svg></button>
      <button aria-label="Stop" title="Stop tooltip"><span id="b"></span></button>
      <div title="Only a title"><span id="c"></span></div>
      <div><span id="d"></span></div>`)
    expect(resolveHint(host.querySelector('#a'))).toEqual({ text: 'Play', mods: 'Space' })
    expect(resolveHint(host.querySelector('#b'))).toEqual({ text: 'Stop', mods: '' })
    expect(resolveHint(host.querySelector('#c'))).toEqual({ text: 'Only a title', mods: '' })
    expect(resolveHint(host.querySelector('#d'))).toEqual({ text: '', mods: '' })
  })

  it('shows the hovered control and its modifiers, and nothing invented', async () => {
    const host = el('<button id="t" data-hint="Rewind to the start" data-hint-mods="Home">x</button>')
    const { mount, root } = await renderBar()

    const bar = mount.querySelector('[data-testid="hint-bar"]')
    expect(bar.textContent).toBe('')

    await act(async () => {
      host.querySelector('#t').dispatchEvent(new Event('pointerover', { bubbles: true }))
    })
    expect(bar.textContent).toContain('Rewind to the start')
    expect(bar.textContent).toContain('Home')

    await act(async () => root.unmount())
  })

  it('shows the app version and copies it on click', async () => {
    window.xleth = { shell: { getVersion: vi.fn().mockResolvedValue('9.8.7-beta') } }
    const writeText = vi.fn().mockResolvedValue()
    Object.defineProperty(navigator, 'clipboard', { value: { writeText }, configurable: true })
    const { mount, root } = await renderBar()

    const button = mount.querySelector('button[data-testid="hint-bar-version"]')
    expect(button.textContent).toBe('v9.8.7-beta')
    expect(resolveHint(button).text).toContain('copy')

    await act(async () => button.click())
    expect(writeText).toHaveBeenCalledWith('v9.8.7-beta')
    expect(mount.textContent).toContain('Copied v9.8.7-beta')

    await act(async () => root.unmount())
  })

  it('says "dev build" when the app is not packaged', async () => {
    window.xleth = { shell: { getVersion: vi.fn().mockResolvedValue(null) } }
    const { mount, root } = await renderBar()
    expect(mount.querySelector('[data-testid="hint-bar-version"]').textContent).toBe('dev build')
    await act(async () => root.unmount())
  })
})
