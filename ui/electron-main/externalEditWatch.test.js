import { describe, expect, it } from 'vitest'
import watch from './externalEditWatch.js'

const { createStableDetector, parseFfmpegAudioInfo, safeFileStem } = watch
const f = (name, size, mtimeMs) => ({ name, size, mtimeMs })

describe('a file an editor is writing', () => {
  it('the working file as XLETH wrote it is not news', () => {
    const poll = createStableDetector([f('a.wav', 10, 1)])
    for (let i = 0; i < 5; i++) expect(poll([f('a.wav', 10, 1)])).toEqual([])
  })

  it('is reported once, only after it stops growing', () => {
    const poll = createStableDetector([f('a.wav', 10, 1)])
    expect(poll([f('a.wav', 20, 2)])).toEqual([])
    expect(poll([f('a.wav', 30, 3)])).toEqual([])   // still being written
    expect(poll([f('a.wav', 30, 3)])).toEqual([])
    expect(poll([f('a.wav', 30, 3)])).toEqual(['a.wav'])
    expect(poll([f('a.wav', 30, 3)])).toEqual([])
  })

  it('an export beside it counts too, and an empty file never does', () => {
    const poll = createStableDetector([f('a.wav', 10, 1)])
    const now = [f('a.wav', 10, 1), f('a_tuned.wav', 50, 9), f('empty.wav', 0, 9)]
    poll(now); poll(now)
    expect(poll(now)).toEqual(['a_tuned.wav'])
  })

  it('saved a second time is reported a second time', () => {
    const poll = createStableDetector([])
    const a = [f('a.wav', 5, 1)], b = [f('a.wav', 5, 2)]
    poll(a); poll(a); expect(poll(a)).toEqual(['a.wav'])
    poll(b); poll(b); expect(poll(b)).toEqual(['a.wav'])
  })
})

describe('reading it', () => {
  it('takes length, rate and channels from the ffmpeg banner', () => {
    const banner = 'Duration: 00:00:01.12, bitrate: 705 kb/s\n  Stream #0:0: Audio: pcm_s16le ([1][0][0][0] / 0x0001), 44100 Hz, 1 channels, s16, 705 kb/s'
    expect(parseFfmpegAudioInfo(banner)).toMatchObject({ sampleRate: 44100, channels: 1 })
    expect(parseFfmpegAudioInfo(banner).duration).toBeCloseTo(1.12)
  })

  it('is null for something that is not audio', () => {
    expect(parseFfmpegAudioInfo('a.wav: Invalid data found when processing input')).toBeNull()
  })

  it('names the file after the sample, without characters Windows refuses', () => {
    expect(safeFileStem('Pitch 83 - C4: "no"?')).toBe('Pitch 83 - C4_ _no__')
    expect(safeFileStem('...')).toBe('sample')
  })
})
