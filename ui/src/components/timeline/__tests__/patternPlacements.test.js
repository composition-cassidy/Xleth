import { describe, expect, it } from 'vitest'
import { patternPlacementCounts } from '../timelineDrawing.js'
import { placementHint } from '../PatternListPanel.jsx'

describe('pattern placements', () => {
  it('counts the blocks that place each pattern, once per block list', () => {
    const blocks = [{ patternId: 1 }, { patternId: 2 }, { patternId: 1 }]
    const counts = patternPlacementCounts(blocks)
    expect([...counts]).toEqual([[1, 2], [2, 1]])
    expect(patternPlacementCounts(blocks)).toBe(counts)   // cached: the canvas asks every frame
  })

  it('says what editing a shared pattern does', () => {
    expect(placementHint(0)).toBe(', not placed')
    expect(placementHint(1)).toBe(', placed once')
    expect(placementHint(4)).toBe(', placed 4 times: editing it changes all 4')
  })
})
