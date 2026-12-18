import { describe, expect, it } from 'vitest'
import { formatTune, noteLengthLabel, parseTune, slotTune, tunePatch } from '../samplerFormat.js'
import { crossfadeLength, seamColumn } from '../loopSeam.js'
import { envLevelAt, envShape } from '../modulation/modTime.js'
import { noteBehaviour, noteBehaviourPatch } from '../SamplerMainView.jsx'

const T = ' '

describe('Tune: one box for the four pitch fields', () => {
  it('reads the sum the engine plays and writes it back to coarse + fine', () => {
    expect(slotTune({ octave: 1, semitone: 2, coarse: 3, fine: 50 })).toBeCloseTo(17.5)
    expect(tunePatch(17.5)).toEqual({ octave: 0, semitone: 0, coarse: 18, fine: -50 })
    expect(tunePatch(-25.75)).toEqual({ octave: 0, semitone: 0, coarse: -26, fine: 25 })
    expect(slotTune(tunePatch(-25.75))).toBeCloseTo(-25.75)
    expect(tunePatch(99)).toMatchObject({ coarse: 48, fine: 100 })
  })

  it('formats whole semitones bare and shows cents only when there are some', () => {
    expect(formatTune(7)).toBe(`7${T}st`)
    expect(formatTune(-3.25)).toBe(`−3.25${T}st`)
    expect(formatTune(0)).toBe(`0${T}st`)
  })

  it('parses semitones, cents, octaves and a two-part tune', () => {
    expect(parseTune('7')).toBe(7)
    expect(parseTune('+7.25')).toBe(7.25)
    expect(parseTune('-25 ct')).toBeCloseTo(-0.25)
    expect(parseTune('1 oct')).toBe(12)
    expect(parseTune('7 st 25 ct')).toBeCloseTo(7.25)
    expect(parseTune('−3 st')).toBe(-3)
    expect(parseTune('7 25')).toBeNull()
    expect(parseTune('abc')).toBeNull()
  })
})

describe('note length label (960 PPQ, 4/4)', () => {
  it('names note values, bars and odd lengths', () => {
    expect(noteLengthLabel(240)).toBe('1/16')
    expect(noteLengthLabel(960)).toBe('1/4')
    expect(noteLengthLabel(3840)).toBe('1 bar')
    expect(noteLengthLabel(7680)).toBe('2 bars')
    expect(noteLengthLabel(1440)).toBe('1.5 beats')
  })
})

describe('Env 1 level for the waveform', () => {
  const shape = envShape({
    tempoSync: false, delay: { ms: 10 }, attack: { ms: 100 }, hold: { ms: 50 }, decay: { ms: 200 }, release: { ms: 0 },
    sustainPct: 25,
  }, 120)

  it('runs delay, attack, hold, decay, then sustains', () => {
    expect(envLevelAt(shape, 0.005)).toBe(0)
    expect(envLevelAt(shape, 0.06)).toBeCloseTo(0.5)
    expect(envLevelAt(shape, 0.13)).toBe(1)
    expect(envLevelAt(shape, 0.16 + 0.1)).toBeCloseTo(0.625)
    expect(envLevelAt(shape, 5)).toBeCloseTo(0.25)
  })

  it('reads a tempo-synced stage at the project tempo', () => {
    const sync = envShape({ tempoSync: true, attack: { noteValue: 0 }, sustainPct: 100 }, 120)
    expect(sync.attackSec).toBe(0)
    expect(envLevelAt(sync, 0)).toBe(1)
  })
})

describe('loop seam', () => {
  it('clamps the crossfade like the engine, and Ping-pong has none', () => {
    const base = { crossfadeSamples: 5000, loopStart: 1000, loopEnd: 5000, trimStart: 0, trimEnd: 48000 }
    expect(crossfadeLength(base)).toBe(2000)
    expect(crossfadeLength({ ...base, trimEnd: 1500 })).toBe(500)
    expect(crossfadeLength({ ...base, trimStart: 4600 })).toBe(400)
    expect(crossfadeLength({ ...base, loopMode: 1 })).toBe(0)
    expect(crossfadeLength({ ...base, crossfadeSamples: 0 })).toBe(0)
  })

  it('mixes the two reads with the equal-power quarter-sine', () => {
    // Loop [2, 10), crossfade 4: zone [6, 10) fades raw[6..9] out and raw[2..5] in.
    const raw = new Float32Array([0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 0, 0])
    expect(seamColumn(raw, 2, 10, 4, 6, 7)[1]).toBeCloseTo(1)
    expect(seamColumn(raw, 2, 10, 4, 8, 9)[1]).toBeCloseTo(Math.cos(Math.PI / 4))
    const inc = new Float32Array([0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0])
    expect(seamColumn(inc, 2, 10, 4, 8, 9)[1]).toBeCloseTo(Math.sin(Math.PI / 4))
    // A column wider than one sample holds the range; one outside the zone holds nothing.
    const col = seamColumn(raw, 2, 10, 4, 6, 10)
    expect(col[0]).toBeCloseTo(Math.cos(3 * Math.PI / 8))
    expect(col[1]).toBeCloseTo(1)
    expect(seamColumn(raw, 2, 10, 4, 0, 5)).toBeNull()
    expect(seamColumn(raw, 2, 10, 0, 6, 7)).toBeNull()
  })
})

describe('what a note does past the end of the trim', () => {
  it('is one answer stored as the two engine fields', () => {
    expect(noteBehaviour({ loopEnabled: false, longNoteMode: 0, pitchEngine: 0 })).toBe('stop')
    expect(noteBehaviour({ loopEnabled: true, longNoteMode: 0, pitchEngine: 0 })).toBe('loop')
    expect(noteBehaviour({ loopEnabled: true, longNoteMode: 1, pitchEngine: 8 })).toBe('stretch')
    // The engine only stretches with a voice engine, so Resample reads as what it plays.
    expect(noteBehaviour({ loopEnabled: false, longNoteMode: 1, pitchEngine: 0 })).toBe('stop')
    expect(noteBehaviourPatch('stretch')).toEqual({ longNoteMode: 1, loopEnabled: false })
    expect(noteBehaviourPatch('loop')).toEqual({ longNoteMode: 0, loopEnabled: true })
    expect(noteBehaviourPatch('stop')).toEqual({ longNoteMode: 0, loopEnabled: false })
  })
})
