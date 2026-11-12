import { describe, expect, it } from 'vitest'
import {
  CATEGORIES,
  categorize,
  categoryLabel,
  namePhrase,
  tokeniseCategory,
} from './pluginTaxonomy.js'
import { EFFECT_CATEGORIES } from '../components/mixer/effectCatalog.js'

describe('CATEGORIES', () => {
  it('lists the eleven categories in display order', () => {
    expect(CATEGORIES.map((c) => [c.id, c.label])).toEqual([
      ['dynamics', 'Dynamics'],
      ['eq-filter', 'EQ & Filter'],
      ['distortion', 'Distortion'],
      ['modulation', 'Modulation'],
      ['delay', 'Delay'],
      ['reverb', 'Reverb'],
      ['pitch', 'Pitch'],
      ['spatial', 'Spatial'],
      ['utility', 'Utility'],
      ['analysis', 'Analysis'],
      ['unsorted', 'Unsorted'],
    ])
  })
  it('labels an unknown id as Unsorted', () => {
    expect(categoryLabel('nope')).toBe('Unsorted')
  })
})

describe('categorize: real VST3 / VST2 data', () => {
  it('VST3 Fx|Dynamics → dynamics (declared)', () => {
    expect(categorize({ rawCategory: 'Fx|Dynamics', name: 'Pro-C 2', format: 'VST3' }))
      .toEqual({ categoryId: 'dynamics', source: 'declared' })
  })
  it('VST3 Fx|Reverb → reverb', () => {
    expect(categorize({ rawCategory: 'Fx|Reverb', name: 'TAL-Reverb-4', format: 'VST3' }).categoryId)
      .toBe('reverb')
  })
  it('VST3 Fx|Delay|Distortion → delay (priority, not token order)', () => {
    expect(categorize({ rawCategory: 'Fx|Delay|Distortion', name: 'X', format: 'VST3' }))
      .toEqual({ categoryId: 'delay', source: 'declared' })
    expect(categorize({ rawCategory: 'Fx|Distortion|Delay', name: 'X', format: 'VST3' }).categoryId)
      .toBe('delay')
  })
  it('VST2 with an empty category: ValhallaVintageVerb → reverb (name-guess)', () => {
    expect(categorize({ rawCategory: '', name: 'ValhallaVintageVerb', format: 'VST' }))
      .toEqual({ categoryId: 'reverb', source: 'name-guess' })
  })
  it('EchoBoy → delay', () => {
    expect(categorize({ rawCategory: '', name: 'EchoBoy', format: 'VST' }))
      .toEqual({ categoryId: 'delay', source: 'name-guess' })
  })
  it('Decapitator → unsorted', () => {
    expect(categorize({ rawCategory: 'Effect', name: 'Decapitator', format: 'VST' }))
      .toEqual({ categoryId: 'unsorted', source: 'none' })
  })
  it('CamelCrusher → unsorted', () => {
    expect(categorize({ rawCategory: 'Effect', name: 'CamelCrusher', format: 'VST' }))
      .toEqual({ categoryId: 'unsorted', source: 'none' })
  })
  it('ignores Fx / Stereo / Mastering / tools tokens', () => {
    expect(tokeniseCategory('Fx|Stereo|Mastering|Tools|Mono|Instrument|audio-effect|effect')).toEqual([])
    expect(categorize({ rawCategory: 'Fx|Dynamics|Mastering', name: 'L' }).categoryId).toBe('dynamics')
  })
  it('matches multi-word phrases on whole words', () => {
    expect(categorize({ rawCategory: 'Fx|Pitch Shift', name: 'X' }).categoryId).toBe('pitch')
    expect(categorize({ rawCategory: 'Fx|EQ', name: 'X' }).categoryId).toBe('eq-filter')
    expect(categorize({ rawCategory: 'Fx; Spatial', name: 'X' }).categoryId).toBe('spatial')
    // "Amplitube" is not the word "amp"; "ring" needs a whole word too.
    expect(categorize({ rawCategory: '', name: 'Amplitube' }).categoryId).toBe('unsorted')
    expect(categorize({ rawCategory: '', name: 'Springverb' }).categoryId).toBe('unsorted')
  })
  it('a declared match wins over the name', () => {
    expect(categorize({ rawCategory: 'Fx|Filter', name: 'ValhallaVintageVerb' }))
      .toEqual({ categoryId: 'eq-filter', source: 'declared' })
  })
  it('VST2 JUCE categories: Reverb / Spacial / Analysis / Synth', () => {
    expect(categorize({ rawCategory: 'Reverb', name: 'Q' }).categoryId).toBe('reverb')
    expect(categorize({ rawCategory: 'Analysis', name: 'Q' }).categoryId).toBe('analysis')
    expect(categorize({ rawCategory: 'Synth', name: 'kHs Gain' }))
      .toEqual({ categoryId: 'utility', source: 'name-guess' })
  })
  it('CamelCase splitting', () => {
    expect(namePhrase('ValhallaVintageVerb')).toBe('valhalla vintage verb')
    expect(namePhrase('OTTComp')).toBe('ott comp')
    expect(namePhrase('TAL-Reverb-4')).toBe('tal reverb 4')
  })
})

describe('stock catalog takes ids and labels from CATEGORIES', () => {
  it('every stock category id is a taxonomy id with the taxonomy label, in taxonomy order', () => {
    const order = CATEGORIES.map((c) => c.id)
    let last = -1
    for (const category of EFFECT_CATEGORIES) {
      const idx = order.indexOf(category.id)
      expect(idx).toBeGreaterThan(last)
      last = idx
      expect(category.label).toBe(categoryLabel(category.id))
    }
  })
  it('the old Time category is split into Delay and Reverb', () => {
    const byId = Object.fromEntries(EFFECT_CATEGORIES.map((c) => [c.id, c.submenu.map((e) => e.id)]))
    expect(byId.delay).toEqual(['delay'])
    expect(byId.reverb).toEqual(['reverb'])
    expect(EFFECT_CATEGORIES.some((c) => c.label === 'Time')).toBe(false)
  })
})
