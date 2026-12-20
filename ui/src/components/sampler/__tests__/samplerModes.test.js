import { describe, expect, it } from 'vitest'
import {
  START_FROM, describeStartFrom, effectProps, loopState, noEffectReasons, slotSource, startFromFields, startFromOptions,
} from '../samplerModes.js'

// The engine rules these mirror (engine/src/audio/Sampler.cpp):
//   useLoop = crossfadeEnabled && loopEnabled && loopEnd > loopStart, off while the slot stretches to the note
//   xfade   = useLoop && loopMode != PingPong
//   a note exits its loop on release only when EVERY looping layer opted in (armExitLoopTail)
//   legato is read in the mono branch only; portamentoSamplesFor() is 0 while portamentoEnabled is false
const base = {
  loopEnabled: false, longNoteMode: 0, pitchEngine: 0, crossfadeEnabled: true,
  loopStart: 0, loopEnd: 0, loopMode: 0, exitLoopOnRelease: false,
  monoEnabled: false, portamentoEnabled: false, portamentoTimeMs: 100, arpEnabled: false,
}
const LOOP_FIELDS = ['crossfadeSamples', 'loopStart', 'loopEnd', 'loopMode', 'exitLoopOnRelease']

describe('loopState: does the loop play', () => {
  it('needs Past the end = Loop, Key up = Stops note, and a loop with some length', () => {
    expect(loopState(base, 48000)).toMatchObject({ plays: false, reason: 'Notes, Past the end is not Loop' })
    expect(loopState({ ...base, loopEnabled: true }, 48000).plays).toBe(true)
    expect(loopState({ ...base, loopEnabled: true, crossfadeEnabled: false }, 48000).reason).toContain('Key up is Ignored')
    expect(loopState({ ...base, loopEnabled: true, loopStart: 900, loopEnd: 900 }, 48000).reason).toBe('Loop Start is at or past Loop End')
    // loopEnd 0 is "to the end"; a start at the very end leaves nothing to loop.
    expect(loopState({ ...base, loopEnabled: true, loopStart: 48000 }, 48000).plays).toBe(false)
  })

  it('a slot that stretches to the note does not loop, whatever loopEnabled says', () => {
    expect(loopState({ ...base, loopEnabled: true, longNoteMode: 1, pitchEngine: 8 }, 48000).plays).toBe(false)
    // Without a voice engine the engine never stretches, so the loop plays.
    expect(loopState({ ...base, loopEnabled: true, longNoteMode: 1, pitchEngine: 0 }, 48000).plays).toBe(true)
  })
})

