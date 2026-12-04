import { create } from 'zustand'
import { familyKey as computeFamilyKey, findVendorNearMisses, stockFamilyKey } from '../plugins/familyKey.js'
import { CATEGORIES, categorize, categoryLabel, isCategoryId } from '../plugins/pluginTaxonomy.js'
import { FRECENCY, currentScore, rankFrecency } from '../plugins/frecency.js'
import { createKeptUseTracker } from '../plugins/keptUseTracker.js'
import { EFFECT_CATEGORIES, STOCK_EFFECT_IDS, STOCK_EFFECT_VENDOR } from '../components/mixer/effectCatalog.js'

// ── Plugin library view model (P4, docs/PLUGIN_HOSTING_LOG.md) ───────────────
// Merges three sources into one list of FAMILIES (the same product across
// VST3 / VST2 / CLAP, plus every stock effect):
//   • engine entries    audio_getPluginLibrary() → { entries, failures, quarantined }
//   • stock effects     components/mixer/effectCatalog.js (family key xleth::<id>)
//   • user metadata     Electron main, %APPDATA%\Xleth\plugin-library.json
//                       (window.xleth.pluginLibrary — favorites, hidden,
//                       category override, preferred format, frecency)
//
// Family = { familyKey, displayName, vendor, isStock, stockId?, isInstrument,
//            categoryId, categorySource: 'declared'|'name-guess'|'none'|'override',
//            variants: PluginEntry[], active: PluginEntry|null, pluginId,
//            favorite, favoritedAt, hidden, tier: 'gold'|null, goldRank,
//            score, uses, lastUsedAt }
//
// Rules: instruments are excluded from every FX selector (third-party
// instrument hosting does not exist). Category lists are alphabetical and are
// never sorted by usage. P5: the PluginBrowser popover and the PluginManager
// (components/plugins/) read everything from here.

const LOG = '[PluginLib]'

// ── Pure model builders (exported for tests) ─────────────────────────────────

function byName(a, b) {
  return a.displayName.localeCompare(b.displayName, undefined, { sensitivity: 'base' })
    || a.vendor.localeCompare(b.vendor, undefined, { sensitivity: 'base' })
    || (a.familyKey < b.familyKey ? -1 : a.familyKey > b.familyKey ? 1 : 0)
}

function formatRank(formatOrder, format) {
  const i = formatOrder.indexOf(format)
  return i < 0 ? formatOrder.length : i
}

function metaFor(meta, key) {
  return meta?.families?.[key] ?? null
}

// Category for a third-party family: user override, else the first variant (in
// format order) that DECLARES a category, else a name guess on the active
// variant, else unsorted. A VST2 build with no category therefore inherits its
// VST3 sibling's declared one.
function familyCategory(variants, active, override) {
  if (override && isCategoryId(override)) return { categoryId: override, source: 'override' }
  for (const v of variants) {
    const c = categorize(v)
    if (c.source === 'declared') return c
  }
  return categorize(active ?? variants[0] ?? {})
}

