// Pure view model for the PluginBrowser popover (P5, docs/PLUGIN_HOSTING_LOG.md).
// Everything here is a function of pluginLibraryStore state: no IPC, no DOM, so
// filtering and the rail are unit-testable and nothing talks to the engine while
// the user scrolls or types.
//
// Ordering rules (the brief): Categories and Vendors are alphabetical and are
// never reordered by usage. Frequent is score order, Recent is time order,
// Favorites is favoritedAt order (the store already sorts those three).

import { CATEGORIES, categoryLabel } from '../../plugins/pluginTaxonomy.js'

export const RAIL_FAVORITES = 'favorites'
export const RAIL_FREQUENT = 'frequent'
export const RAIL_RECENT = 'recent'
export const RAIL_VENDORS = 'vendors'
export const RAIL_ALL = 'all'
export const RAIL_ACTION_PREFIX = 'action:'

export const catRailId = (categoryId) => `cat:${categoryId}`
export const vendorRailId = (vendor) => `vendor:${vendorKey(vendor)}`

// Vendors group case-insensitively ("FabFilter" / "Fabfilter" are one row).
export function vendorKey(vendor) {
  return String(vendor ?? '').trim().toLowerCase()
}

const byLabel = (a, b) => a.label.localeCompare(b.label, undefined, { sensitivity: 'base' })

// JUCE calls VST2 "VST". The browser never shows the bare word.
export function formatLabel(format) {
  if (format === 'VST') return 'VST2'
  return String(format ?? '')
}

// The format chip shows only when it tells the user something: the family has
// more than one variant (so which one is active matters), or the user picked a
// format that is not the default (the first in formatOrder).
export function formatChip(family) {
  if (!family || family.isStock || !family.active) return null
  const variants = family.variants ?? []
  const nonDefault = variants.length > 0 && family.active !== variants[0]
  if (variants.length > 1 || nonDefault) return formatLabel(family.active.format)
  return null
}

export function vendorLabel(family) {
  return family?.isStock ? 'XLETH' : (family?.vendor || '')
}

// → [{ key, label, count }] alphabetical by label.
export function vendorGroups(families) {
  const map = new Map()
  for (const f of families) {
    const label = vendorLabel(f)
    if (!label) continue
    const key = vendorKey(label)
    const g = map.get(key)
    if (g) g.count++
    else map.set(key, { key, label, count: 1 })
  }
  return [...map.values()].sort(byLabel)
}

// → [{ id, label, count }] for categories with at least one family,
// alphabetical; Unsorted (not a category, the leftovers) goes last.
export function categoryGroups(families) {
  const counts = new Map()
  for (const f of families) counts.set(f.categoryId, (counts.get(f.categoryId) ?? 0) + 1)
  const out = CATEGORIES
    .filter((c) => c.id !== 'unsorted' && (counts.get(c.id) ?? 0) > 0)
    .map((c) => ({ id: c.id, label: c.label, count: counts.get(c.id) }))
    .sort(byLabel)
  const unsorted = counts.get('unsorted') ?? 0
  if (unsorted > 0) out.push({ id: 'unsorted', label: categoryLabel('unsorted'), count: unsorted })
  return out
}

// The rail, in order. Kinds: 'item' (selectable), 'divider', 'group' (the
// collapsible Vendors header), 'hint' (Favorites' empty line), 'heading',
// 'action' (an FX Graph modulator: not an effect, never searched). Empty
// sections are hidden, except Favorites. Actions go FIRST: below eleven
// categories they would sit under the fold of a 460px popover.
export function buildRail({ families = [], favorites = [], frequent = [], recent = [], vendorsOpen = false, actions = [] } = {}) {
  const rail = []
  if (actions.length > 0) {
    rail.push({ kind: 'heading', id: 'heading:actions', label: 'Modulators' })
    for (const a of actions) {
      rail.push({ kind: 'action', id: `${RAIL_ACTION_PREFIX}${a.key}`, label: a.label, disabled: a.disabled === true, action: a })
    }
    rail.push({ kind: 'divider', id: 'div:actions' })
  }
  rail.push({ kind: 'item', id: RAIL_FAVORITES, label: 'Favorites', count: favorites.length, star: true })
  if (favorites.length === 0) rail.push({ kind: 'hint', id: 'hint:favorites', label: 'Star a plugin to pin it here' })
  if (frequent.length > 0) rail.push({ kind: 'item', id: RAIL_FREQUENT, label: 'Frequent', count: null })
  if (recent.length > 0) rail.push({ kind: 'item', id: RAIL_RECENT, label: 'Recent', count: null })
  const cats = categoryGroups(families)
  if (cats.length > 0) {
    rail.push({ kind: 'divider', id: 'div:cats' })
    for (const c of cats) rail.push({ kind: 'item', id: catRailId(c.id), label: c.label, count: c.count, categoryId: c.id })
  }
  rail.push({ kind: 'divider', id: 'div:vendors' })
  const vendors = vendorGroups(families)
  if (vendors.length > 0) {
    rail.push({ kind: 'group', id: RAIL_VENDORS, label: 'Vendors', count: vendors.length, open: vendorsOpen })
    if (vendorsOpen) {
      for (const v of vendors) rail.push({ kind: 'item', id: `vendor:${v.key}`, label: v.label, count: v.count, vendorKey: v.key, nested: true })
    }
  }
  rail.push({ kind: 'item', id: RAIL_ALL, label: 'All', count: families.length })
  return rail
}

