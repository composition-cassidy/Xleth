// @vitest-environment jsdom
import { act, useState } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import CrashScreen from './CrashScreen.jsx'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let root, container, errors, breakIt
function App() {
  const [, set] = useState(0)
  breakIt = () => set(() => { throw new Error('boom') })   // a throw inside a state updater
  return <p>workspace</p>
}

beforeEach(() => {
  errors = vi.spyOn(console, 'error').mockImplementation(() => {})
  container = document.body.appendChild(document.createElement('div'))
  root = createRoot(container)
})
afterEach(async () => {
  await act(async () => { root.unmount() })
  container.remove(); vi.restoreAllMocks(); delete window.xleth
})

it('shows the app untouched until something throws, then a screen that can close XLETH, and logs the error', async () => {
  const close = vi.fn()
  window.xleth = { window: { close } }
  await act(async () => { root.render(<CrashScreen><App /></CrashScreen>) })
  expect(container.innerHTML).toBe('<p>workspace</p>')

  await act(async () => { breakIt() })
  expect(container.querySelector('[role="alert"]').textContent).toContain('boom')
  const [reload, quit] = container.querySelectorAll('button')
  expect(document.activeElement).toBe(reload)
  await act(async () => { quit.click() })
  expect(close).toHaveBeenCalledTimes(1)
  expect(errors.mock.calls.some(([m]) => String(m).startsWith('[UI crash] Error: boom'))).toBe(true)
})