export function buildFamilies({ entries = [], meta = null, now = Date.now() } = {}) {
  const formatOrder = Array.isArray(meta?.formatOrder) && meta.formatOrder.length
    ? meta.formatOrder : ['CLAP', 'VST3', 'VST']

  // Third-party: group by family key.
  const groups = new Map()
  for (const e of entries) {
    if (!e || typeof e.name !== 'string') continue
    const key = computeFamilyKey(e.vendor, e.name)
    let g = groups.get(key)
    if (!g) { g = []; groups.set(key, g) }
    g.push(e)
  }

  const families = []
  for (const [key, list] of groups) {
    const variants = [...list].sort((a, b) => formatRank(formatOrder, a.format) - formatRank(formatOrder, b.format))
    const m = metaFor(meta, key)
    const preferred = m?.preferredFormat ? variants.find((v) => v.format === m.preferredFormat) : null
    const active = preferred ?? variants[0] ?? null
    const cat = familyCategory(variants, active, m?.categoryOverride)
    families.push(withMeta({
      familyKey: key,
      displayName: active?.name ?? key,
      vendor: active?.vendor ?? '',
      isStock: false,
      stockId: null,
      isInstrument: active?.isInstrument === true,
      categoryId: cat.categoryId,
      categorySource: cat.source,
      variants,
      active,
      pluginId: active?.legacyId ?? null,
    }, m, now))
  }

  // Stock effects: families too, so they can be starred and turn gold.
  for (const category of EFFECT_CATEGORIES) {
    for (const effect of category.submenu) {
      const key = stockFamilyKey(effect.id)
      const m = metaFor(meta, key)
      const override = m?.categoryOverride && isCategoryId(m.categoryOverride) ? m.categoryOverride : null
      families.push(withMeta({
        familyKey: key,
        displayName: effect.label,
        vendor: STOCK_EFFECT_VENDOR,
        isStock: true,
        stockId: effect.id,
        isInstrument: false,
        categoryId: override ?? category.id,
        categorySource: override ? 'override' : 'declared',
        variants: [],
        active: null,
        pluginId: effect.id,
      }, m, now))
    }
  }

  // Tiers: ranked over what an FX browser can show (not hidden, not instruments).
  const rankable = families.filter((f) => !f.hidden && !f.isInstrument)
  const { tiers, frequent, recent } = rankFrecency(rankable)
  for (const f of families) {
    const t = tiers.get(f.familyKey)
    f.tier = t ? 'gold' : null
    f.goldRank = t ? t.goldRank : null
  }

  families.sort(byName)
  return { families, frequentKeys: frequent, recentKeys: recent }
}

function withMeta(base, m, now) {
  return {
    ...base,
    favorite: m?.favorite === true,
    favoritedAt: m?.favorite === true ? (m.favoritedAt ?? 0) : null,
    hidden: m?.hidden === true,
    tier: null,
    goldRank: null,
    score: currentScore(m?.frecency, now),
    uses: m?.uses ?? 0,
    lastUsedAt: m?.lastUsedAt ?? 0,
  }
}

// ── Search ───────────────────────────────────────────────────────────────────
// Fuzzy subsequence scoring over a precomputed lower-case haystack of
// displayName, vendor, category label and formats. Per query term, best of:
//   prefix of the haystack   > start of a word > substring > scattered subsequence
// Every term must match. Favorites and frecency only break ties: their bonus is
// capped at SEARCH_BONUS_CAP (10 %) of the text score, so a scattered match can
// never outrank a word-start match.

export const SEARCH_BONUS_CAP = 0.1

// `order` is the alphabetical position (byName), precomputed so a tie-sort over
// a thousand hits never calls localeCompare.
export function buildSearchIndex(families) {
  const sorted = [...families].sort(byName)
  const order = new Map(sorted.map((f, i) => [f, i]))
  return families.map((f) => {
    const formats = f.isStock ? ['xleth'] : [...new Set(f.variants.map((v) => String(v.format || '').toLowerCase()))]
    const hay = `${f.displayName} ${f.vendor} ${categoryLabel(f.categoryId)} ${formats.join(' ')}`.toLowerCase()
    return { family: f, hay, order: order.get(f) }
  })
}

function isWordStart(hay, i) {
  if (i === 0) return true
  const p = hay.charCodeAt(i - 1)
  // the character before is a separator: space - _ . ( / &
  return p === 32 || p === 45 || p === 95 || p === 46 || p === 40 || p === 47 || p === 38
}

function termScore(hay, term) {
  const n = term.length
  let i = hay.indexOf(term)
  if (i === 0) return 100 + 2 * n
  let substring = i >= 0
  while (i > 0) {
    if (isWordStart(hay, i)) return 80 + 2 * n
    i = hay.indexOf(term, i + 1)
  }
  if (substring) return 50 + n
  // Scattered subsequence: reward compactness and word-start hits.
  let pos = 0
  let first = -1
  let starts = 0
  for (let k = 0; k < n; k++) {
    const c = term[k]
    const at = hay.indexOf(c, pos)
    if (at < 0) return 0
    if (first < 0) first = at
    if (isWordStart(hay, at)) starts++
    pos = at + 1
  }
  const span = pos - first
  return 10 + 20 * (n / span) + 2 * starts
}

