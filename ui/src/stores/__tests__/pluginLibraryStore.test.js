import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import usePluginLibraryStore, {
  SEARCH_BONUS_CAP,
  buildFamilies,
  buildSearchIndex,
  searchFamilies,
  toLegacyPluginList,
} from '../pluginLibraryStore.js'
import { EFFECT_CATEGORIES } from '../../components/mixer/effectCatalog.js'

const STOCK_COUNT = EFFECT_CATEGORIES.reduce((n, c) => n + c.submenu.length, 0)

function entry(over) {
  return {
    stableId: `${over.format ?? 'VST3'}:1:2`,
    legacyId: `${over.format ?? 'VST3'}-${over.name}-abc-1`,
    format: 'VST3',
    vendor: 'Kilohearts',
    version: '1.0',
    rawCategory: 'Fx',
    isInstrument: false,
    numInputs: 2,
    numOutputs: 2,
    fileOrIdentifier: `C:\\${over.name}`,
    fileTime: 1,
    ...over,
  }
}

const ENTRIES = [
  entry({ name: 'Carve EQ', format: 'VST3', rawCategory: 'Fx|EQ' }),
  entry({ name: 'Carve EQ', format: 'VST', rawCategory: 'Effect' }),
  entry({ name: 'Disperser', format: 'VST', rawCategory: 'Effect' }),
  entry({ name: 'Disperser', format: 'VST3', rawCategory: 'Fx|Filter' }),
  entry({ name: 'ValhallaVintageVerb', vendor: 'Valhalla DSP, LLC', format: 'VST', rawCategory: '' }),
  entry({ name: 'Pro-Q 4', vendor: 'FabFilter', rawCategory: 'Fx|EQ' }),
  entry({ name: 'Decapitator', vendor: 'SoundToys', format: 'VST', rawCategory: 'Effect' }),
  entry({ name: 'Phase Plant', rawCategory: 'Instrument|Synth', isInstrument: true }),
]

describe('buildFamilies', () => {
  it('groups formats into one family and picks the active variant by formatOrder', () => {
    const { families } = buildFamilies({ entries: ENTRIES })
    const carve = families.find((f) => f.familyKey === 'kilohearts::carveeq')
    expect(carve.variants.map((v) => v.format)).toEqual(['VST3', 'VST'])
    expect(carve.active.format).toBe('VST3')
    expect(carve.pluginId).toBe(carve.active.legacyId)
    expect(families.filter((f) => !f.isStock)).toHaveLength(6)
    expect(families.filter((f) => f.isStock)).toHaveLength(STOCK_COUNT)
  })

  it('preferredFormat beats formatOrder', () => {
    const meta = { version: 1, formatOrder: ['CLAP', 'VST3', 'VST'], families: { 'kilohearts::carveeq': { preferredFormat: 'VST' } } }
    const carve = buildFamilies({ entries: ENTRIES, meta }).families.find((f) => f.familyKey === 'kilohearts::carveeq')
    expect(carve.active.format).toBe('VST')
  })

  it('a VST2 variant with no category inherits its VST3 sibling’s declared one', () => {
    const meta = { families: { 'kilohearts::disperser': { preferredFormat: 'VST' } } }
    const d = buildFamilies({ entries: ENTRIES, meta }).families.find((f) => f.familyKey === 'kilohearts::disperser')
    expect(d.active.format).toBe('VST')
    expect([d.categoryId, d.categorySource]).toEqual(['eq-filter', 'declared'])
  })

  it('category: declared, name-guess, none, override', () => {
    const meta = { families: { 'soundtoys::decapitator': { categoryOverride: 'distortion' } } }
    const fams = buildFamilies({ entries: ENTRIES, meta }).families
    const get = (k) => fams.find((f) => f.familyKey === k)
    expect(get('valhalladsp::valhallavintageverb')).toMatchObject({ categoryId: 'reverb', categorySource: 'name-guess' })
    expect(get('soundtoys::decapitator')).toMatchObject({ categoryId: 'distortion', categorySource: 'override' })
    expect(buildFamilies({ entries: ENTRIES }).families.find((f) => f.familyKey === 'soundtoys::decapitator'))
      .toMatchObject({ categoryId: 'unsorted', categorySource: 'none' })
    expect(get('xleth::reverb')).toMatchObject({ isStock: true, categoryId: 'reverb', stockId: 'reverb', vendor: 'XLETH' })
  })

  it('gold needs score ≥ 2.5; stock effects can turn gold', () => {
    const now = Date.UTC(2026, 10, 12)
    const meta = { families: {
      'xleth::compressor': { frecency: { score: 6, updatedAt: now }, uses: 6, lastUsedAt: now },
      'fabfilter::proq4': { frecency: { score: 1, updatedAt: now }, uses: 1, lastUsedAt: now - 1 },
    } }
    const fams = buildFamilies({ entries: ENTRIES, meta, now }).families
    expect(fams.find((f) => f.familyKey === 'xleth::compressor')).toMatchObject({ tier: 'gold', goldRank: 1 })
    expect(fams.find((f) => f.familyKey === 'fabfilter::proq4').tier).toBe(null)
  })
})

