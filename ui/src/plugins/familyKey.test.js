import { describe, expect, it } from 'vitest'
import {
  familyKey,
  findVendorNearMisses,
  isStockFamilyKey,
  normaliseName,
  normaliseVendor,
  stockFamilyKey,
} from './familyKey.js'

// The exact-key vectors below are duplicated in engine/test/test_plugin_identity.cpp:
// the engine writes familyKey into project files, so both sides must agree.

describe('familyKey: same family', () => {
  it('Valhalla DSP, LLC + ValhallaDelay == Valhalla DSP + ValhallaDelay', () => {
    expect(familyKey('Valhalla DSP, LLC', 'ValhallaDelay')).toBe(familyKey('Valhalla DSP', 'ValhallaDelay'))
  })
  it('Kilohearts Carve EQ matches across VST3/VST', () => {
    expect(familyKey('Kilohearts', 'Carve EQ')).toBe(familyKey('Kilohearts', 'Carve EQ (x64)'))
    expect(familyKey('Kilohearts', 'Carve EQ')).toBe(familyKey('Kilohearts', 'Carve EQ VST'))
  })
  it('FabFilter Pro-Q 4 matches across formats', () => {
    expect(familyKey('FabFilter', 'Pro-Q 4')).toBe(familyKey('FabFilter', 'Pro-Q 4 VST3'))
    expect(familyKey('FabFilter', 'Pro-Q 4')).toBe(familyKey('FabFilter', 'Pro-Q 4 (CLAP)'))
  })
})

describe('familyKey: different families', () => {
  it('Ozone 11 Imager vs Ozone 11 Clarity', () => {
    expect(familyKey('iZotope', 'Ozone 11 Imager')).not.toBe(familyKey('iZotope', 'Ozone 11 Clarity'))
  })
  it('H910 Harmonizer vs H910 Dual Harmonizer', () => {
    expect(familyKey('Eventide', 'H910 Harmonizer')).not.toBe(familyKey('Eventide', 'H910 Dual Harmonizer'))
  })
  it('Pro-C 2 vs Pro-C 3', () => {
    expect(familyKey('FabFilter', 'Pro-C 2')).not.toBe(familyKey('FabFilter', 'Pro-C 3'))
  })
  it('does not merge on name when vendors differ', () => {
    expect(familyKey('Acme', 'Reverb')).not.toBe(familyKey('Other', 'Reverb'))
  })
})

describe('familyKey: exact keys (shared with the engine test)', () => {
  const cases = [
    ['Valhalla DSP, LLC', 'ValhallaDelay', 'valhalladsp::valhalladelay'],
    ['Kilohearts', 'Carve EQ', 'kilohearts::carveeq'],
    ['Kilohearts', 'Carve EQ (x64)', 'kilohearts::carveeq'],
    ['FabFilter', 'Pro-Q 4', 'fabfilter::proq4'],
    ['FabFilter', 'Pro-Q 4 VST3', 'fabfilter::proq4'],
    ['iZotope, Inc.', 'Ozone 11 Imager', 'izotope::ozone11imager'],
    ['Foo S.A.', 'Bar_x64', 'foo::bar'],
    ['Some Co., Ltd.', 'Thing VST 64-bit', 'some::thing'],
    ['Clap Audio', 'Clap', 'clapaudio::clap'],
    ['Inc', 'VST', 'inc::vst'],
    ['Ünïcödé Äudio GmbH', 'Crème Brûlée 64-bit', 'unicodeaudio::cremebrulee'],
    ['Ｆab', 'Pro‑Q²', 'fab::proq2'],
    ['', '', '::'],
    ['Echelon', 'UniFlange', 'echelon::uniflange'],
  ]
  it.each(cases)('familyKey(%j, %j) = %j', (vendor, name, expected) => {
    expect(familyKey(vendor, name)).toBe(expected)
  })

  it('never strips the only word', () => {
    expect(normaliseName('VST3')).toBe('vst3')
    expect(normaliseVendor('LLC')).toBe('llc')
  })

  it('tolerates null/undefined', () => {
    expect(familyKey(undefined, null)).toBe('::')
  })
})

describe('stock family keys', () => {
  it('prefixes xleth::', () => {
    expect(stockFamilyKey('compressor')).toBe('xleth::compressor')
    expect(isStockFamilyKey('xleth::compressor')).toBe(true)
    expect(isStockFamilyKey('fabfilter::proq4')).toBe(false)
  })
})

describe('findVendorNearMisses', () => {
  it('reports the same name under vendors the rules do not unify', () => {
    const misses = findVendorNearMisses([
      { vendor: 'Kilohearts', name: 'Disperser' },
      { vendor: 'kiloHearts AB', name: 'Disperser' },     // unified by the rules → no miss
      { vendor: 'Kilo Hearts Audio', name: 'Disperser' }, // differs → miss
      { vendor: 'FabFilter', name: 'Pro-Q 4' },
    ])
    expect(misses).toHaveLength(1)
    expect(misses[0].name).toBe('disperser')
    expect(misses[0].vendors).toEqual(['Kilohearts', 'Kilo Hearts Audio'])
  })
})