export function searchFamilies(index, query, limit = Infinity) {
  const terms = String(query ?? '').toLowerCase().trim().split(/\s+/).filter(Boolean)
  if (terms.length === 0) return []
  const out = []
  for (const row of index) {
    let text = 0
    for (const t of terms) {
      const s = termScore(row.hay, t)
      if (s === 0) { text = 0; break }
      text += s
    }
    if (text === 0) continue
    const f = row.family
    const usage = (f.favorite ? 0.5 : 0) + 0.5 * (f.score / (f.score + FRECENCY.goldMinScore))
    out.push({ family: f, score: text + SEARCH_BONUS_CAP * text * Math.min(1, usage), order: row.order })
  }
  out.sort((a, b) => (b.score - a.score) || (a.order - b.order))
  return (Number.isFinite(limit) ? out.slice(0, limit) : out).map((r) => r.family)
}

// ── Legacy shape for vstStore (name / vendor lookups by node pluginId) ────────
export function toLegacyPluginList(entries) {
  return (entries ?? []).map((e) => ({
    id: e.legacyId,
    name: e.name,
    vendor: e.vendor,
    category: e.rawCategory,
    format: e.format,
    filePath: e.fileOrIdentifier,
    numInputs: e.numInputs,
    numOutputs: e.numOutputs,
    hasEditor: true,
  }))
}

export function toLegacyFailureList(failures) {
  return (failures ?? []).map((f) => ({ filePath: f.path, ...f }))
}

// ── Store ────────────────────────────────────────────────────────────────────

function pluginLibraryApi() {
  return globalThis.window?.xleth?.pluginLibrary ?? null
}

function derive(state, now = Date.now()) {
  const { families, frequentKeys, recentKeys } = buildFamilies({ entries: state.entries, meta: state.meta, now })
  const byKey = new Map(families.map((f) => [f.familyKey, f]))
  const fx = families.filter((f) => !f.hidden && !f.isInstrument)
  const pick = (keys) => keys.map((k) => byKey.get(k)).filter(Boolean)
  return {
    allFamilies: families,
    familiesByKey: byKey,
    families: fx,
    favorites: fx.filter((f) => f.favorite).sort((a, b) => (a.favoritedAt - b.favoritedAt) || byName(a, b)),
    frequent: pick(frequentKeys),
    recent: pick(recentKeys),
    hiddenFamilies: families.filter((f) => f.hidden),
    instruments: families.filter((f) => f.isInstrument),
    duplicates: families.filter((f) => f.variants.length > 1),
    searchIndex: buildSearchIndex(fx),
  }
}

let loadPromise = null
let scanWatch = null
let tracker = null