describe('store selectors', () => {
  beforeEach(() => {
    globalThis.window = {
      xleth: {
        audio: { getPluginLibrary: async () => ({ entries: ENTRIES, failures: [{ path: 'x.dll', format: 'VST', reason: 'crash' }], quarantined: [] }) },
        pluginLibrary: {
          getLibraryMeta: async () => ({ version: 1, formatOrder: ['CLAP', 'VST3', 'VST'], families: {
            'fabfilter::proq4': { favorite: true, favoritedAt: 20 },
            'xleth::chorus': { favorite: true, favoritedAt: 10 },
            'soundtoys::decapitator': { hidden: true },
          } }),
          setFavorite: vi.fn(async (k, on) => ({ favorite: on, favoritedAt: on ? 30 : null })),
        },
      },
    }
  })
  afterEach(() => { delete globalThis.window })

  it('loads and exposes families / byCategory / favorites / hidden / instruments / duplicates / failures', async () => {
    const s = usePluginLibraryStore.getState()
    expect(await s.load()).toBe(true)
    const st = usePluginLibraryStore.getState()
    expect(st.status).toBe('ready')
    // instruments and hidden are excluded from every FX selector
    expect(st.families.some((f) => f.isInstrument || f.hidden)).toBe(false)
    expect(st.instruments.map((f) => f.familyKey)).toEqual(['kilohearts::phaseplant'])
    expect(st.hiddenFamilies.map((f) => f.familyKey)).toEqual(['soundtoys::decapitator'])
    expect(st.favorites.map((f) => f.familyKey)).toEqual(['xleth::chorus', 'fabfilter::proq4'])
    expect(st.duplicates.map((f) => f.familyKey).sort()).toEqual(['kilohearts::carveeq', 'kilohearts::disperser'])
    expect(st.failures).toHaveLength(1)
    // byCategory: alphabetical, stock and third-party together
    const eq = st.byCategory('eq-filter').map((f) => f.displayName)
    expect(eq).toEqual(['Carve EQ', 'Disperser', 'Pro-Q 4', 'Xleth EQ', 'Xleth Filter'])
    expect(st.search('search-miss-zzz')).toEqual([])
  })

  it('byCategory never reorders by usage', async () => {
    window.xleth.pluginLibrary.getLibraryMeta = async () => ({ families: {
      'xleth::xlethfilter': { frecency: { score: 50, updatedAt: Date.now() }, uses: 50, lastUsedAt: Date.now() },
    } })
    await usePluginLibraryStore.getState().load()
    const names = usePluginLibraryStore.getState().byCategory('eq-filter').map((f) => f.displayName)
    expect(names).toEqual(['Carve EQ', 'Disperser', 'Pro-Q 4', 'Xleth EQ', 'Xleth Filter'])
  })

  it('setFavorite merges the record main returns', async () => {
    await usePluginLibraryStore.getState().load()
    await usePluginLibraryStore.getState().setFavorite('kilohearts::carveeq', true)
    expect(window.xleth.pluginLibrary.setFavorite).toHaveBeenCalledWith('kilohearts::carveeq', true)
    expect(usePluginLibraryStore.getState().favorites.map((f) => f.familyKey)).toContain('kilohearts::carveeq')
  })

  it('familyKeyForPluginId accepts stock ids, legacyIds and stableIds', async () => {
    await usePluginLibraryStore.getState().load()
    const s = usePluginLibraryStore.getState()
    const carve = s.getFamily('kilohearts::carveeq')
    expect(s.familyKeyForPluginId('compressor')).toBe('xleth::compressor')
    expect(s.familyKeyForPluginId(carve.active.legacyId)).toBe('kilohearts::carveeq')
    expect(s.familyKeyForPluginId(carve.active.stableId)).toBe('kilohearts::carveeq')
    expect(s.familyKeyForPluginId('VST3-Nope-1-2')).toBe(null)
  })
})

