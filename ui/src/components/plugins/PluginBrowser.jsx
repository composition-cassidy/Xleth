import { visibleViewport } from '../../ui-kit/placement.ts'
import { useCallback, useEffect, useLayoutEffect, useMemo, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import usePluginLibraryStore from '../../stores/pluginLibraryStore.js'
import { CATEGORIES } from '../../plugins/pluginTaxonomy.js'
import { openPluginManager } from '../../plugins/pluginManagerNav.js'
import TrackContextMenu from '../timeline/TrackContextMenu.jsx'
import { Button, useGhostExit, useMotionEnter } from '../../ui-kit'
import { iconComponent } from '../../ui-kit/icons'
import {
  RAIL_VENDORS,
  ROW_HEIGHT,
  WINDOW_THRESHOLD,
  buildRail,
  defaultRailSelection,
  formatChip,
  formatLabel,
  listForRail,
  matchSegments,
  navigableRail,
  placePopover,
  railExists,
  vendorLabel,
  windowRange,
} from './pluginBrowserModel.js'
import styles from './PluginBrowser.module.css'

// The one "add effect" surface (P5, docs/PLUGIN_HOSTING_LOG.md). Search first:
// the field has focus on open and any key typed in the popover lands in it. The
// rail (Favorites / Frequent / Recent / categories / Vendors / All) only chooses
// what an EMPTY query lists; any query searches every family.
//
// Two signals, two treatments:
//   star  user-owned favourite. Outline; filled with the accent. Never changes by itself.
//   gold  earned by kept use (family.tier === 'gold'). A 2px gold edge and a diamond
//         after the name; goldRank 1-3 also get a faint gold wash. Gold marks a row,
//         it never moves one. One sweep on hover (data-mo-shine; motion.css owns it).
//
// Reads everything from pluginLibraryStore: no IPC while typing, scrolling or
// moving the selection. The only calls out are the user's own mutations (star,
// hide, move, format) and the caller's onPick.
//
// Props:
//   anchor    DOMRect-like { left, top, right, bottom } (or { x, y }) of the "+" that opened it
//   anchorEl  that element, so a press on it toggles instead of closing-then-reopening
//   onPick(family, variant)  insert; variant is null for a stock effect
//   onClose()
//   actions   optional [{ key, label, disabled?, onSelect }] listed under the rail
//             (the FX Graph's modulators); they are not effects and are never searched

const LOG = '[PluginUI]'
const SIZE = { w: 640, h: 460 }

const IcStar = iconComponent('star', 'regular')
const IcStarFill = iconComponent('star', 'fill')
const IcCaretRight = iconComponent('caret-right')
const IcCaretDown = iconComponent('caret-down')
const IcSearch = iconComponent('magnifying-glass')

const EMPTY = []

function normaliseAnchor(anchor) {
  if (!anchor) return null
  if (typeof anchor.left === 'number') {
    return { left: anchor.left, top: anchor.top, right: anchor.right ?? anchor.left, bottom: anchor.bottom ?? anchor.top }
  }
  if (typeof anchor.x === 'number') return { left: anchor.x, top: anchor.y, right: anchor.x, bottom: anchor.y }
  return null
}

function viewport() {
  const seen = visibleViewport()
  return { w: seen.right, h: seen.bottom }
}

export default function PluginBrowser({ anchor, anchorEl = null, onPick, onClose, actions = EMPTY }) {
  const rootRef = useRef(null)
  const inputRef = useRef(null)
  const railRef = useRef(null)
  const listRef = useRef(null)
  const returnFocus = useRef(null)

  const status = usePluginLibraryStore((s) => s.status)
  const families = usePluginLibraryStore((s) => s.families)
  const favorites = usePluginLibraryStore((s) => s.favorites)
  const frequent = usePluginLibraryStore((s) => s.frequent)
  const recent = usePluginLibraryStore((s) => s.recent)
  const searchIndex = usePluginLibraryStore((s) => s.searchIndex)
  const search = usePluginLibraryStore((s) => s.search)
  const entryCount = usePluginLibraryStore((s) => s.entries.length)
  const problemCount = usePluginLibraryStore((s) => s.failures.length + s.quarantined.length)

  const data = useMemo(() => ({ families, favorites, frequent, recent }), [families, favorites, frequent, recent])

  const [query, setQuery] = useState('')
  const [railSel, setRailSel] = useState(() => defaultRailSelection(usePluginLibraryStore.getState()))
  const [railCursor, setRailCursor] = useState(null)
  const [vendorsOpen, setVendorsOpen] = useState(false)
  const [zone, setZone] = useState('list') // 'list' (the field drives the list) | 'rail'
  const [activeIdx, setActiveIdx] = useState(0)
  const [scrollTop, setScrollTop] = useState(0)
  const [listHeight, setListHeight] = useState(SIZE.h)
  const [ctx, setCtx] = useState(null) // { x, y, family }
  const [box, setBox] = useState(() => placePopover(normaliseAnchor(anchor), SIZE, viewport()))

  const enter = useMotionEnter('pop')
  // A close from the keyboard (Enter inserts, Esc dismisses) is instant: no exit fade
  // (anti-daw-ui-slop 6.2). useGhostExit reads this object at unmount.
  const exitOptions = useRef({ disabled: false }).current
  useGhostExit(rootRef, exitOptions)

  // Load once if the app has not yet (no IPC if it has).
  useEffect(() => {
    void usePluginLibraryStore.getState().ensureLoaded()
  }, [])

  // The first time the library becomes ready, re-pick the default rail row
  // (it may have opened on stock effects only).
  const settledDefault = useRef(status === 'ready')
  useEffect(() => {
    if (settledDefault.current || status !== 'ready') return
    settledDefault.current = true
    setRailSel(defaultRailSelection(usePluginLibraryStore.getState()))
  }, [status])

  // ── Placement ────────────────────────────────────────────────────────────
  useLayoutEffect(() => {
    const place = () => setBox(placePopover(normaliseAnchor(anchor), SIZE, viewport()))
    place()
    window.addEventListener('resize', place)
    return () => window.removeEventListener('resize', place)
  }, [anchor])

  // ── Focus: the field on open, and back to the opener on close ─────────────
  useEffect(() => {
    returnFocus.current = document.activeElement
    inputRef.current?.focus({ preventScroll: true })
    return () => {
      const el = returnFocus.current
      if (el && typeof el.focus === 'function' && document.contains(el)) el.focus({ preventScroll: true })
    }
  }, [])

  // ── Outside press closes (a kit menu over us, or the anchor itself, does not) ─
  useEffect(() => {
    const onDown = (e) => {
      const t = e.target
      if (!(t instanceof Element)) return
      if (rootRef.current?.contains(t)) return
      if (t.closest('[data-xleth-menu]')) return
      if (anchorEl && anchorEl.contains(t)) return
      onClose?.()
    }
    document.addEventListener('mousedown', onDown)
    return () => document.removeEventListener('mousedown', onDown)
  }, [anchorEl, onClose])

  // ── What the list shows ──────────────────────────────────────────────────
  const rail = useMemo(
    () => buildRail({ ...data, vendorsOpen, actions }),
    [data, vendorsOpen, actions],
  )
  const navRail = useMemo(() => navigableRail(rail), [rail])

  // A rail row that emptied (its last member hidden) falls back to the default.
  useEffect(() => {
    if (!railExists(rail, railSel)) setRailSel(defaultRailSelection(usePluginLibraryStore.getState()))
  }, [rail, railSel])

  const trimmed = query.trim()
  const searching = trimmed.length > 0
  const rows = useMemo(
    () => (searching ? search(trimmed) : listForRail(railSel, data)),
    // searchIndex changes whenever the families do; search() reads it.
    [searching, trimmed, search, searchIndex, railSel, data],
  )

  useEffect(() => { setActiveIdx(0) }, [trimmed, railSel])
  useEffect(() => {
    if (activeIdx >= rows.length && rows.length > 0) setActiveIdx(rows.length - 1)
  }, [rows.length, activeIdx])

  // Scroll position back to the top when the list changes identity.
  useLayoutEffect(() => {
    if (listRef.current) listRef.current.scrollTop = 0
    setScrollTop(0)
  }, [trimmed, railSel])

  useLayoutEffect(() => {
    const el = listRef.current
    if (!el) return undefined
    const measure = () => setListHeight(el.clientHeight)
    measure()
    if (typeof ResizeObserver === 'undefined') return undefined
    const ro = new ResizeObserver(measure)
    ro.observe(el)
    return () => ro.disconnect()
  }, [])

  // Keep the keyboard row in view (fixed row height, so plain arithmetic).
  useLayoutEffect(() => {
    const el = listRef.current
    if (!el || rows.length === 0) return
    const top = activeIdx * ROW_HEIGHT
    const bottom = top + ROW_HEIGHT
    if (top < el.scrollTop) el.scrollTop = top
    else if (bottom > el.scrollTop + el.clientHeight) el.scrollTop = bottom - el.clientHeight
  }, [activeIdx, rows.length])

  const scrollRaf = useRef(0)
  const onListScroll = useCallback((e) => {
    if (rows.length <= WINDOW_THRESHOLD) return
    const top = e.currentTarget.scrollTop
    if (scrollRaf.current) return
    scrollRaf.current = requestAnimationFrame(() => {
      scrollRaf.current = 0
      setScrollTop(top)
    })
  }, [rows.length])
  useEffect(() => () => { if (scrollRaf.current) cancelAnimationFrame(scrollRaf.current) }, [])

  const { start, end } = windowRange(rows.length, scrollTop, listHeight)
  const windowed = rows.length > WINDOW_THRESHOLD

  // ── Actions ──────────────────────────────────────────────────────────────
  const pick = useCallback((family) => {
    if (!family) return
    const variant = family.isStock ? null : family.active
    console.info(`${LOG} pick ${family.familyKey}${variant ? ` (${variant.format})` : ''}${searching ? ` for "${trimmed}"` : ` from ${railSel}`}`)
    onPick?.(family, variant)
    onClose?.()
  }, [onPick, onClose, searching, trimmed, railSel])

  const selectRail = useCallback((id) => {
    setRailSel(id)
    setRailCursor(id)
    if (query) setQuery('')
  }, [query])

  const runRailRow = useCallback((row) => {
    if (!row) return
    if (row.kind === 'group' && row.id === RAIL_VENDORS) { setVendorsOpen((v) => !v); setRailCursor(row.id); return }
    if (row.kind === 'action') {
      if (row.disabled) return
      console.info(`${LOG} rail action ${row.action.key}`)
      row.action.onSelect?.()
      onClose?.()
      return
    }
    selectRail(row.id)
  }, [selectRail, onClose])

  const toggleFavorite = useCallback((family) => {
    const on = !family.favorite
    console.info(`${LOG} ${on ? 'star' : 'unstar'} ${family.familyKey}`)
    void usePluginLibraryStore.getState().setFavorite(family.familyKey, on)
  }, [])

  const manage = useCallback((section = null) => {
    openPluginManager(section)
    onClose?.()
  }, [onClose])

  const openContextMenu = useCallback((family, x, y) => {
    setCtx({ family, x, y })
  }, [])

  const contextItems = useMemo(() => {
    if (!ctx) return []
    const f = ctx.family
    const lib = usePluginLibraryStore.getState()
    const items = [
      {
        label: f.favorite ? 'Remove from Favorites' : 'Add to Favorites',
        onClick: () => toggleFavorite(f),
      },
      {
        label: 'Move to category',
        submenu: [
          ...CATEGORIES.filter((c) => c.id !== 'unsorted').map((c) => ({
            label: c.label,
            checked: f.categoryId === c.id,
            onClick: () => {
              console.info(`${LOG} move ${f.familyKey} to ${c.id}`)
              void lib.setCategoryOverride(f.familyKey, c.id)
            },
          })),
          { type: 'separator' },
          {
            label: 'Reset to automatic',
            disabled: f.categorySource !== 'override',
            onClick: () => {
              console.info(`${LOG} reset category of ${f.familyKey}`)
              void lib.setCategoryOverride(f.familyKey, null)
            },
          },
        ],
      },
    ]
    if (!f.isStock && (f.variants?.length ?? 0) > 1) {
      items.push({
        label: 'Use format',
        submenu: f.variants.map((v) => ({
          label: formatLabel(v.format),
          checked: f.active === v,
          onClick: () => {
            console.info(`${LOG} use ${v.format} for ${f.familyKey}`)
            void lib.setPreferredFormat(f.familyKey, v.format)
          },
        })),
      })
    }
    items.push({
      label: 'Hide',
      onClick: () => {
        console.info(`${LOG} hide ${f.familyKey}`)
        void lib.setHidden(f.familyKey, true)
      },
    })
    const path = f.active?.fileOrIdentifier
    const reveal = window.xleth?.shell?.showItemInFolder
    if (!f.isStock && path && typeof reveal === 'function') {
      items.push({ type: 'separator' })
      items.push({ label: 'Show in Explorer', onClick: () => { void reveal(path) } })
    }
    return items
  }, [ctx, toggleFavorite])

  // ── Keyboard ─────────────────────────────────────────────────────────────
  const focusZone = useCallback((next) => {
    setZone(next)
    if (next === 'rail') {
      setRailCursor((c) => c ?? railSel)
      railRef.current?.focus({ preventScroll: true })
    } else {
      inputRef.current?.focus({ preventScroll: true })
    }
  }, [railSel])

  const moveRail = useCallback((delta) => {
    if (navRail.length === 0) return
    const cur = navRail.findIndex((r) => r.id === (railCursor ?? railSel))
    const next = navRail[Math.max(0, Math.min(navRail.length - 1, (cur < 0 ? 0 : cur + delta)))]
    setRailCursor(next.id)
    if (next.kind === 'item') selectRail(next.id)
  }, [navRail, railCursor, railSel, selectRail])

  const onKeyDown = (e) => {
    if (ctx) return
    const inField = e.target === inputRef.current
    if (e.key === 'Escape') {
      e.preventDefault()
      e.stopPropagation()
      exitOptions.disabled = true
      onClose?.()
      return
    }
    if (e.key === 'Tab') {
      e.preventDefault()
      focusZone(zone === 'rail' ? 'list' : 'rail')
      return
    }
    if (zone === 'rail' && !inField) {
      const row = rail.find((r) => r.id === (railCursor ?? railSel))
      if (e.key === 'ArrowDown') { e.preventDefault(); moveRail(1); return }
      if (e.key === 'ArrowUp') { e.preventDefault(); moveRail(-1); return }
      if (e.key === 'ArrowRight' && row?.kind === 'group') { e.preventDefault(); setVendorsOpen(true); return }
      if (e.key === 'ArrowLeft' && row?.kind === 'group') { e.preventDefault(); setVendorsOpen(false); return }
      if (e.key === 'Enter' || e.key === ' ') {
        e.preventDefault()
        if (row?.kind === 'item') focusZone('list')
        else runRailRow(row)
        return
      }
    } else {
      if (e.key === 'ArrowDown') { e.preventDefault(); setActiveIdx((i) => Math.min(rows.length - 1, i + 1)); return }
      if (e.key === 'ArrowUp') { e.preventDefault(); setActiveIdx((i) => Math.max(0, i - 1)); return }
      if (e.key === 'PageDown') { e.preventDefault(); setActiveIdx((i) => Math.min(rows.length - 1, i + 10)); return }
      if (e.key === 'PageUp') { e.preventDefault(); setActiveIdx((i) => Math.max(0, i - 10)); return }
      if (e.key === 'Enter') {
        e.preventDefault()
        exitOptions.disabled = true
        pick(rows[activeIdx] ?? rows[0])
        return
      }
      if (e.key === 'ContextMenu' || (e.key === 'F10' && e.shiftKey)) {
        const f = rows[activeIdx]
        const el = f && document.getElementById(optionId(activeIdx))
        if (f && el) {
          e.preventDefault()
          const r = el.getBoundingClientRect()
          openContextMenu(f, r.left + 24, r.bottom)
        }
        return
      }
    }
    // Typing anywhere in the popover goes to the field.
    if (!inField && e.key.length === 1 && !e.ctrlKey && !e.metaKey && !e.altKey) {
      setZone('list')
      inputRef.current?.focus({ preventScroll: true })
    }
  }

  // ── Render ───────────────────────────────────────────────────────────────
  const activeId = rows.length > 0 ? optionId(activeIdx) : undefined
  const railActiveId = railRowId(railCursor ?? railSel)
  const showUnsortedHint = !searching && railSel === 'cat:unsorted' && rows.length > 0
  const noThirdParty = status !== 'loading' && entryCount === 0
  const resultCount = rows.length
  const anchorRect = normaliseAnchor(anchor)
  const origin = anchorRect
    ? `${Math.max(0, anchorRect.left - box.left)}px ${Math.max(0, anchorRect.top - box.top)}px`
    : 'center'

  const listBody = []
  for (let i = start; i < end; i++) {
    const f = rows[i]
    listBody.push(
      <PluginRow
        key={f.familyKey}
        id={optionId(i)}
        family={f}
        query={searching ? trimmed : ''}
        active={i === activeIdx}
        focusVisible={zone === 'list'}
        onPick={pick}
        onToggleFavorite={toggleFavorite}
        onContextMenu={openContextMenu}
      />,
    )
  }

  return createPortal(
    <div
      ref={rootRef}
      className={styles.root}
      role="dialog"
      aria-label="Add effect"
      data-testid="plugin-browser"
      {...enter}
      style={{ left: box.left, top: box.top, width: box.width, height: box.height, '--mo-origin': origin }}
      // The popover is portaled to <body> but stays a React child of whatever opened it, so
      // its events bubble up THAT tree: a dock panel would take focus on pointerdown (the
      // field loses the keyboard, and Space starts the transport) and a panel's own key
      // handler would see Backspace. Nothing inside the popover belongs to its opener.
      onKeyDown={(e) => {
        if (ctx) return // the row menu owns the keys (its Escape listens on window)
        onKeyDown(e)
        e.stopPropagation()
      }}
      onMouseDown={(e) => {
        if (ctx && rootRef.current?.contains(e.target)) setCtx(null)
        e.stopPropagation()
      }}
      onPointerDown={stopEvent}
      onPointerUp={stopEvent}
      onMouseUp={stopEvent}
      onClick={stopEvent}
      onDoubleClick={stopEvent}
      onWheel={stopEvent}
      onContextMenu={(e) => { e.preventDefault(); e.stopPropagation() }}
    >
      <div className={styles.header}>
        <label className={styles.searchBox}>
          <IcSearch aria-hidden="true" className={styles.searchGlyph} />
          <input
            ref={inputRef}
            className={styles.search}
            type="text"
            role="combobox"
            aria-expanded="true"
            aria-controls="plugin-browser-list"
            aria-activedescendant={zone === 'list' ? activeId : undefined}
            aria-autocomplete="list"
            aria-label="Search effects"
            placeholder="Search effects"
            spellCheck={false}
            autoComplete="off"
            value={query}
            onChange={(e) => { setQuery(e.target.value); setZone('list') }}
            onFocus={() => setZone('list')}
          />
        </label>
        <span className={styles.count} aria-label={`${resultCount} ${resultCount === 1 ? 'result' : 'results'}`}>
          {resultCount}
        </span>
      </div>

      <div className={styles.body}>
        <div
          ref={railRef}
          className={styles.rail}
          role="listbox"
          aria-label="Plugin lists"
          tabIndex={-1}
          aria-activedescendant={zone === 'rail' ? railActiveId : undefined}
          data-searching={searching || undefined}
          onFocus={() => setZone('rail')}
        >
          {rail.map((row) => (
            <RailRow
              key={row.id}
              row={row}
              selected={!searching && row.id === railSel}
              cursor={zone === 'rail' && row.id === (railCursor ?? railSel)}
              onRun={runRailRow}
            />
          ))}
        </div>

        <div className={styles.listPane}>
          {showUnsortedHint ? (
            <div className={styles.hint}>No category declared — right-click → Move to… to file these.</div>
          ) : null}
          <div
            ref={listRef}
            id="plugin-browser-list"
            className={styles.list}
            role="listbox"
            aria-label={searching ? `Effects matching ${trimmed}` : 'Effects'}
            onScroll={onListScroll}
          >
            {windowed ? <div style={{ height: start * ROW_HEIGHT }} aria-hidden="true" /> : null}
            {listBody}
            {windowed ? <div style={{ height: (rows.length - end) * ROW_HEIGHT }} aria-hidden="true" /> : null}
            {rows.length === 0 ? (
              searching ? (
                <div className={styles.empty}>
                  <span>No match for “{trimmed}”</span>
                  <button type="button" className={styles.link} onClick={() => manage(null)}>Manage plugins…</button>
                </div>
              ) : (
                <div className={styles.empty}>
                  <span>{railSel === 'favorites' ? 'No favorites yet. Star a plugin to pin it here.' : 'Nothing here.'}</span>
                </div>
              )
            ) : null}
            {!searching && noThirdParty ? (
              <div className={styles.emptyBlock}>
                <span>No third-party plugins yet</span>
                <Button size="sm" onClick={() => manage('folders')}>Manage plugins…</Button>
              </div>
            ) : null}
          </div>
        </div>
      </div>

      <div className={styles.footer}>
        <Button size="sm" variant="ghost" onClick={() => manage(null)}>Manage plugins…</Button>
        {problemCount > 0 ? (
          <button type="button" className={styles.problems} onClick={() => manage('problems')}>
            {problemCount} {problemCount === 1 ? "plugin couldn't load" : "plugins couldn't load"}
          </button>
        ) : null}
        <span className={styles.keys} aria-hidden="true">↑↓ select · Enter insert · Tab rail · Esc close</span>
      </div>

      {ctx ? (
        <TrackContextMenu
          x={ctx.x}
          y={ctx.y}
          items={contextItems}
          onClose={() => {
            setCtx(null)
            inputRef.current?.focus({ preventScroll: true })
          }}
        />
      ) : null}
    </div>,
    document.body,
  )
}

function stopEvent(e) {
  e.stopPropagation()
}

function optionId(i) {
  return `plugin-browser-opt-${i}`
}

function railRowId(id) {
  return id ? `plugin-browser-rail-${String(id).replace(/[^\w-]/g, '_')}` : undefined
}

function PluginRow({ id, family: f, query, active, focusVisible, onPick, onToggleFavorite, onContextMenu }) {
  const gold = f.tier === 'gold'
  const chip = formatChip(f)
  const segments = query ? matchSegments(f.displayName, query) : null
  return (
    <div
      id={id}
      role="option"
      aria-selected={active}
      className={styles.row}
      data-active={active || undefined}
      data-focus={(active && focusVisible) || undefined}
      data-gold={gold || undefined}
      data-gold-rank={gold && f.goldRank ? f.goldRank : undefined}
      data-mo-shine={gold ? '' : undefined}
      title={f.isStock ? `${f.displayName} — XLETH` : `${f.displayName} — ${f.vendor}${f.active ? `\n${f.active.fileOrIdentifier}` : ''}`}
      onMouseDown={(e) => { if (e.button === 0) e.preventDefault() }}
      onClick={() => onPick(f)}
      onContextMenu={(e) => {
        e.preventDefault()
        e.stopPropagation()
        onContextMenu(f, e.clientX, e.clientY)
      }}
    >
      <button
        type="button"
        className={styles.star}
        tabIndex={-1}
        aria-pressed={f.favorite}
        aria-label={f.favorite ? `Remove ${f.displayName} from Favorites` : `Add ${f.displayName} to Favorites`}
        data-on={f.favorite || undefined}
        onMouseDown={(e) => e.preventDefault()}
        onClick={(e) => { e.stopPropagation(); onToggleFavorite(f) }}
      >
        {f.favorite ? <IcStarFill aria-hidden="true" /> : <IcStar aria-hidden="true" />}
      </button>
      <span className={styles.name}>
        {segments
          ? segments.map((s, i) => (s.hit ? <b key={i} className={styles.hit}>{s.text}</b> : <span key={i}>{s.text}</span>))
          : f.displayName}
        {gold ? (
          <>
            <span className={styles.diamond} aria-hidden="true">◆</span>
            <span className={styles.srOnly}>, one of your most used</span>
          </>
        ) : null}
      </span>
      <span className={styles.vendor}>{vendorLabel(f)}</span>
      {chip ? <span className={styles.chip}>{chip}</span> : <span className={styles.chipSlot} aria-hidden="true" />}
    </div>
  )
}

function RailRow({ row, selected, cursor, onRun }) {
  if (row.kind === 'divider') return <div className={styles.divider} role="presentation" />
  if (row.kind === 'hint') return <div className={styles.railHint} role="presentation">{row.label}</div>
  if (row.kind === 'heading') return <div className={styles.railHeading} role="presentation">{row.label}</div>
  const isGroup = row.kind === 'group'
  return (
    <div
      id={railRowId(row.id)}
      role="option"
      aria-selected={selected}
      aria-expanded={isGroup ? row.open : undefined}
      aria-disabled={row.disabled || undefined}
      className={styles.railRow}
      data-selected={selected || undefined}
      data-cursor={cursor || undefined}
      data-nested={row.nested || undefined}
      data-action={row.kind === 'action' || undefined}
      onMouseDown={(e) => e.preventDefault()}
      onClick={() => onRun(row)}
    >
      {isGroup ? (
        <span className={styles.railGlyph} aria-hidden="true">{row.open ? <IcCaretDown /> : <IcCaretRight />}</span>
      ) : row.star ? (
        <span className={styles.railGlyph} aria-hidden="true"><IcStar /></span>
      ) : null}
      <span className={styles.railLabel}>{row.label}</span>
      {row.count != null && row.id !== RAIL_VENDORS ? <span className={styles.railCount}>{row.count}</span> : null}
    </div>
  )
}
