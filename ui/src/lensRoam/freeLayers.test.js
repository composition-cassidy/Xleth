import { describe, expect, it } from 'vitest'
import { cellGeometry } from './lensRoamModel.js'
import { arrangeBoxes, fitGrid, layerRect, roamForRect, snapAngle, snapRect, snapSize } from './freeLayers.js'

const layout = (box) => ({
  canvasWidth: 1920, canvasHeight: 1080, columns: 3, rows: 3,
  slots: [], fullscreenLayers: [{ trackId: 1, placement: 'behind', opacity: 1, zOrder: 0, ...(box ? { box } : {}) }],
})

describe('free layer geometry', () => {
  it('a boxed layer is at home in its box and moves in canvas fractions', () => {
    const geo = cellGeometry(layout({ x: 0.5, y: 0, w: 0.5, h: 0.5 }), { id: 1 })
    expect(geo.home).toEqual({ x: 0.5, y: 0, w: 0.5, h: 0.5 })
    expect(geo.unit).toEqual({ w: 1, h: 1 })
    expect(geo.boxed).toBe(true)
  })

  it('a layer without a box is the whole canvas', () => {
    const geo = cellGeometry(layout(null), { id: 1 })
    expect(geo.home).toEqual({ x: 0, y: 0, w: 1, h: 1 })
    expect(geo.boxed).toBe(false)
  })

  it('roamForRect and layerRect are inverses', () => {
    const geo = cellGeometry(layout({ x: 0, y: 0, w: 0.5, h: 0.5 }), { id: 1 })
    const target = { x: 0.6, y: 0.1, w: 0.25, h: 0.5 }
    const roam = roamForRect(geo, target)
    expect(roam.scaleLinked).toBe(false)
    const back = layerRect(geo, roam)
    for (const k of ['x', 'y', 'w', 'h']) expect(back[k]).toBeCloseTo(target[k], 9)
    expect(roamForRect(geo, { x: 0.25, y: 0.25, w: 0.25, h: 0.25 }).scaleLinked).toBe(true)
  })
})

describe('auto-arrange', () => {
  it('fills the collage row by row with the gap split around each box', () => {
    const boxes = arrangeBoxes(3, { columns: 2, rows: 2, gap: 0.1 })
    expect(boxes[0].x).toBeCloseTo(0.025)
    expect(boxes[0].w).toBeCloseTo(0.45)
    expect(boxes[1].x).toBeCloseTo(0.525)
    expect(boxes[2].y).toBeCloseTo(0.525)
  })

  it('wraps when there are more layers than cells, and picks a grid that fits', () => {
    const boxes = arrangeBoxes(5, { columns: 2, rows: 2 })
    expect(boxes[4]).toEqual(boxes[0])
    expect(fitGrid(5)).toEqual({ columns: 3, rows: 2 })
    expect(fitGrid(1)).toEqual({ columns: 1, rows: 1 })
  })
})

describe('the magnet', () => {
  it('snaps an edge to the canvas centre and reports the guide', () => {
    const s = snapRect({ x: 0.493, y: 0.21, w: 0.3, h: 0.27 }, { gridSpacing: 0 })
    expect(s.rect.x).toBeCloseTo(0.5)
    expect(s.guideX).toBe(0.5)
    expect(s.rect.y).toBe(0.21)
    expect(s.guideY).toBeNull()
  })

  it('snaps to another layer edge and to the snap grid', () => {
    const other = { x: 0.1, y: 0.1, w: 0.33, h: 0.2 }
    expect(snapRect({ x: 0.435, y: 0.6, w: 0.2, h: 0.2 }, { others: [other], gridSpacing: 0 }).rect.x).toBeCloseTo(0.43)
    expect(snapRect({ x: 0.148, y: 0.6, w: 0.2, h: 0.2 }, { gridSpacing: 5 }).rect.x).toBeCloseTo(0.15)
  })

  it('leaves a rect alone when nothing is near', () => {
    const r = { x: 0.123, y: 0.377, w: 0.2, h: 0.2 }
    expect(snapRect(r, { gridSpacing: 0, thresholdX: 0.005, thresholdY: 0.005 }).rect).toEqual(r)
  })

  it('snaps rotation and size', () => {
    expect(snapAngle(43, 5)).toBe(45)
    expect(snapAngle(43, 0)).toBe(43)
    expect(snapSize(0.26, 5)).toBeCloseTo(0.25)
    expect(snapSize(0.01, 5)).toBeCloseTo(0.05)
  })
})
