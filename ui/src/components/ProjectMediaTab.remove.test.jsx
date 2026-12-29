// @vitest-environment jsdom
//
// Browser > Media > Remove: when it asks, what it says, and what each button does.
import React, { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import ProjectMediaTab, { sourceUsageText } from './ProjectMediaTab.jsx'
import { ToastProvider } from './Toast.jsx'
import XlethRootContext from '../windowing/contexts/XlethRootContext.jsx'
import { timelineEvents } from '../timelineEvents.js'
import { HISTORY_EVENTS } from '../utils/historyStep.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const video = { id: 7, name: 'video.mp4', filePath: 'media/video.mp4', hasVideo: true, fps: 30, duration: 4, width: 640, height: 360 }
const still = { ...video, id: 8, name: 'photo.jpg', filePath: 'media/photo.jpg', duration: 1 / 30 }

let container, root, sources, usage, project

const settle = () => act(async () => { await new Promise((r) => setTimeout(r, 20)) })
const buttons = () => [...document.body.querySelectorAll('button, [role="menuitem"]')]
const button = (text) => buttons().find((b) => b.textContent.trim() === text)
const dialog = () => document.body.querySelector('[role="dialog"], [role="alertdialog"]')
const click = async (text) => {
  const target = button(text)
  expect(target, `no "${text}" button`).toBeTruthy()
  await act(async () => { target.click() })
  await settle()
}

async function removeFromMenu(name) {
  const row = [...container.querySelectorAll('[role="option"]')].find((r) => r.textContent.includes(name))
  expect(row, `no row for ${name}`).toBeTruthy()
  await act(async () => { row.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true })) })
  const item = buttons().find((b) => b.textContent.trim().startsWith('Remove'))
  expect(item, 'no Remove item').toBeTruthy()
  await act(async () => { item.click() })
  await settle()
}

beforeEach(async () => {
  sources = [video, still]
  usage = { samples: 0, clips: 0, patterns: 0 }
  project = {
    getSourceUsage: vi.fn(async () => usage),
    getSourceThumbnail: vi.fn(async () => null),
    removeSource: vi.fn(async (id) => { sources = sources.filter((s) => s.id !== id); return usage }),
  }
  window.xleth = {
    project,
    timeline: { getSources: async () => sources, getRegions: async () => [] },
  }
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
  await act(async () => {
    root.render(
      <XlethRootContext.Provider value={{}}>
        <ToastProvider><ProjectMediaTab /></ToastProvider>
      </XlethRootContext.Provider>,
    )
  })
  await settle()
})

afterEach(() => {
  act(() => root.unmount())
  document.body.innerHTML = ''
  delete window.xleth
})

describe('what the dialog says', () => {
  it.each([
    [{ samples: 6, clips: 24, patterns: 2 },
      "6 samples and 24 clips use 'video.mp4'. 2 patterns will keep their notes but lose their sample."],
    [{ samples: 1, clips: 0, patterns: 0 }, "1 sample uses 'video.mp4'."],
    [{ samples: 1, clips: 1, patterns: 1 },
      "1 sample and 1 clip use 'video.mp4'. 1 pattern will keep its notes but lose its sample."],
    [{ samples: 0, clips: 3, patterns: 0 }, "3 clips use 'video.mp4'."],
  ])('%o', (counts, text) => expect(sourceUsageText('video.mp4', counts)).toBe(text))
})

describe('Remove', () => {
  it('acts at once when nothing uses the media', async () => {
    await removeFromMenu('video.mp4')
    expect(project.getSourceUsage).toHaveBeenCalledWith(7)
    expect(dialog()).toBeNull()
    expect(project.removeSource).toHaveBeenCalledTimes(1)
    expect(container.textContent).not.toContain('video.mp4')
  })

  it('asks when it is in use, with Cancel focused and no word about undo', async () => {
    usage = { samples: 6, clips: 24, patterns: 2 }
    await removeFromMenu('video.mp4')
    expect(project.removeSource).not.toHaveBeenCalled()
    expect(dialog().textContent).toContain(sourceUsageText('video.mp4', usage))
    expect(dialog().textContent).not.toMatch(/undo|undone|Ctrl/i)
    expect(document.activeElement).toBe(button('Cancel'))
    await click('Cancel')
    expect(dialog()).toBeNull()
    expect(project.removeSource).not.toHaveBeenCalled()
  })

  it.each([['Media only', false], ['Remove everything', true]])('%s sends cascade=%s', async (label, cascade) => {
    usage = { samples: 6, clips: 24, patterns: 2 }
    await removeFromMenu('video.mp4')
    await click(label)
    expect(project.removeSource.mock.calls).toEqual([[7, cascade]])
  })

  it('every panel reads again afterwards', async () => {
    const seen = new Set()
    const on = (e) => seen.add(e.type)
    HISTORY_EVENTS.forEach((t) => timelineEvents.addEventListener(t, on))
    await removeFromMenu('video.mp4')
    HISTORY_EVENTS.forEach((t) => timelineEvents.removeEventListener(t, on))
    expect([...seen].sort()).toEqual([...HISTORY_EVENTS].sort())
  })

  it('a still does not count its hidden sample, and takes it along', async () => {
    usage = { samples: 1, clips: 0, patterns: 0 }
    await removeFromMenu('photo.jpg')
    expect(dialog()).toBeNull()
    expect(project.removeSource.mock.calls).toEqual([[8, true]])
  })

  it('a still on the timeline asks about its clips only', async () => {
    usage = { samples: 1, clips: 2, patterns: 0 }
    await removeFromMenu('photo.jpg')
    expect(dialog().textContent).toContain("2 clips use 'photo.jpg'.")
    expect(dialog().textContent).not.toContain('sample')
  })

  it('a source brought back by undo is listed again, with its picture', async () => {
    await removeFromMenu('video.mp4')
    project.getSourceThumbnail.mockClear()
    sources = [video, still]
    await act(async () => { timelineEvents.dispatchEvent(new CustomEvent('timeline-sources-changed', { detail: { history: true } })) })
    await settle()
    expect(container.textContent).toContain('video.mp4')
    expect(project.getSourceThumbnail.mock.calls.map((c) => c[0])).toEqual(['media/video.mp4'])
  })
})
