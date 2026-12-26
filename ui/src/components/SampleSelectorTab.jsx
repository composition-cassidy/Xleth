import { useState, useEffect, useCallback, useMemo, useRef } from 'react'
import { isStillSource } from './stillSource.js'
import { coalesce, timelineEvents } from '../timelineEvents.js'
import { DEFAULT_LABELS, loadCustomLabels } from '../constants/labels.js'
import SampleGroup from './SampleGroup.jsx'
import ContextMenu from './ContextMenu.jsx'
import useSampleViewModeStore from '../stores/sampleViewModeStore.js'
import useSandboxPanelStore from '../stores/sandboxPanelStore.js'
import useBrowserStore from '../stores/browserStore.js'
import useSampleHoverStore from '../stores/sampleHoverStore.js'
import { usePanelRegistry } from '../windowing/registry/PanelRegistry.ts'
import { getPickerPath, openFilePicker } from './filePicker/filePickerService.js'
import { EmptyState, SegmentedControl, Toggle } from '../ui-kit'
import { moveRowFocus } from './browser/browserFormat.js'
import { buildSampleMenu } from './browser/sampleMenu.js'
import ExternalEditReview from './browser/ExternalEditReview.jsx'
import useExternalEditStore, { usedRegionIds } from '../stores/externalEditStore.js'
import { useToast } from './Toast.jsx'
import { getMediaPort, startPreview } from './samplePreview.js'
import styles from './browser/Browser.module.css'
import { iconComponent } from '../ui-kit/icons'
import { openColorGrade } from '../colorGrade/gradeActions.js'

const IcList = iconComponent('list')
const IcWaveform = iconComponent('waveform')
const IcSpeakerSimpleHigh = iconComponent('speaker-simple-high')
const IcSquaresFour = iconComponent('squares-four')
const IcX = iconComponent('x')
const IcCheckCircle = iconComponent('check-circle')

// A sample was renamed, moved, deleted or given other audio: the arrangement, the
// Piano Roll, the Sampler and the Inspector each hold their own copy of the list.
// keepAudio: every other sample's audio is still the one that is loaded.
const announceRegions = () => timelineEvents.dispatchEvent(new CustomEvent('timeline-regions-changed', { detail: { keepAudio: true } }))

/**
 * Sample Selector tab — organises all marked regions by label.
 *
 * Props:
 *   onOpenPicker – (source) => void  — opens SamplePicker in center area
 *   query        – the Browser's search text for this tab
 */