describe('noEffectReasons: the control-applicability table', () => {
  const fields = (s, ctx) => Object.keys(noEffectReasons(s, ctx)).sort()
  const PLAYBACK_OFF = ['arpDirection', 'arpDivision', 'arpFreeTimeMs', 'arpGate', 'arpRange', 'arpTempoSync',
    'legatoEnabled', 'portamentoCurve', 'portamentoMode']

  it('loop off: every loop control, and nothing in Trim', () => {
    expect(fields(base, { numSamples: 48000 })).toEqual([...LOOP_FIELDS, ...PLAYBACK_OFF].sort())
    for (const f of ['smpStart', 'smpLength', 'fadeInMs', 'fadeOutMs', 'declickMs', 'rootNote', 'pitchEngine', 'prepStretch']) {
      expect(noEffectReasons(base)[f]).toBeUndefined()
    }
  })

  it('loop playing: all loop controls act; Ping-pong has no crossfade', () => {
    const on = { ...base, loopEnabled: true }
    expect(fields(on, { numSamples: 48000 })).toEqual(PLAYBACK_OFF)
    expect(noEffectReasons({ ...on, loopMode: 1 }, { numSamples: 48000 }).crossfadeSamples).toContain('Ping-pong')
    expect(noEffectReasons({ ...on, loopMode: 2 }, { numSamples: 48000 }).crossfadeSamples).toBeUndefined()
  })

  it('Key up Ignored and Stretch both turn the loop off, with their own reason', () => {
    expect(noEffectReasons({ ...base, loopEnabled: true, crossfadeEnabled: false }).loopMode).toContain('Key up is Ignored')
    expect(noEffectReasons({ ...base, longNoteMode: 1, pitchEngine: 6 }).crossfadeSamples).toContain('Past the end is not Loop')
  })

  it('an empty loop keeps its two points lit: they are what to fix', () => {
    const r = noEffectReasons({ ...base, loopEnabled: true, loopStart: 500, loopEnd: 400 }, { numSamples: 48000 })
    expect(r.loopStart).toBeUndefined()
    expect(r.loopEnd).toBeUndefined()
    expect(r.crossfadeSamples).toContain('Loop Start is at or past Loop End')
  })

  it('Exit loop does nothing while another heard slot keeps looping', () => {
    const me = { ...base, loopEnabled: true, exitLoopOnRelease: true }
    const keeper = { loopEnabled: true, exitLoopOnRelease: false, loopStart: 0, loopEnd: 0 }
    const why = (slots) => noEffectReasons(me, { slots, slotIndex: 0, numSamples: 48000 }).exitLoopOnRelease
    expect(why([me, keeper])).toContain('slot 2 keeps looping')
    expect(why([me, { ...keeper, exitLoopOnRelease: true }])).toBeUndefined()
    expect(why([me, { ...keeper, loopEnabled: false }])).toBeUndefined()
    // A muted slot has no stream, so it holds nothing back; solo wins over mute.
    expect(why([me, { ...keeper, mute: true }])).toBeUndefined()
    expect(why([{ ...me, solo: true }, keeper])).toBeUndefined()
  })

  it('the stretch algorithm acts only when something is baked', () => {
    expect(noEffectReasons(base, { prepBypassed: true }).prepAlgorithm).toContain('nothing is baked')
    expect(noEffectReasons(base, { prepBypassed: false }).prepAlgorithm).toBeUndefined()
  })

  it('Playback: legato needs Mono, glide shape needs a glide, arp settings need the arp', () => {
    const r = noEffectReasons({ ...base, monoEnabled: true, portamentoEnabled: true, portamentoTimeMs: 80, arpEnabled: true })
    for (const f of PLAYBACK_OFF) expect(r[f], f).toBeUndefined()
    // A stored time with portamento off is not a glide (the engine ignores it).
    expect(noEffectReasons(base).portamentoMode).toContain('Glide Time is 0 ms')
  })

  it('effectProps leads the hint with the reason and sets the dim hook, or passes the hint through', () => {
    expect(effectProps({ a: 'No effect now: x.' }, 'a', 'Hint')).toEqual({ hint: 'No effect now: x. Hint', 'data-no-effect': '' })
    expect(effectProps({}, 'a', 'Hint')).toEqual({ hint: 'Hint' })
  })
})

