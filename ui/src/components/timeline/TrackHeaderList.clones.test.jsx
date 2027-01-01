// @vitest-environment jsdom
//
// Clones (docs/XLETH_CLONE_SPEC.md) have their rows in Motion view: the Edit view's
// header column shows none, only automation lanes a Clone owns.
import React, { act } from 'react'
import { afterEach, beforeEach, expect, it, vi } from 'vitest'
import { createRoot } from 'react-dom/client'
import TrackHeaderList from './TrackHeaderList.jsx'
import { buildTrackLayout } from './timelineRowLayout.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

let container, root

const tracks = [
  { id: 1, name: 'Lead', type: 'Pattern', order: 0, cloneOf: -1, muted: false, solo: true },
  { id: 2, name: 'Lead · Clone 1', type: 'Pattern', order: 1, cloneOf: 1, muted: false, clone: { kind: 'Voice', voice: 1 } },
  { id: 3, name: 'Lead · Trail 1', type: 'Pattern', order: 2, cloneOf: 1, muted: true, clone: { kind: 'Trail', delayTicks: 480, tint: '#f07a2a' } },
  { id: 4, name: 'Bass', type: 'Clip', order: 3, cloneOf: -1, muted: false },
]

function render(automationGroups = null, folderLayout = null) {
  const layout = buildTrackLayout({ tracks, trackHeight: 36, automationGroups, folderLayout })
  act(() => {
    root.render(
      <TrackHeaderList
        tracks={tracks} folderLayout={folderLayout} trackHeight={36}
        onAddTrack={vi.fn()} onMute={vi.fn()} onSolo={vi.fn()} onVisualOnly={vi.fn()} onRename={vi.fn()}
        automationGroupRows={layout.automationGroupRows} automationLaneRows={layout.automationLaneRows}
      />,
    )
  })
}

const names = () => Array.from(container.querySelectorAll('.track-header-name')).map((n) => n.textContent)

beforeEach(() => { container = document.createElement('div'); document.body.appendChild(container); root = createRoot(container) })
afterEach(() => { act(() => root.unmount()); container.remove() })

it('a Clone has no header in the Edit view', () => {
  render()
  expect(names()).toEqual(['Lead', 'Bass'])
})

it('automation lanes a Clone owns keep their header', () => {
  render({ 3: { collapsed: false, lanes: [{ id: 9, index: 0, label: 'Opacity' }] } })
  expect(names()).toEqual(['Lead', 'Bass'])
  expect(container.querySelector('.track-header-automation-group-header').textContent).toContain('Lead · Trail 1')
})

it('a folder counts the tracks it shows, not their Clones', () => {
  render(null, { rootOrder: [{ kind: 'folder', id: 1 }], folders: [{ id: 1, name: 'Synths', collapsed: false, trackIds: [1, 2, 3, 4] }] })
  expect(container.querySelector('.track-folder-count').textContent).toBe('2')
})