describe('search', () => {
  const { families } = buildFamilies({ entries: ENTRIES })
  const index = buildSearchIndex(families.filter((f) => !f.isInstrument))

  it('a prefix / word-start match beats a scattered match', () => {
    const names = searchFamilies(index, 'dis').map((f) => f.displayName)
    // "Disperser" / "Distortion" start with it; "Decapitator" only has d…i…s scattered? (no s after i) — excluded
    expect(names.slice(0, 2).sort()).toEqual(['Disperser', 'Distortion'])
    const verb = searchFamilies(index, 'verb').map((f) => f.displayName)
    expect(verb[0]).toBe('Reverb') // word-start in "reverb reverb" category text beats the in-word "…Verb"
  })

  it('matches vendor, category label and format', () => {
    expect(searchFamilies(index, 'fabfilter').map((f) => f.familyKey)).toEqual(['fabfilter::proq4'])
    // every VST/VST3 family has "vst" as a word start, so they all outrank the
    // stock effects whose haystack only matches it as a scattered subsequence
    const thirdParty = index.filter((r) => !r.family.isStock).length
    const vst = searchFamilies(index, 'vst')
    expect(vst.slice(0, thirdParty).every((f) => !f.isStock)).toBe(true)
    expect(searchFamilies(index, 'eq filter').length).toBeGreaterThan(2)
  })

  it('favorites/frecency only break ties (bonus ≤ 10% of the text score)', () => {
    const now = Date.now()
    const meta = { families: { 'kilohearts::carveeq': { favorite: true, favoritedAt: 1, frecency: { score: 1000, updatedAt: now } } } }
    const fams = buildFamilies({ entries: ENTRIES, meta, now }).families
    const idx = buildSearchIndex(fams)
    // "c" is a word-start for Carve EQ, Chorus, Compressor... Carve EQ is boosted to the top of those ties.
    expect(searchFamilies(idx, 'c')[0].familyKey).toBe('kilohearts::carveeq')
    // but a strong text match is never overtaken: "pro-q" → Pro-Q 4 first.
    expect(searchFamilies(idx, 'pro-q')[0].familyKey).toBe('fabfilter::proq4')
    expect(SEARCH_BONUS_CAP).toBe(0.1)
  })

  it('takes under 5 ms for 1,000 families', () => {
    const vendors = ['Kilohearts', 'FabFilter', 'Valhalla DSP', 'SoundToys', 'iZotope', 'Eventide', 'Waves', 'Arturia']
    const words = ['Pro', 'Carve', 'Vintage', 'Verb', 'Delay', 'Echo', 'Comp', 'Q', 'Saturn', 'Shaper', 'Room', 'Plate', 'Gate', 'Imager']
    const many = Array.from({ length: 1000 }, (_, i) => entry({
      name: `${words[i % words.length]} ${words[(i * 7) % words.length]} ${i}`,
      vendor: vendors[i % vendors.length],
      rawCategory: ['Fx|EQ', 'Fx|Reverb', 'Fx|Delay', 'Fx|Dynamics', 'Effect'][i % 5],
      format: i % 2 ? 'VST3' : 'VST',
    }))
    const fams = buildFamilies({ entries: many }).families
    const idx = buildSearchIndex(fams)
    expect(idx.length).toBeGreaterThanOrEqual(1000)
    const queries = ['verb', 'pro q', 'kh', 'vntg', 'delay echo', 'zzz', 'fab sat', 'r']
    for (const q of queries) searchFamilies(idx, q) // warm-up
    const times = []
    for (let r = 0; r < 20; r++) {
      for (const q of queries) {
        const t0 = performance.now()
        searchFamilies(idx, q)
        times.push(performance.now() - t0)
      }
    }
    times.sort((a, b) => a - b)
    const median = times[Math.floor(times.length / 2)]
    const p90 = times[Math.floor(times.length * 0.9)]
    console.info(`[PluginLib] search benchmark: ${idx.length} families, median ${median.toFixed(3)} ms, p90 ${p90.toFixed(3)} ms`)
    expect(median).toBeLessThan(5)
    expect(p90).toBeLessThan(5)
  })
})

describe('legacy vstStore shape', () => {
  it('maps entries to the legacy plugin-list payload', () => {
    expect(toLegacyPluginList([ENTRIES[0]])).toEqual([{
      id: ENTRIES[0].legacyId, name: 'Carve EQ', vendor: 'Kilohearts', category: 'Fx|EQ', format: 'VST3',
      filePath: 'C:\\Carve EQ', numInputs: 2, numOutputs: 2, hasEditor: true,
    }])
  })
})