const usePluginLibraryStore = create((set, get) => ({
  status: 'idle',          // 'idle' | 'loading' | 'ready' | 'error' | 'unavailable' (no RPC)
  error: null,
  entries: [],             // PluginEntry[] from the engine
  failures: [],            // persisted scan failures (P1/P2)
  quarantined: [],         // load-crash quarantine (P2)
  meta: null,              // plugin-library.json contents (main process)
  nearMisses: [],          // same normalised name, different vendors — never merged
  plugins: [],             // entries in the legacy plugin-list shape (vstStore reads this)
  ...derive({ entries: [], meta: null }),

  // Loads engine entries + library meta. Concurrent callers share one load.
  load: async () => {
    if (loadPromise) return loadPromise
    const audio = globalThis.window?.xleth?.audio
    if (typeof audio?.getPluginLibrary !== 'function') {
      // An old preload/addon, or a unit test that does not mock the library.
      // Not an error: the browser shows the stock effects only.
      set({ status: 'unavailable', error: null })
      return false
    }
    loadPromise = (async () => {
      set({ status: 'loading', error: null })
      try {
        const lib = await audio.getPluginLibrary()
        if (!lib || !Array.isArray(lib.entries)) throw new Error('audio.getPluginLibrary returned no entries')
        let meta = null
        try {
          meta = (await pluginLibraryApi()?.getLibraryMeta?.()) ?? null
        } catch (e) {
          console.error(`${LOG} getLibraryMeta failed`, e)
        }
        const nearMisses = findVendorNearMisses(lib.entries)
        for (const m of nearMisses) {
          console.warn(`${LOG} vendor near-miss: "${m.name}" under ${m.vendors.map((v) => JSON.stringify(v)).join(' / ')} - kept as ${m.keys.length} families`)
        }
        const next = {
          status: 'ready',
          entries: lib.entries,
          failures: Array.isArray(lib.failures) ? lib.failures : [],
          quarantined: Array.isArray(lib.quarantined) ? lib.quarantined : [],
          meta,
          nearMisses,
          plugins: toLegacyPluginList(lib.entries),
        }
        set({ ...next, ...derive({ ...get(), ...next }) })
        return true
      } catch (e) {
        console.error(`${LOG} load failed`, e)
        set({ status: 'error', error: String(e?.message ?? e) })
        return false
      } finally {
        loadPromise = null
      }
    })()
    return loadPromise
  },

  // Load once if nothing has been loaded (the browser and the chain views call
  // this on mount; a scan's completion calls load() itself).
  ensureLoaded: () => {
    const st = get().status
    if (st === 'ready' || st === 'loading' || st === 'unavailable') return loadPromise ?? Promise.resolve(st === 'ready')
    return get().load()
  },

  // Polls until the running scan ends, then reloads, whichever panel is open
  // (issue #26: closing the Plugin Manager mid-scan left the list stale).
  watchScan: () => {
    if (scanWatch) return scanWatch
    scanWatch = (async () => {
      try {
        for (;;) {
          await new Promise((r) => setTimeout(r, 500))
          const p = await globalThis.window?.xleth?.audio?.getScanProgress?.()
          if (!p?.scanning) break
        }
      } catch (e) {
        console.warn(`${LOG} scan watch failed`, e)
      } finally {
        scanWatch = null
      }
      return get().load()
    })()
    return scanWatch
  },

  // Re-derive (e.g. so "now" moves the decay forward).
  refresh: () => set((s) => derive(s)),

  byCategory: (categoryId) => get().families.filter((f) => f.categoryId === categoryId),
  search: (query, limit) => searchFamilies(get().searchIndex, query, limit),
  getFamily: (familyKey) => get().familiesByKey.get(familyKey) ?? null,

  // pluginId (stock id, legacyId or stableId) → family key, or null if unknown.
  familyKeyForPluginId: (pluginId) => {
    if (typeof pluginId !== 'string' || pluginId.length === 0) return null
    if (STOCK_EFFECT_IDS.has(pluginId)) return stockFamilyKey(pluginId)
    const e = get().entries.find((x) => x.legacyId === pluginId || x.stableId === pluginId)
    return e ? computeFamilyKey(e.vendor, e.name) : null
  },
  resolveFamilyKey: async (pluginId) => {
    const known = get().familyKeyForPluginId(pluginId)
    if (known) return known
    await get().load()
    return get().familyKeyForPluginId(pluginId)
  },

  // ── Mutations (Electron main is the writer; the returned record is merged) ──
  _applyFamilyRecord: (familyKey, record) => {
    if (!record || typeof record !== 'object') return
    set((s) => {
      const meta = s.meta ?? { version: 1, formatOrder: ['CLAP', 'VST3', 'VST'], families: {} }
      const nextMeta = { ...meta, families: { ...meta.families, [familyKey]: record } }
      return { meta: nextMeta, ...derive({ ...s, meta: nextMeta }) }
    })
  },
  _mutate: async (method, familyKey, value) => {
    const api = pluginLibraryApi()
    if (typeof api?.[method] !== 'function') {
      console.error(`${LOG} pluginLibrary.${method} is unavailable`)
      return null
    }
    try {
      const record = await api[method](familyKey, value)
      get()._applyFamilyRecord(familyKey, record)
      return record
    } catch (e) {
      console.error(`${LOG} ${method}(${familyKey}) failed`, e)
      return null
    }
  },
  setFavorite: (familyKey, on) => get()._mutate('setFavorite', familyKey, on === true),
  setHidden: (familyKey, on) => get()._mutate('setHidden', familyKey, on === true),
  setCategoryOverride: (familyKey, categoryId) => get()._mutate('setCategoryOverride', familyKey, categoryId ?? null),
  setPreferredFormat: (familyKey, format) => get()._mutate('setPreferredFormat', familyKey, format ?? null),
  recordKeptUse: (familyKey, ts) => get()._mutate('recordKeptUse', familyKey, ts),

  // Debug summary for devtools / smoke tests.
  report: () => {
    const s = get()
    const histogram = Object.fromEntries(CATEGORIES.map((c) => [c.id, 0]))
    const thirdParty = s.allFamilies.filter((f) => !f.isStock)
    for (const f of s.families) histogram[f.categoryId] = (histogram[f.categoryId] ?? 0) + 1
    return {
      status: s.status,
      entries: s.entries.length,
      families: s.allFamilies.length,
      thirdPartyFamilies: thirdParty.length,
      stockFamilies: s.allFamilies.length - thirdParty.length,
      fxFamilies: s.families.length,
      instruments: s.instruments.length,
      hidden: s.hiddenFamilies.length,
      duplicates: s.duplicates.map((f) => ({ familyKey: f.familyKey, formats: f.variants.map((v) => v.format), active: f.active?.format ?? null })),
      categoryHistogram: histogram,
      unsorted: s.families.filter((f) => f.categoryId === 'unsorted').length,
      nameGuess: s.families.filter((f) => f.categorySource === 'name-guess').length,
      nearMisses: s.nearMisses,
      gold: s.allFamilies.filter((f) => f.tier === 'gold').map((f) => ({ familyKey: f.familyKey, score: f.score, goldRank: f.goldRank })),
      failures: s.failures.length,
      quarantined: s.quarantined.length,
      pendingInserts: tracker ? tracker.pendingKeys() : [],
    }
  },
}))

