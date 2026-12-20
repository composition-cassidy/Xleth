import { describe, expect, it } from 'vitest'
import {
  HANDLE_HIT, beginHandleDrag, handleReadout, moveHandleDrag, pickHandle, resetHandle,
} from '../waveHandles.js'

const T = '\u2009'

describe('pickHandle: which handle a press takes', () => {
  // A 130 px tall waveform; trim 100..700, loop 300..500.
  const at = (x, y, over = {}) => pickHandle({
    x, y, waveH: 130, trimStartX: 100, trimEndX: 700, loopStartX: 300, loopEndX: 500, loopActive: true, ...over,
  })

  it('reaches at least 8 px either side of a line, and no further', () => {
    expect(HANDLE_HIT).toBeGreaterThanOrEqual(8)
    expect(at(100 - HANDLE_HIT, 10)).toBe('smpStart')
    expect(at(100 + HANDLE_HIT, 120)).toBe('smpStart')
    expect(at(100 + HANDLE_HIT + 1, 10)).toBeNull()
    expect(at(700, 60)).toBe('smpEnd')
    expect(at(300, 10)).toBe('loopStart')
    expect(at(500, 120)).toBe('loopEnd')
    expect(at(400, 60)).toBeNull()
  })

  it('a handle that stands alone is taken at any height', () => {
    expect(at(300, 0)).toBe('loopStart')
    expect(at(100, 129)).toBe('smpStart')
  })

  it('where trim and loop meet: the top half takes the trim, the bottom half the loop', () => {
    const both = { loopStartX: 100, loopEndX: 700 }
    expect(at(100, 10, both)).toBe('smpStart')
    expect(at(100, 64, both)).toBe('smpStart')
    expect(at(100, 65, both)).toBe('loopStart')
    expect(at(703, 120, both)).toBe('loopEnd')
    // Within reach of both, a few px apart: the same rule, not "whichever is nearer".
    expect(at(104, 10, { loopStartX: 106 })).toBe('smpStart')
    expect(at(104, 120, { loopStartX: 106 })).toBe('loopStart')
  })

  it('a loop that does not play never takes a press from a trim handle', () => {
    const idle = { loopStartX: 100, loopEndX: 700, loopActive: false }
    expect(at(100, 120, idle)).toBe('smpStart')
    expect(at(700, 129, idle)).toBe('smpEnd')
    // Away from the trim it can still be set.
    expect(at(300, 120, { loopActive: false })).toBe('loopStart')
  })

  it('two ends of one pair within reach: the nearer, and on a tie the side the press is on', () => {
    expect(at(103, 10, { trimEndX: 108 })).toBe('smpStart')
    expect(at(106, 10, { trimEndX: 108 })).toBe('smpEnd')
    expect(at(98, 10, { trimEndX: 100 })).toBe('smpStart')
    expect(at(102, 10, { trimEndX: 100 })).toBe('smpEnd')
  })
})

describe('handle drag: grab-relative, Shift fine', () => {
  it('keeps the offset between pointer and handle (no jump on the first move)', () => {
    const d = beginHandleDrag(4800, 83, false)
    expect(moveHandleDrag(d, 83, false, 60)).toBe(4800)
    expect(moveHandleDrag(d, 93, false, 60)).toBe(5400)
    expect(d.usedFine).toBe(false)
  })

  it('Shift moves a tenth as far, and toggling it mid-drag never jumps', () => {
    const d = beginHandleDrag(1000, 0, false)
    expect(moveHandleDrag(d, 10, false, 100)).toBe(2000)
    expect(moveHandleDrag(d, 10, true, 100)).toBe(2000)
    expect(moveHandleDrag(d, 20, true, 100)).toBe(2100)
    expect(d.usedFine).toBe(true)
    expect(moveHandleDrag(d, 20, false, 100)).toBe(2100)
    expect(moveHandleDrag(d, 30, false, 100)).toBe(3100)
  })

  it('Shift held at the press stays fine for the whole drag, like the kit', () => {
    const d = beginHandleDrag(0, 0, true)
    expect(moveHandleDrag(d, 100, false, 10)).toBe(100)
    expect(d.usedFine).toBe(true)
  })
})

describe('resetHandle: one handle back to its default', () => {
  const cur = { smpStart: 4800, smpLength: 24000, loopStart: 6000, loopEnd: 20000, numSamples: 48000 }

  it('trim start goes to the first sample and the end stays put', () => {
    expect(resetHandle('smpStart', cur)).toEqual({ smpStart: 0, smpLength: 28800 })
    // An end at the end of the sample stays "to the end" (0).
    expect(resetHandle('smpStart', { ...cur, smpLength: 0 })).toEqual({ smpStart: 0, smpLength: 0 })
    expect(resetHandle('smpStart', { ...cur, smpLength: 43200 })).toEqual({ smpStart: 0, smpLength: 0 })
  })

  it('trim end goes to the end of the sample and the start stays put', () => {
    expect(resetHandle('smpEnd', cur)).toEqual({ smpStart: 4800, smpLength: 0 })
  })

  it('loop start goes to 0, loop end to the end, each leaving the other', () => {
    expect(resetHandle('loopStart', cur)).toEqual({ loopStart: 0, loopEnd: 20000 })
    expect(resetHandle('loopStart', { ...cur, loopEnd: 48000 })).toEqual({ loopStart: 0, loopEnd: 0 })
    expect(resetHandle('loopEnd', cur)).toEqual({ loopStart: 6000, loopEnd: 0 })
    expect(resetHandle('nope', cur)).toBeNull()
  })
})

describe('handleReadout', () => {
  it('prints the handle value as time and samples, and the span it bounds', () => {
    expect(handleReadout('smpEnd', { start: 4800, end: 36000 }, 48000))
      .toBe(`Trim end 750${T}ms · 36,000 samples · trim 650${T}ms`)
    expect(handleReadout('loopStart', { start: 48000, end: 96000 }, 48000))
      .toBe(`Loop start 1.00${T}s · 48,000 samples · loop 1.00${T}s`)
  })
})