describe('Start from', () => {
  const NEVER = ['rootNote', 'octave', 'semitone', 'coarse', 'fine', 'smpStart', 'smpLength', 'loopStart', 'loopEnd',
    'crossfadeSamples', 'prepStretch', 'prepShiftCents', 'volume', 'pan', 'mangleChain']

  it('each one writes exactly these fields', () => {
    const f = (id, s = base) => startFromFields(id, s)
    expect(f('oneShot')).toEqual({ loopEnabled: false, longNoteMode: 0, crossfadeEnabled: false })
    expect(f('percussion')).toEqual({ pitchEngine: 0, loopEnabled: false, longNoteMode: 0, crossfadeEnabled: false, fadeInMs: 0 })
    expect(f('vocalSustain')).toEqual({ pitchEngine: 6, loopEnabled: true, longNoteMode: 0, crossfadeEnabled: true, loopMode: 0, exitLoopOnRelease: false })
    expect(f('instrument')).toEqual({ pitchEngine: 0, loopEnabled: true, longNoteMode: 0, crossfadeEnabled: true, loopMode: 0, exitLoopOnRelease: false })
    expect(f('loopRelease')).toEqual({ loopEnabled: true, longNoteMode: 0, crossfadeEnabled: true, exitLoopOnRelease: true })
    expect(f('stretch')).toEqual({ pitchEngine: 6, longNoteMode: 1, loopEnabled: false })
    expect(f('speech')).toEqual({ pitchEngine: 6, loopEnabled: false, longNoteMode: 0 })
    expect(f('nope')).toBeNull()
  })

  it('keeps an engine that already fits: any XLETH engine stretches, only Mono and Mono+ keep formants', () => {
    expect(startFromFields('stretch', { pitchEngine: 9 }).pitchEngine).toBe(9)
    expect(startFromFields('vocalSustain', { pitchEngine: 8 }).pitchEngine).toBe(8)
    expect(startFromFields('speech', { pitchEngine: 7 }).pitchEngine).toBe(6)
  })

  it('never touches the root note, tune, trim, loop points or the bake', () => {
    for (const p of START_FROM) {
      for (const s of [base, { pitchEngine: 9 }]) {
        for (const k of NEVER) expect(p.fields(s), `${p.id}.${k}`).not.toHaveProperty(k)
      }
    }
  })

  it('every loop choice also sets Key up, or its loop would not play', () => {
    for (const p of START_FROM) {
      const f = p.fields(base)
      if (f.loopEnabled) expect(loopState({ ...base, crossfadeEnabled: false, ...f }, 48000).plays, p.id).toBe(true)
    }
  })

  it('the hint is generated from the fields it writes', () => {
    expect(describeStartFrom(startFromFields('vocalSustain', base)))
      .toBe('Sets Engine XLETH Mono, Past the end Loop, Key up Stops note (every slot), Direction Forward, On release Keep looping. Root, tune, trim and loop points are not touched. One Ctrl+Z undoes it.')
    expect(describeStartFrom(startFromFields('stretch', { pitchEngine: 9 }))).toContain('Sets Engine XLETH Speech+, Past the end Stretch.')
    expect(describeStartFrom(startFromFields('percussion', base))).toContain('Engine Resample, Past the end Stop, Key up Ignored (every slot), Fade in 0 ms')
    const opts = startFromOptions(base)
    expect(opts.map((o) => o.label)).toEqual(['One-shot', 'Percussion', 'Vocal sustain', 'Pitched instrument', 'Loop until release', 'Stretch to note', 'Speech, formants kept'])
    for (const o of opts) expect(o.hint).toContain(describeStartFrom(startFromFields(o.value, base)))
  })
})

describe('slotSource: what audio a slot plays', () => {
  it('slot 1 plays the replacement when the region audio was swapped', () => {
    const region = { audioFilePath: 'C:\\p\\cords.mp3', hasSwappedAudio: true, swappedAudioPath: 'C:\\p\\swapped\\r7_cords_tuned.wav' }
    expect(slotSource(region, 0, 'C:\\p\\cords.mp3')).toEqual({
      file: 'cords_tuned.wav', path: 'C:\\p\\swapped\\r7_cords_tuned.wav', replaced: true, original: 'cords.mp3',
    })
    // The other slots play their own file; the swap is the region's.
    expect(slotSource(region, 1, 'C:/p/slots/pad.wav')).toEqual({ file: 'pad.wav', path: 'C:/p/slots/pad.wav', replaced: false, original: '' })
  })

  it('an unswapped region plays its own audio, and a region cut from a video has no file to name', () => {
    expect(slotSource({ hasSwappedAudio: false }, 0, 'C:/x.wav').file).toBe('x.wav')
    expect(slotSource(null, 0, '')).toEqual({ file: '', path: '', replaced: false, original: '' })
  })
})
