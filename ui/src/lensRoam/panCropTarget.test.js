import { describe, expect, it } from 'vitest'
import { panCropTarget } from './panCropTarget.js'
import { snapFrame } from './freeLayers.js'

const data = {
  tracks: [{ id: 1, name: 'Lead', type: 'Pattern', cloneOf: -1 }, { id: 2, name: 'Vox', type: 'Clip' }, { id: 3, name: 'Empty', type: 'Clip' }],
  clips: [
    { id: 10, trackId: 2, regionId: 5, positionTicks: 0, durationTicks: 960 },
    { id: 11, trackId: 2, regionId: 6, positionTicks: 960, durationTicks: 960 },
  ],
  blocks: [{ id: 20, trackId: 1, patternId: 30, positionTicks: 0 }],
  patterns: [{ id: 30, regionId: 5 }],
  regions: [{ id: 5, name: 'Hit', sourceId: 7 }, { id: 6, name: 'Sound', sourceId: 8 }],
  sources: [{ id: 7, width: 1920, height: 1080 }, { id: 8, hasVideo: false }],
}

describe('panCropTarget', () => {
  it('a clip is framed on its own; a block frames the source it plays', () => {
    expect(panCropTarget({ kind: 'clip', clipId: 10, trackId: 2 }, data).target).toEqual({ kind: 'clip', clipId: 10 })
    expect(panCropTarget({ kind: 'blocks', count: 1, trackId: 1, regionId: 5 }, data).target)
      .toEqual({ kind: 'source', trackId: 1, regionId: 5 })
  })

  it('a track picks its first source, or the clip under the playhead', () => {
    expect(panCropTarget({ kind: 'track', trackId: 1 }, data).target).toEqual({ kind: 'source', trackId: 1, regionId: 5 })
    expect(panCropTarget({ kind: 'track', trackId: 2 }, data, 100).target).toEqual({ kind: 'clip', clipId: 10 })
  })

  it('says why when there is nothing to frame', () => {
    expect(panCropTarget(null, data).reason).toBeTruthy()
    expect(panCropTarget({ kind: 'clip', clipId: 11, trackId: 2 }, data).reason).toMatch(/no picture/)
    expect(panCropTarget({ kind: 'track', trackId: 3 }, data).reason).toMatch(/no clips/)
    expect(panCropTarget({ kind: 'multi', noun: 'clips', count: 2 }, data).reason).toBeTruthy()
  })
})

describe('snapFrame', () => {
  const box = (x, y, w, h) => [{ x, y }, { x: x + w, y }, { x: x + w, y: y + h }, { x, y: y + h }]
  it('catches the source edge and centre, and leaves a far box alone', () => {
    const s = snapFrame(box(0.004, 0.255, 0.5, 0.5), { gridSpacing: 0 })
    expect(s.dx).toBeCloseTo(-0.004)
    expect(s.guideX).toBe(0)
    expect(s.dy).toBeCloseTo(-0.005)   // its middle (0.505) catches the centre line
    expect(s.guideY).toBe(0.5)
    const far = snapFrame(box(0.13, 0.13, 0.3, 0.3), { gridSpacing: 0 })
    expect(far.dx).toBe(0)
    expect(far.guideX).toBeNull()
  })
})