// ── Kept-use tracking (frecency) ─────────────────────────────────────────────
// Called ONLY by effectChainStore's two user-insert paths. See keptUseTracker.js.

function getTracker() {
  if (!tracker) {
    tracker = createKeptUseTracker({
      keptAfterMs: FRECENCY.keptAfterMs,
      record: (familyKey, t) => usePluginLibraryStore.getState().recordKeptUse(familyKey, t),
      log: (m) => console.info(m),
    })
  }
  return tracker
}

// { pluginId, nodeKey, exists } → true when tracking started. A no-op where
// the main-process library is unavailable (unit tests, old preload).
export function trackKeptInsert({ pluginId, nodeKey, exists }) {
  if (typeof pluginLibraryApi()?.recordKeptUse !== 'function') return false
  return getTracker().track({
    familyKey: () => usePluginLibraryStore.getState().resolveFamilyKey(pluginId),
    nodeKey,
    exists,
    label: pluginId,
  })
}

// Project save: inserts still present count now (once).
export async function flushKeptInsertsForSave() {
  if (!tracker) return 0
  try {
    return await tracker.flushForSave()
  } catch (e) {
    console.error(`${LOG} flush for save failed`, e)
    return 0
  }
}

export function cancelKeptInserts(reason) {
  return tracker ? tracker.cancelAll(reason) : 0
}

// A project load replaces every node: pending inserts belong to the old project.
globalThis.window?.xleth?.onProjectLoaded?.(() => {
  cancelKeptInserts('project-load')
})

// Devtools handle (no UI reads it): window.__xlethPluginLibrary.getState().report()
if (globalThis.window) globalThis.window.__xlethPluginLibrary = usePluginLibraryStore

export default usePluginLibraryStore