export default function SampleSelectorTab({ onOpenPicker, activeSampleId, setActiveSampleId, query = '' }) {
  // ── View mode (list | thumbnails) ─────────────────────────────────────────
  const viewMode    = useSampleViewModeStore(s => s.viewMode)
  const setViewMode = useSampleViewModeStore(s => s.setViewMode)

  // ── Data state (polled from engine) ────────────────────────────────────────
  const [regions, setRegions]   = useState([])
  const [sources, setSources]   = useState({})  // { [id]: sourceObject }
  const [contextMenu,      setContextMenu]      = useState(null)  // { x, y, region }
  // Split Syllables now opens the floating windowing panel (see openSplitter).
  const [collapsedGroups,  setCollapsedGroups]  = useState(new Set())
  const [editingNameId,    setEditingNameId]    = useState(null)
  const [editingNameValue, setEditingNameValue] = useState('')
  const searchQuery = query
  const autoPreview    = useBrowserStore(s => s.autoPreview)
  const setAutoPreview = useBrowserStore(s => s.setAutoPreview)
  const setBrowserTab  = useBrowserStore(s => s.setTab)
  const usedOnly       = useBrowserStore(s => s.usedOnly)
  const setUsedOnly    = useBrowserStore(s => s.setUsedOnly)
  const [usedIds, setUsedIds] = useState(null)  // Set of sample ids a clip or pattern plays; null until fetched
  const [rootNotes,       setRootNotes]        = useState({})  // { [sourceId]: midiNote }
  const [renameError,      setRenameError]      = useState(null)

  // The sample under the pointer in the Piano Roll's sample list: scrolled to and marked here.
  // Instant scroll, and only as far as it takes to show the row. A row in a collapsed group or
  // filtered out by the search is not there to show, so nothing happens for it.
  const hoveredSampleId = useSampleHoverStore((s) => s.regionId)
  const listRef = useRef(null)
  useEffect(() => {
    if (hoveredSampleId == null) return
    listRef.current?.querySelector(`[data-region-id="${hoveredSampleId}"]`)?.scrollIntoView({ block: 'nearest' })
  }, [hoveredSampleId])

  // Dedup pass runs once per mount even if regions-changed fires repeatedly.
  const dedupRanRef = useRef(false)

  // ── Fetch helpers ─────────────────────────────────────────────────────────
  const fetchRegions = useCallback(async () => {
    try {
      const regs = await window.xleth?.timeline?.getRegions()
      if (Array.isArray(regs)) setRegions(regs)
    } catch (e) {
      console.error('[Browser] getRegions error:', e)
    }
  }, [])

  const fetchSources = useCallback(async () => {
    try {
      const srcs = await window.xleth?.timeline?.getSources()
      if (Array.isArray(srcs)) {
        const map = {}
        srcs.forEach(s => { map[s.id] = { ...s, name: s.name ?? s.fileName } })
        setSources(map)
      }
    } catch (e) {
      console.error('[Browser] getSources error:', e)
    }
  }, [])

  // ── One-pass deduplication of stored duplicate names ───────────────────────
  // Projects saved before the uniqueness fix may contain two regions with the
  // same label+name. Within each label group, suffix the 2nd, 3rd, ... duplicate
  // with "(2)", "(3)", ... so every displayed name is unique. Only persists
  // renames via modifyRegion; never deletes or reorders.
  const deduplicateRegions = useCallback(async (regs) => {
    if (!Array.isArray(regs) || regs.length === 0) return 0
    const byLabel = new Map()
    for (const r of regs) {
      const key = r.label || 'Custom'
      if (!byLabel.has(key)) byLabel.set(key, [])
      byLabel.get(key).push(r)
    }
    const renames = []
    for (const [, group] of byLabel) {
      const seen = new Set()
      for (const region of group) {
        const n = region.name || ''
        if (!seen.has(n)) { seen.add(n); continue }
        let suffix = 2
        let candidate = `${n} (${suffix})`
        while (seen.has(candidate) && suffix < 100000) {
          suffix++
          candidate = `${n} (${suffix})`
        }
        seen.add(candidate)
        renames.push({ region, oldName: n, newName: candidate })
      }
    }
    if (renames.length === 0) return 0
    for (const r of renames) {
      try {
        await window.xleth?.timeline?.modifyRegion(r.region.id, { ...r.region, name: r.newName })
        console.warn(`[Browser] Renamed "${r.oldName}" → "${r.newName}" (id=${r.region.id}, label=${r.region.label})`)
      } catch (e) {
        console.error(`[Browser] modifyRegion failed for id=${r.region.id}:`, e.message)
      }
    }
    console.warn(`[Browser] Renamed ${renames.length} duplicate sample name(s).`)
    return renames.length
  }, [])

  // ── Initial load + event-driven refresh ──────────────────────────────────
  useEffect(() => {
    const init = async () => {
      await fetchSources()
      try {
        const regs = await window.xleth?.timeline?.getRegions()
        if (!Array.isArray(regs)) return
        if (!dedupRanRef.current) {
          dedupRanRef.current = true
          const renamedCount = await deduplicateRegions(regs)
          if (renamedCount > 0) {
            const updated = await window.xleth?.timeline?.getRegions()
            setRegions(Array.isArray(updated) ? updated : regs)
            return
          }
        }
        setRegions(regs)
      } catch (e) {
        console.error('[Browser] Initial load error:', e)
      }
    }
    init()

    const onRegionsChanged = coalesce(fetchRegions)
    const onSourcesChanged = () => fetchSources()

    timelineEvents.addEventListener('timeline-regions-changed', onRegionsChanged)
    timelineEvents.addEventListener('timeline-sampler-changed', onRegionsChanged)   // the rows print the root note
    timelineEvents.addEventListener('timeline-sources-changed', onSourcesChanged)
    return () => {
      timelineEvents.removeEventListener('timeline-regions-changed', onRegionsChanged)
      timelineEvents.removeEventListener('timeline-sampler-changed', onRegionsChanged)
      timelineEvents.removeEventListener('timeline-sources-changed', onSourcesChanged)
    }
  }, [fetchRegions, fetchSources, deduplicateRegions])

  // ── Used-in-project filter ─────────────────────────────────────────────────
  useEffect(() => {
    if (!usedOnly) return
    let live = true
    const refresh = coalesce(() => usedRegionIds().then(ids => { if (live) setUsedIds(ids) }))
    refresh()
    const events = ['timeline-clips-changed', 'timeline-patterns-changed', 'timeline-pattern-blocks-changed']
    events.forEach(e => timelineEvents.addEventListener(e, refresh))
    return () => {
      live = false
      events.forEach(e => timelineEvents.removeEventListener(e, refresh))
    }
  }, [usedOnly])

  // ── Grouping by label ──────────────────────────────────────────────────────
  const customLabels = useMemo(() => loadCustomLabels(), [regions]) // re-check when regions change
  const allLabels = useMemo(() => [...DEFAULT_LABELS, ...customLabels], [customLabels])

  // Stills (images, colours) are placed by dragging the source; their one
  // region is plumbing, not a sample.
  const sampleRegions = useMemo(
    () => regions.filter(r => !isStillSource(sources[r.sourceId])),
    [regions, sources],
  )

  const grouped = useMemo(() => {
    // Filter by use, then by search
    const inUse = usedOnly && usedIds ? sampleRegions.filter(r => usedIds.has(r.id)) : sampleRegions
    const filtered = searchQuery
      ? inUse.filter(r => {
          const q = searchQuery.toLowerCase()
          return r.name?.toLowerCase().includes(q) || r.label?.toLowerCase().includes(q)
        })
      : inUse

    const map = new Map()
    // Always show default labels; custom labels only if they have samples
    DEFAULT_LABELS.forEach(l => map.set(l, []))
    filtered.forEach(r => {
      const key = r.label || 'Custom'
      if (!map.has(key)) map.set(key, [])
      map.get(key).push(r)
    })
    return map
  }, [sampleRegions, searchQuery, usedOnly, usedIds])

  // ── Collapse toggle ────────────────────────────────────────────────────────
  const toggleCollapse = useCallback((label) => {
    setCollapsedGroups(prev => {
      const next = new Set(prev)
      if (next.has(label)) next.delete(label)
      else next.add(label)
      return next
    })
  }, [])

  // ── Context menu ───────────────────────────────────────────────────────────
  const handleContextMenu = useCallback((e, region) => {
    e.preventDefault()
    setContextMenu({ x: e.clientX, y: e.clientY, region })
  }, [])

  const closeContextMenu = useCallback(() => {
    setContextMenu(null)
  }, [])

  // ── Rename ─────────────────────────────────────────────────────────────────
  const startRename = useCallback((region) => {
    setEditingNameId(region.id)
    setEditingNameValue(region.name || '')
  }, [])

  const commitRename = useCallback(async () => {
    if (!editingNameId) return
    const region = regions.find(r => r.id === editingNameId)
    if (!region) { setEditingNameId(null); setRenameError(null); return }

    const newName = editingNameValue.trim() || region.name
    if (newName === region.name) {
      setEditingNameId(null)
      setRenameError(null)
      return
    }

    // Fresh project-wide fetch: the `regions` state may lag the event bus.
    let allRegions = regions
    try {
      const regs = await window.xleth?.timeline?.getRegions()
      if (Array.isArray(regs)) allRegions = regs
    } catch { /* fall back to component state */ }

    const collision = allRegions.some(r =>
      r.id !== editingNameId && r.label === region.label && r.name === newName
    )
    if (collision) {
      setRenameError(`A ${region.label} sample named "${newName}" already exists.`)
      return  // keep edit mode open so the user can correct and retry
    }

    try {
      await window.xleth?.timeline?.modifyRegion(editingNameId, { ...region, name: newName })
    } catch (e) {
      console.warn('[Browser] modifyRegion failed:', e.message)
    }
    // Optimistic update
    setRegions(prev => prev.map(r => r.id === editingNameId ? { ...r, name: newName } : r))
    announceRegions()
    setEditingNameId(null)
    setRenameError(null)
  }, [editingNameId, editingNameValue, regions])

  const cancelRename = useCallback(() => {
    setEditingNameId(null)
    setEditingNameValue('')
    setRenameError(null)
  }, [])

  // ── Change label ───────────────────────────────────────────────────────────
  const changeLabel = useCallback(async (region, newLabel) => {
    try {
      await window.xleth?.timeline?.modifyRegion(region.id, { ...region, label: newLabel })
    } catch (e) {
      console.warn('[Browser] modifyRegion failed:', e.message)
    }
    setRegions(prev => prev.map(r => r.id === region.id ? { ...r, label: newLabel } : r))
    announceRegions()
  }, [])

  // ── Delete ─────────────────────────────────────────────────────────────────
  const handleDelete = useCallback(async (region) => {
    try {
      await window.xleth?.timeline?.removeRegion(region.id)
    } catch (e) {
      console.warn('[Browser] removeRegion failed:', e.message)
    }
    setRegions(prev => prev.filter(r => r.id !== region.id))
    announceRegions()
    if (activeSampleId === region.id) setActiveSampleId(null)
  }, [activeSampleId])

  // ── Root note detection (lazy, for Pitch group) ────────────────────────────
  const fetchRootNotesForGroup = useCallback(async (samples) => {
    const uniqueSourceIds = [...new Set(samples.map(s => s.sourceId))]
    for (const sid of uniqueSourceIds) {
      if (rootNotes[sid] !== undefined) continue  // already cached
      const src = sources[sid]
      if (!src?.filePath) continue
      try {
        const result = await window.xleth?.audio?.detectRootNote(src.filePath)
        if (result) {
          setRootNotes(prev => ({ ...prev, [sid]: result.note }))
          if (result.note >= 0) {
          }
        }
      } catch (e) {
        console.warn('[Browser] detectRootNote error:', e.message)
        setRootNotes(prev => ({ ...prev, [sid]: -1 }))
      }
    }
  }, [rootNotes, sources])

  // ── Context menu actions ──────────────────────────────────────────────────
  const { showToast } = useToast()
  const externalSessions = useExternalEditStore((st) => st.sessions)

  const contextMenuItems = useMemo(() => {
    if (!contextMenu) return []
    const region = contextMenu.region
    const src = sources[region.sourceId]
    const patchRegion = (partial) => setRegions(prev => prev.map(r => (r.id === region.id ? { ...r, ...partial } : r)))
    const audioChanged = () => timelineEvents.dispatchEvent(new CustomEvent('timeline-waveform-invalidate', { detail: { regionId: region.id } }))
    const videoChanged = () => timelineEvents.dispatchEvent(new CustomEvent('timeline-video-invalidate', { detail: { regionId: region.id, sourceId: region.sourceId } }))
    // Runs one engine call; a failure is said on screen, not only in the log.
    const attempt = async (what, call) => {
      let error
      try {
        const result = await call()
        if (!result?.error) return result
        error = result.error
      } catch (e) { error = e?.message || e }
      console.error(`[Browser] ${what} failed:`, error)
      showToast(`${what} failed: ${error}`, 'error')
      return null
    }

    const actions = {
      openSampler: () => timelineEvents.dispatchEvent(new CustomEvent('open-sampler-settings', { detail: { regionId: region.id } })),
      openPicker: () => { if (src && onOpenPicker) onOpenPicker(src) },
      editExternally: () => useExternalEditStore.getState().start(region),
      splitSyllables: () => usePanelRegistry.getState().openPanel('splitSyllables', { region }),
      openSandbox: () => {
        useSandboxPanelStore.getState().setOpenTarget(region)
        usePanelRegistry.getState().openPanel('sampleSandbox')
      },
      rename: () => startRename(region),
      moveTo: (label) => changeLabel(region, label),
      exportAudio: () => attempt('Export audio', () => window.xleth?.audio?.exportRegion(region.id)),
      swapAudio: async () => {
        let exportsDir = ''
        try {
          const info = await window.xleth?.project?.getInfo?.()
          exportsDir = typeof info?.exportsDir === 'string' ? info.exportsDir : ''
        } catch { /* the picker opens at its default folder */ }
        const filePath = getPickerPath(await openFilePicker({
          mode: 'openFile',
          title: `Replace the audio of ${region.name || 'this sample'}`,
          subtitle: 'Choose a WAV file. The picture, notes and clips stay as they are.',
          actionLabel: 'Use this audio',
          initialDirectory: exportsDir || undefined,
          filters: [{ name: 'WAV Audio', extensions: ['wav'] }],
          legacyPicker: () => window.xleth?.audio?.openSwapAudioDialog(),
        }))
        if (!filePath) return
        const result = await attempt('Swap audio', () => window.xleth?.audio?.swapRegionAudio(region.id, filePath))
        if (!result?.success) return
        patchRegion({ hasSwappedAudio: true, swappedAudioPath: result.swappedPath })
        announceRegions()   // the new file's length comes back with the refetch
        audioChanged()
      },
      revertAudio: async () => {
        const result = await attempt('Revert audio', () => window.xleth?.audio?.revertRegionAudio(region.id))
        if (!result?.success) return
        patchRegion({ hasSwappedAudio: false, swappedAudioPath: '' })
        announceRegions()
        audioChanged()
      },
      // This sample's own grade (its source's grade is one click away in the window's stack view).
      colorGrade: () => openColorGrade({ level: 'region', id: region.id }, {
        name: region.name || 'Sample',
        stack: {
          source: { id: src.id, name: src.fileName ?? src.name ?? 'Source' },
          clip: { level: 'region', id: region.id, name: region.name || 'Sample' },
        },
      }),
      exportVideo: () => attempt('Export video', () => window.xleth?.video?.exportRegion(region.id)),
      swapVideo: async () => {
        const filePath = getPickerPath(await openFilePicker({
          mode: 'openFile',
          title: `Replace the picture of ${region.name || 'this sample'}`,
          subtitle: 'Choose a video file. The audio, notes and clips stay as they are.',
          actionLabel: 'Use this video',
          filters: [{ name: 'Video Files', extensions: ['mp4', 'avi', 'mov', 'mkv'] }],
          legacyPicker: () => window.xleth?.video?.openSwapVideoDialog(),
        }))
        if (!filePath) return
        const result = await attempt('Swap video', () => window.xleth?.video?.swapRegionVideo(region.id, filePath))
        if (!result?.success) return
        patchRegion({ hasSwappedVideo: true, swappedVideoPath: result.swappedPath, swappedVideoDurationMismatch: !!result.durationMismatch })
        announceRegions()
        // The proxy is being regenerated in the background: clear cached preview
        // frames for this source so playback doesn't show the previous video.
        videoChanged()
        if (result.durationMismatch) {
          showToast(`The replacement is ${result.replacementDurationSec?.toFixed(2)} s and the sample ${result.originalDurationSec?.toFixed(2)} s: it is cut to the sample's length, not stretched.`, 'info')
        }
      },
      revertVideo: async () => {
        const result = await attempt('Revert video', () => window.xleth?.video?.revertRegionVideo(region.id))
        if (!result?.success) return
        patchRegion({ hasSwappedVideo: false, swappedVideoPath: '' })
        announceRegions()
        videoChanged()
      },
      remove: () => handleDelete(region),
    }
    return buildSampleMenu({ region, hasVideo: !!src?.hasVideo, labels: allLabels, actions })
  }, [contextMenu, sources, allLabels, onOpenPicker, startRename, changeLabel, handleDelete, showToast])

  // ── Select (+ preview) ─────────────────────────────────────────────────────
  // Selecting a sample makes it the active draw sample and, with Auto-preview on,
  // plays it through the same preview path the row's play button uses.
  const handleSelect = useCallback(async (id) => {
    setActiveSampleId(id)
    if (!autoPreview) return
    const region = regions.find(r => r.id === id)
    const src = region ? sources[region.sourceId] : null
    if (!region || !src?.filePath) return
    startPreview({ region, sourceFilePath: src.filePath, mediaPort: await getMediaPort() })
  }, [autoPreview, regions, sources, setActiveSampleId])

  // ── Render ─────────────────────────────────────────────────────────────────
  const noneMatch = (!!searchQuery || usedOnly) && [...grouped.values()].every(arr => arr.length === 0)
  return (
    <div className={styles.tab}>
      {/* ── List header ────────────────────────────────────────────── */}
      <div className={styles.listHeader}>
        <span className={styles.listTitle}>Samples</span>
        <span className={styles.count}>{sampleRegions.length}</span>
        <span className={styles.spacer} />
        <Toggle
          size="sm"
          on={usedOnly}
          onChange={setUsedOnly}
          glyph={<IcCheckCircle size={14} />}
          hint="In use: hide samples no clip or pattern plays"
        >
          In use
        </Toggle>
        <Toggle
          size="sm"
          on={autoPreview}
          onChange={setAutoPreview}
          glyph={<IcSpeakerSimpleHigh size={14} />}
          hint="Auto-preview: selecting a sample plays it"
        >
          Auto-preview
        </Toggle>
        <SegmentedControl
          label="View mode"
          size="sm"
          value={viewMode}
          onChange={setViewMode}
          options={[
            { value: 'list', label: <IcList size={14} aria-hidden="true" />, ariaLabel: 'List view', hint: 'List view' },
            { value: 'waves', label: <IcWaveform size={14} aria-hidden="true" />, ariaLabel: 'Waveform list view', hint: 'List view with each sample\'s waveform' },
            { value: 'thumbnails', label: <IcSquaresFour size={14} aria-hidden="true" />, ariaLabel: 'Thumbnail view', hint: 'Thumbnail view' },
          ]}
        />
      </div>

      {/* ── Rename collision error banner ──────────────────────────── */}
      {renameError && (
        <div className={styles.error} role="alert">
          <span>{renameError}</span>
          <button
            type="button"
            className={styles.errorDismiss}
            onClick={() => setRenameError(null)}
            aria-label="Dismiss"
          >
            <IcX size={14} aria-hidden="true" />
          </button>
        </div>
      )}

      {Object.keys(externalSessions).length > 0 ? <ExternalEditReview regions={regions} sources={sources} /> : null}

      {/* ── Groups or empty state ──────────────────────────────────── */}
      <div
        ref={listRef}
        className={styles.list}
        role="listbox"
        aria-label="Samples"
        onKeyDown={moveRowFocus}
      >
        {sampleRegions.length === 0 && !searchQuery ? (
          <EmptyState
            message="No samples marked. Double-click a source in Media to open the picker."
            actionLabel="Open Media"
            onAction={() => setBrowserTab('media')}
          />
        ) : (
          <>
            {[...grouped.entries()]
              .filter(([, items]) => items.length > 0)
              .map(([label, items]) => (
                <SampleGroup
                  key={label}
                  label={label}
                  samples={items}
                  collapsed={collapsedGroups.has(label)}
                  onToggle={() => toggleCollapse(label)}
                  activeSampleId={activeSampleId}
                  hoveredSampleId={hoveredSampleId}
                  onSelect={handleSelect}
                  onContextMenu={handleContextMenu}
                  editingNameId={editingNameId}
                  editingNameValue={editingNameValue}
                  onRenameChange={setEditingNameValue}
                  onRenameCommit={commitRename}
                  onRenameCancel={cancelRename}
                  sources={sources}
                  rootNotes={rootNotes}
                  onFetchRootNotes={fetchRootNotesForGroup}
                  viewMode={viewMode}
                  onOpenPicker={onOpenPicker}
                />
              ))}
            {noneMatch && <EmptyState message={searchQuery ? `No samples match "${searchQuery.trim()}"${usedOnly ? ' among the ones in use' : ''}.` : 'No sample is used in the project yet.'} />}
          </>
        )}
      </div>

      {/* ── Context menu ───────────────────────────────────────────── */}
      {contextMenu && (
        <ContextMenu
          x={contextMenu.x}
          y={contextMenu.y}
          items={contextMenuItems}
          label={`Sample: ${contextMenu.region.name}`}
          onClose={closeContextMenu}
        />
      )}

      {/* Split Syllables opens as a floating windowing panel — see the
          'Split Syllables' context-menu entry which sets the panel store
          and calls openPanel('splitSyllables'). */}
    </div>
  )
}
