// Clones (docs/XLETH_CLONE_SPEC.md) have their rows in Motion view. In the Edit view's
// layout they take no row and no track index; only automation lanes they own stay.
import { describe, expect, it } from 'vitest'
import { buildTrackLayout } from './timelineRowLayout.js'

const tracks = [
  { id: 1, name: 'Lead', type: 'Pattern', order: 0, cloneOf: -1 },
  { id: 2, name: 'Lead · Clone 1', type: 'Pattern', order: 1, cloneOf: 1, clone: { kind: 'Voice' } },
  { id: 3, name: 'Lead · Trail 1', type: 'Pattern', order: 2, cloneOf: 1, clone: { kind: 'Trail', delayTicks: 480 } },
  { id: 4, name: 'Bass', type: 'Clip', order: 3, cloneOf: -1 },
]

describe('Clones in the Edit layout', () => {
  it('take no row and no index, so the next track sits right under the source', () => {
    const layout = buildTrackLayout({ tracks })
    expect(layout.rows.map((r) => [r.trackId, r.trackIndex])).toEqual([[1, 0], [4, 1]])
    expect(layout.rows).toEqual(buildTrackLayout({ tracks: tracks.filter((t) => t.cloneOf < 0) }).rows)
    expect(layout.trackIndexAtY(layout.trackTop(1) + 2)).toBe(1)
  })

  it('keep the automation lanes a Clone owns, named after it', () => {
    const layout = buildTrackLayout({ tracks, automationGroups: { 3: { collapsed: false, lanes: [{ id: 9, index: 0, label: 'Opacity' }] } } })
    expect(layout.rows.map((r) => r.rowType)).toEqual(['track', 'automationGroupHeader', 'automationLane', 'track'])
    expect(layout.automationGroupRows[0]).toMatchObject({ ownerTrackId: 3, label: 'Lead · Trail 1' })
    for (let i = 1; i < layout.rows.length; i++) expect(layout.rows[i].y).toBe(layout.rows[i - 1].y + layout.rows[i - 1].height)
  })
})
