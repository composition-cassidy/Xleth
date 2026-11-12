/**
 * @vitest-environment jsdom
 *
 * PluginBrowser (P5). The REAL component against the REAL pluginLibraryStore,
 * loaded from a stubbed audio_getPluginLibrary + plugin-library meta, with real
 * DOM events: search-first entry, Enter inserts the top result, star vs gold,
 * the rail order and the context-menu mutations.
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import PluginBrowser from '../PluginBrowser.jsx'
import usePluginLibraryStore from '../../../stores/pluginLibraryStore.js'
import {
  buildRail,
  categoryGroups,
  defaultRailSelection,
  formatChip,
  formatLabel,
  matchRanges,
  matchSegments,
  placePopover,
  windowRange,
} from '../pluginBrowserModel.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const entry = (over) => ({
  stableId: `${over.format}:${over.name}`,
  legacyId: `${over.format}-${over.name}-1-2`,
  format: 'VST3',
  version: '1.0',
  rawCategory: 'Fx',
  isInstrument: false,
  numInputs: 2,
  numOutputs: 2,
  fileOrIdentifier: `C:\\VST3\\${over.name}.vst3`,
  fileTime: 1,
  vendor: 'FabFilter',
  ...over,
})

const ENTRIES = [
  entry({ name: 'Pro-Q 3', rawCategory: 'Fx|EQ' }),
  entry({ name: 'Pro-Q 3', format: 'VST', rawCategory: 'Effect', fileOrIdentifier: 'C:\\VST\\Pro-Q 3.dll' }),
  entry({ name: 'Pro-C 2', rawCategory: 'Fx|Dynamics' }),
  entry({ name: 'Timeless 3', rawCategory: 'Fx|Delay' }),
  entry({ name: 'MysteryBox', vendor: 'Oddity', rawCategory: 'Fx' }),
  entry({ name: 'Keyscape', vendor: 'Spectrasonics', rawCategory: 'Instrument', isInstrument: true }),
]

const NOW = Date.now()
function meta(families = {}) {
  return { version: 1, formatOrder: ['CLAP', 'VST3', 'VST'], families }
}

let container
let root
let api

async function loadLibrary(families = {}) {
  api = {
    getLibraryMeta: vi.fn(async () => meta(families)),
    setFavorite: vi.fn(async (key, on) => ({ ...(families[key] ?? {}), favorite: on, favoritedAt: on ? NOW : null })),
    setHidden: vi.fn(async (key, on) => ({ ...(families[key] ?? {}), hidden: on })),
    setCategoryOverride: vi.fn(async (key, c) => ({ ...(families[key] ?? {}), categoryOverride: c })),
    setPreferredFormat: vi.fn(async (key, f) => ({ ...(families[key] ?? {}), preferredFormat: f })),
    recordKeptUse: vi.fn(),
  }
  window.xleth = {
    audio: { getPluginLibrary: vi.fn(async () => ({ entries: ENTRIES, failures: [{ format: 'VST', path: 'x', reason: 'crash' }], quarantined: [] })) },
    pluginLibrary: api,
    shell: { showItemInFolder: vi.fn() },
  }
  usePluginLibraryStore.setState({ status: 'idle' })
  await usePluginLibraryStore.getState().load()
}

async function mount(props = {}) {
  const onPick = vi.fn()
  const onClose = vi.fn()
  await act(async () => {
    root.render(<PluginBrowser anchor={{ left: 10, top: 10, right: 30, bottom: 30 }} onPick={onPick} onClose={onClose} {...props} />)
  })
  return { onPick, onClose, el: document.querySelector('[data-testid="plugin-browser"]') }
}

const input = () => document.querySelector('[data-testid="plugin-browser"] input')
const options = () => [...document.querySelectorAll('#plugin-browser-list [role="option"]')]
const railRows = () => [...document.querySelectorAll('[aria-label="Plugin lists"] [role="option"]')]

async function type(text) {
  const el = input()
  const setter = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set
  await act(async () => {
    setter.call(el, text)
    el.dispatchEvent(new Event('input', { bubbles: true }))
  })
}

async function key(k, target = document.activeElement, init = {}) {
  await act(async () => {
    target.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...init }))
  })
}

beforeEach(() => {
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})

afterEach(async () => {
  await act(async () => root.unmount())
  container.remove()
  document.body.innerHTML = ''
  delete window.xleth
})

describe('pluginBrowserModel', () => {
  it('labels JUCE "VST" as VST2', () => {
    expect(formatLabel('VST')).toBe('VST2')
    expect(formatLabel('VST3')).toBe('VST3')
    expect(formatLabel('CLAP')).toBe('CLAP')
  })

  it('shows a format chip only for a multi-variant family or a non-default pick', () => {
    const a = { format: 'VST3' }
    const b = { format: 'VST' }
    expect(formatChip({ isStock: false, variants: [a, b], active: a })).toBe('VST3')
    expect(formatChip({ isStock: false, variants: [a], active: a })).toBeNull()
    expect(formatChip({ isStock: false, variants: [a, b], active: b })).toBe('VST2')
    expect(formatChip({ isStock: true, variants: [], active: null })).toBeNull()
  })

  it('lists categories alphabetically (Unsorted last) and never by usage', () => {
    const fam = (categoryId, score) => ({ categoryId, score })
    const cats = categoryGroups([fam('reverb', 9), fam('delay', 0), fam('dynamics', 5), fam('unsorted', 99), fam('analysis', 0)])
    expect(cats.map((c) => c.id)).toEqual(['analysis', 'delay', 'dynamics', 'reverb', 'unsorted'])
  })

  it('builds the rail in the brief order and keeps an empty Favorites with its hint', () => {
    const families = [{ categoryId: 'delay', vendor: 'B', isStock: false }, { categoryId: 'eq-filter', vendor: 'a', isStock: false }]
    const rail = buildRail({ families, favorites: [], frequent: [], recent: [], vendorsOpen: true })
    expect(rail.map((r) => r.kind === 'item' || r.kind === 'group' ? r.label : r.kind)).toEqual([
      'Favorites', 'hint', 'divider', 'Delay', 'EQ & Filter', 'divider', 'Vendors', 'a', 'B', 'All',
    ])
    expect(rail[1].label).toBe('Star a plugin to pin it here')
  })

  it('opens on Favorites, else Frequent, else the first category', () => {
    const families = [{ categoryId: 'reverb' }, { categoryId: 'delay' }]
    expect(defaultRailSelection({ families, favorites: [1], frequent: [1] })).toBe('favorites')
    expect(defaultRailSelection({ families, favorites: [], frequent: [1] })).toBe('frequent')
    expect(defaultRailSelection({ families, favorites: [], frequent: [] })).toBe('cat:delay')
  })

  it('emphasises matched characters (word start, then scattered)', () => {
    expect(matchRanges('Pro-Q 3', 'pro q')).toEqual([[0, 3], [4, 5]])
    expect(matchSegments('Pro-C 2', 'pc').filter((s) => s.hit).map((s) => s.text)).toEqual(['P', 'C'])
  })

  it('windows only past 300 rows', () => {
    expect(windowRange(300, 0, 400)).toEqual({ start: 0, end: 300 })
    const w = windowRange(1000, 28 * 500, 400)
    expect(w.start).toBeGreaterThan(400)
    expect(w.end - w.start).toBeLessThan(40)
  })

  it('places the popover under its anchor, clamped to the viewport', () => {
    expect(placePopover({ left: 100, top: 50, right: 120, bottom: 70 }, { w: 640, h: 460 }, { w: 1920, h: 1080 }))
      .toEqual({ left: 100, top: 74, width: 640, height: 460 })
    const up = placePopover({ left: 1800, top: 900, right: 1820, bottom: 920 }, { w: 640, h: 460 }, { w: 1920, h: 1080 })
    expect(up.left).toBe(1920 - 4 - 640)
    expect(up.top).toBe(900 - 4 - 460)
    expect(placePopover(null, { w: 640, h: 460 }, { w: 500, h: 300 })).toMatchObject({ width: 492, height: 292 })
  })
})

describe('PluginBrowser', () => {
  it('focuses the field on open; "pro q" + Enter inserts Pro-Q 3 (active VST3 variant) and closes', async () => {
    await loadLibrary()
    const { onPick, onClose } = await mount()
    expect(document.activeElement).toBe(input())
    await type('pro q')
    expect(options()[0].textContent).toContain('Pro-Q 3')
    await key('Enter', input())
    expect(onPick).toHaveBeenCalledTimes(1)
    const [family, variant] = onPick.mock.calls[0]
    expect(family.familyKey).toBe('fabfilter::proq3')
    expect(variant.format).toBe('VST3')
    expect(onClose).toHaveBeenCalled()
  })

  it('searches every family whatever the rail shows, including unsorted ones', async () => {
    await loadLibrary()
    await mount()
    await type('mystery')
    expect(options().map((o) => o.textContent)).toEqual([expect.stringContaining('MysteryBox')])
  })

  it('shows the chip on a two-format family, none on a single-format one, and stock as XLETH', async () => {
    await loadLibrary()
    await mount()
    await type('pro')
    const q = options().find((o) => o.textContent.includes('Pro-Q 3'))
    const c = options().find((o) => o.textContent.includes('Pro-C 2'))
    expect(q.textContent).toContain('VST3')
    expect(c.textContent).not.toContain('VST3')
    await type('compressor')
    expect(options()[0].textContent).toContain('XLETH')
  })

  it('never lists instruments', async () => {
    await loadLibrary()
    await mount()
    await type('keyscape')
    expect(options()).toHaveLength(0)
    expect(document.body.textContent).toContain('No match for “keyscape”')
  })

  it('star toggles a favourite without inserting; the star is the accent mark, never gold', async () => {
    await loadLibrary()
    const { onPick } = await mount()
    await type('pro-c')
    const star = options()[0].querySelector('button[aria-pressed]')
    await act(async () => { star.click() })
    expect(api.setFavorite).toHaveBeenCalledWith('fabfilter::proc2', true)
    expect(onPick).not.toHaveBeenCalled()
    expect(options()[0].querySelector('button[aria-pressed]').getAttribute('aria-pressed')).toBe('true')
    expect(options()[0].hasAttribute('data-gold')).toBe(false)
  })

  it('marks gold rows (edge, diamond, wash on 1-3, shine hook) and does not reorder a category', async () => {
    await loadLibrary({
      'fabfilter::proq3': { frecency: { score: 5, updatedAt: NOW }, uses: 5, lastUsedAt: NOW },
      'fabfilter::proc2': { frecency: { score: 4, updatedAt: NOW }, uses: 4, lastUsedAt: NOW - 1 },
      'fabfilter::timeless3': { frecency: { score: 3, updatedAt: NOW }, uses: 3, lastUsedAt: NOW - 2 },
    })
    await mount()
    // Frequent is the default (no favourites) and is score order.
    expect(railRows().find((r) => r.getAttribute('aria-selected') === 'true').textContent).toContain('Frequent')
    expect(options().map((o) => o.textContent.match(/^(.*?)(◆|,)/)?.[1])).toEqual(['Pro-Q 3', 'Pro-C 2', 'Timeless 3'])
    for (const o of options()) {
      expect(o.hasAttribute('data-gold')).toBe(true)
      expect(o.hasAttribute('data-mo-shine')).toBe(true)
      expect(o.textContent).toContain('◆')
    }
    expect(options().map((o) => o.getAttribute('data-gold-rank'))).toEqual(['1', '2', '3'])

    // The Dynamics category stays alphabetical: gold marks, never moves.
    const dyn = railRows().find((r) => r.textContent.startsWith('Dynamics'))
    await act(async () => { dyn.click() })
    const names = options().map((o) => o.textContent.replace(/◆.*$|XLETH.*$|FabFilter.*$/, ''))
    expect(names).toEqual([...names].sort((a, b) => a.localeCompare(b, undefined, { sensitivity: 'base' })))
  })

  it('Tab moves between the field-driven list and the rail; arrows move the rail; Esc closes', async () => {
    await loadLibrary()
    const { onClose } = await mount()
    const rail = document.querySelector('[aria-label="Plugin lists"]')
    await key('Tab', input())
    expect(document.activeElement).toBe(rail)
    const before = railRows().find((r) => r.getAttribute('aria-selected') === 'true').textContent
    await key('ArrowDown', rail)
    const after = railRows().find((r) => r.getAttribute('aria-selected') === 'true').textContent
    expect(after).not.toBe(before)
    await key('Tab', rail)
    expect(document.activeElement).toBe(input())
    await key('Escape', input())
    expect(onClose).toHaveBeenCalled()
  })

  it('typing while the rail has focus goes to the field', async () => {
    await loadLibrary()
    await mount()
    const rail = document.querySelector('[aria-label="Plugin lists"]')
    await key('Tab', input())
    await key('p', rail)
    expect(document.activeElement).toBe(input())
  })

  it('right-click offers favourites, Move to category, Use format and Hide, and they write through the store', async () => {
    await loadLibrary()
    await mount()
    await type('pro-q')
    await act(async () => {
      options()[0].dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 50, clientY: 50 }))
    })
    const labels = [...document.querySelectorAll('[data-xleth-menu] [role^="menuitem"]')].map((m) => m.textContent.trim())
    expect(labels).toEqual(expect.arrayContaining(['Add to Favorites', 'Move to category', 'Use format', 'Hide', 'Show in Explorer']))
    const hide = [...document.querySelectorAll('[data-xleth-menu] [role^="menuitem"]')].find((m) => m.textContent.trim() === 'Hide')
    await act(async () => { hide.click() })
    expect(api.setHidden).toHaveBeenCalledWith('fabfilter::proq3', true)
  })

  it('footer reports load failures and lists the FX Graph modulators as rail actions', async () => {
    await loadLibrary()
    const onSelect = vi.fn()
    await mount({ actions: [{ key: 'lfo', label: 'LFO', onSelect }] })
    expect(document.body.textContent).toContain("1 plugin couldn't load")
    const lfo = railRows().find((r) => r.textContent === 'LFO')
    await act(async () => { lfo.click() })
    expect(onSelect).toHaveBeenCalled()
  })
})