// Rail rows that take the keyboard selection (items, the Vendors group, actions).
export function navigableRail(rail) {
  return rail.filter((r) => r.kind === 'item' || r.kind === 'group' || (r.kind === 'action' && !r.disabled))
}

// Favorites if any, else Frequent if any, else the first category, else All.
export function defaultRailSelection({ families = [], favorites = [], frequent = [] } = {}) {
  if (favorites.length > 0) return RAIL_FAVORITES
  if (frequent.length > 0) return RAIL_FREQUENT
  const cats = categoryGroups(families)
  return cats.length > 0 ? catRailId(cats[0].id) : RAIL_ALL
}

// The rows of one rail selection. Category / vendor / All lists come from
// `families`, which the store keeps alphabetical.
export function listForRail(railId, { families = [], favorites = [], frequent = [], recent = [] } = {}) {
  if (railId === RAIL_FAVORITES) return favorites
  if (railId === RAIL_FREQUENT) return frequent
  if (railId === RAIL_RECENT) return recent
  if (railId === RAIL_ALL) return families
  if (typeof railId === 'string' && railId.startsWith('cat:')) {
    const id = railId.slice(4)
    return families.filter((f) => f.categoryId === id)
  }
  if (typeof railId === 'string' && railId.startsWith('vendor:')) {
    const key = railId.slice(7)
    return families.filter((f) => vendorKey(vendorLabel(f)) === key)
  }
  return []
}

// A rail id that no longer exists (its last member was hidden) falls back to the default.
export function railExists(rail, railId) {
  if (railId === RAIL_FAVORITES || railId === RAIL_ALL) return true
  if (typeof railId === 'string' && railId.startsWith('vendor:')) return true
  return rail.some((r) => r.id === railId)
}

// Match emphasis: [start, end) ranges of `name` that the query's terms hit,
// merged and sorted. Same precedence as the store's scorer (prefix / word start
// / substring, else a scattered subsequence); used for font weight only.
export function matchRanges(name, query) {
  const text = String(name ?? '')
  const lower = text.toLowerCase()
  const terms = String(query ?? '').toLowerCase().trim().split(/\s+/).filter(Boolean)
  const hits = []
  for (const term of terms) {
    let at = -1
    let i = lower.indexOf(term)
    while (i >= 0) {
      if (i === 0 || !/[\p{L}\p{N}]/u.test(lower[i - 1])) { at = i; break }
      if (at < 0) at = i
      i = lower.indexOf(term, i + 1)
    }
    if (at >= 0) { hits.push([at, at + term.length]); continue }
    // Scattered: each character in order; only if every one is in the name.
    const pos = []
    let from = 0
    for (const ch of term) {
      const k = lower.indexOf(ch, from)
      if (k < 0) { pos.length = 0; break }
      pos.push(k)
      from = k + 1
    }
    for (const k of pos) hits.push([k, k + 1])
  }
  if (hits.length === 0) return []
  hits.sort((a, b) => a[0] - b[0])
  const merged = [hits[0].slice()]
  for (const [s, e] of hits.slice(1)) {
    const last = merged[merged.length - 1]
    if (s <= last[1]) last[1] = Math.max(last[1], e)
    else merged.push([s, e])
  }
  return merged
}

// → [{ text, hit }] segments of `name` for rendering.
export function matchSegments(name, query) {
  const text = String(name ?? '')
  const ranges = matchRanges(text, query)
  if (ranges.length === 0) return [{ text, hit: false }]
  const out = []
  let pos = 0
  for (const [s, e] of ranges) {
    if (s > pos) out.push({ text: text.slice(pos, s), hit: false })
    out.push({ text: text.slice(s, e), hit: true })
    pos = e
  }
  if (pos < text.length) out.push({ text: text.slice(pos), hit: false })
  return out
}

// Fixed-row windowing: which rows to render for a scroll position. Only used
// past WINDOW_THRESHOLD rows; below that every row is in the DOM.
export const ROW_HEIGHT = 28
export const WINDOW_THRESHOLD = 300
export const WINDOW_OVERSCAN = 8

export function windowRange(count, scrollTop, viewportHeight, rowHeight = ROW_HEIGHT, overscan = WINDOW_OVERSCAN) {
  if (count <= WINDOW_THRESHOLD) return { start: 0, end: count }
  const first = Math.floor(Math.max(0, scrollTop) / rowHeight)
  const visible = Math.ceil(Math.max(0, viewportHeight) / rowHeight) + 1
  const start = Math.max(0, first - overscan)
  const end = Math.min(count, first + visible + overscan)
  return { start, end }
}

// Clamp a popover of size (w, h) next to an anchor rect inside the viewport:
// below the anchor if it fits, else above, else pinned to the viewport edge.
export function placePopover(anchor, size, viewport, margin = 4) {
  const w = Math.min(size.w, viewport.w - margin * 2)
  const h = Math.min(size.h, viewport.h - margin * 2)
  const a = anchor ?? { left: viewport.w / 2, top: viewport.h / 2, right: viewport.w / 2, bottom: viewport.h / 2 }
  let top = a.bottom + margin
  if (top + h > viewport.h - margin) {
    const above = a.top - margin - h
    top = above >= margin ? above : Math.max(margin, viewport.h - margin - h)
  }
  const left = Math.max(margin, Math.min(a.left, viewport.w - margin - w))
  return { left, top, width: w, height: h }
}
