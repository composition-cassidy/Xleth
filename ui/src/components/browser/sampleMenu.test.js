import { describe, expect, it, vi } from 'vitest'
import { buildSampleMenu } from './sampleMenu.js'
import { compareAudio, usageText } from './ExternalEditReview.jsx'

const actions = new Proxy({}, { get: (t, k) => (t[k] ??= vi.fn()) })
const labels = ['Kick', 'Snare', 'HiHat', 'Crash', 'Pitch', 'Quote', 'Poop', 'Perc', 'Hit']
const names = (items) => items.filter((i) => i.label).map((i) => i.label)

describe('the sample menu', () => {
  it('has one Move to, holding every category, and stays short', () => {
    const items = buildSampleMenu({ region: { id: 1, label: 'Pitch' }, hasVideo: true, labels, actions })
    expect(names(items).filter((l) => l.startsWith('Move to'))).toEqual(['Move to'])
    const sub = items.find((i) => i.label === 'Move to').items
    expect(sub.map((i) => i.label)).toEqual(labels)
    expect(sub.find((i) => i.label === 'Pitch')).toMatchObject({ checked: true, disabled: true })
    sub.find((i) => i.label === 'Snare').onClick()
    expect(actions.moveTo).toHaveBeenCalledWith('Snare')
    expect(names(items).length).toBeLessThanOrEqual(13)
  })

  it('offers only what applies to the sample', () => {
    const quote = names(buildSampleMenu({ region: { id: 1, label: 'Quote' }, hasVideo: false, labels, actions }))
    expect(quote).toContain('Split Syllables')
    expect(quote).not.toContain('Sampler Settings')
    expect(quote).not.toContain('Revert Audio')
    expect(quote).not.toContain('Swap Video…')
    expect(names(buildSampleMenu({ region: { id: 1, label: 'Pitch', hasSwappedAudio: true }, hasVideo: false, labels, actions }))).toContain('Revert Audio')
  })
})

describe('comparing the two files', () => {
  it('flags only what changed', () => {
    const a = { duration: 0.38, sampleRate: 48000, channels: 2, layout: 'stereo' }
    const b = { duration: 1.12, sampleRate: 48000, channels: 1, layout: 'mono' }
    expect(compareAudio(a, b).map(([name, , , changed]) => [name, changed])).toEqual([['Length', true], ['Rate', false], ['Channels', true]])
  })

  it('says how much of the song follows', () => {
    expect(usageText({ patterns: 2, clips: 1 })).toBe('Used by 2 patterns and 1 clip: all of them play the processed audio after Apply.')
    expect(usageText({ patterns: 1, clips: 0 })).toBe('Used by 1 pattern: it plays the processed audio after Apply.')
    expect(usageText({ patterns: 0, clips: 0 })).toBe('Not used in the song yet.')
  })
})
