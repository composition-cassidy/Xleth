import { describe, expect, it } from 'vitest'
import {
  EFFECT_CATEGORIES,
  STOCK_EFFECT_IDS,
  STOCK_EFFECT_VENDOR,
  resolveEffectVendorTag,
} from './effectCatalog.js'

// The stock catalog. The add-effect UI (PluginBrowser, P5) lists stock families
// built from EFFECT_CATEGORIES by pluginLibraryStore; these tests pin what ships.

function stockPluginIds() {
  return EFFECT_CATEGORIES.flatMap((category) => category.submenu.map((effect) => effect.id))
}

describe('effectCatalog stock source', () => {
  it('lists the well-known stock effect ids', () => {
    expect(stockPluginIds()).toEqual(
      expect.arrayContaining([
        'compressor', 'glue', 'opto', 'fet', 'varimu', 'limiter', 'overdone', 'transientproc', 'resonancesuppressor',
        'xletheq', 'xlethfilter', 'distortion', 'waveshaper', 'amp',
        'uniflange', 'chorus', 'flanger', 'phaser', 'phanjer',
        'delay', 'reverb', 'smartbalance', 'fedda', 'pitchshifter', 'szkrezh',
      ]),
    )
  })

  it('gives every stock effect a label and exactly one category', () => {
    const ids = stockPluginIds()
    expect(new Set(ids).size).toBe(ids.length)
    expect(STOCK_EFFECT_IDS.size).toBe(ids.length)
    for (const category of EFFECT_CATEGORIES) {
      expect(category.label).toBeTruthy()
      for (const effect of category.submenu) expect(effect.label).toBeTruthy()
    }
  })

  it('resolves the vendor tag: XLETH for stock, the scanned vendor otherwise', () => {
    expect(resolveEffectVendorTag('compressor')).toBe(STOCK_EFFECT_VENDOR)
    expect(resolveEffectVendorTag('VST3-Pro-Q 3-1-2', [{ id: 'VST3-Pro-Q 3-1-2', vendor: ' FabFilter ' }])).toBe('FabFilter')
    expect(resolveEffectVendorTag('VST3-x', [{ id: 'VST3-x', vendor: '' }])).toBeNull()
    expect(resolveEffectVendorTag('')).toBeNull()
  })
})
