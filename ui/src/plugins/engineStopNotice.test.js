import { afterEach, describe, expect, it, vi } from 'vitest'
import { __resetEngineStopNotice, engineStopText, reportEngineStopFromError, setEngineStopNotifier } from './engineStopNotice.js'

// The worker's exit text (electron-main/worker.js), as the renderer receives it
// through ipcRenderer.invoke, and as later calls see it ("Engine not ready: ...").
const DIED = "Error invoking remote method 'xleth:audio:addEffect': Error: XLETH's engine stopped while loading Crashy by Xleth Test (instantiate, exit code 3221226505)"
const LATER = "Error invoking remote method 'xleth:audio:getEffectChain': Error: Engine not ready: XLETH's engine stopped while loading Crashy by Xleth Test (instantiate, exit code 3221226505)"

afterEach(() => __resetEngineStopNotice())

describe('engine-stop notice (P5 E)', () => {
  it('turns the worker exit error into one plain sentence', () => {
    expect(engineStopText(new Error(DIED)))
      .toBe("XLETH's engine stopped while loading Crashy by Xleth Test. Restart XLETH to keep working; the plugin will be quarantined.")
    expect(engineStopText(new Error('addEffect failed: unknown plugin'))).toBeNull()
  })

  it('toasts once through the registered notifier, however many calls fail after', () => {
    const toast = vi.fn()
    setEngineStopNotifier(toast)
    expect(reportEngineStopFromError(new Error(DIED))).toBe(true)
    expect(reportEngineStopFromError(new Error(LATER))).toBe(true)
    expect(reportEngineStopFromError(new Error('something else'))).toBe(false)
    expect(toast).toHaveBeenCalledTimes(1)
    expect(toast).toHaveBeenCalledWith(expect.stringContaining('Crashy by Xleth Test'), 'error')
  })
})
