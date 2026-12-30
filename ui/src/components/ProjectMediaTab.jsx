import { useState, useEffect, useCallback, useMemo, useRef, useSyncExternalStore } from 'react'
import { timelineEvents } from '../timelineEvents.js'
import ImportDropZone from './ImportDropZone.jsx'
import { useXlethRootContext } from '../windowing/contexts/XlethRootContext.jsx'
import SourceCard from './SourceCard.jsx'
import ContextMenu from './ContextMenu.jsx'
import { useToast } from './Toast.jsx'
import { showConfirm } from './ConfirmDialog.jsx'
import { DEFAULT_LABELS, loadCustomLabels, labelColor } from '../constants/labels.js'
import { getPickerPaths, openFilePicker } from './filePicker/filePickerService.js'
import { EmptyState, IconButton, PianoRollIcon, SamplerIcon } from '../ui-kit'
import useBrowserStore from '../stores/browserStore.js'
import { formatClock, moveRowFocus } from './browser/browserFormat.js'
import {
  getActivePreviewId,
  getMediaPort,
  startPreview,
  subscribePreview,
  togglePreview,
} from './samplePreview.js'
import styles from './browser/Browser.module.css'
import { iconComponent } from '../ui-kit/icons'
import { openColorGrade } from '../colorGrade/gradeActions.js'
import { getGrade } from '../colorGrade/gradeApi.js'
import BulkApplyDialog from './colorGrade/BulkApplyDialog.jsx'
import GeneratedMediaDialog from './GeneratedMediaDialog.jsx'
import { isStillSource } from './stillSource.js'
import { announceHistoryStep, countPhrase } from '../utils/historyStep.js'
import { renderText } from './textSource.js'

const IcArrowsClockwise = iconComponent('arrows-clockwise')
const IcFolderOpen = iconComponent('folder-open')
const IcPalette = iconComponent('palette')
const IcPaintBrush = iconComponent('paint-brush')
const IcWand = iconComponent('magic-wand')
const IcPlay = iconComponent('play')
const IcPlus = iconComponent('plus')
const IcPencil = iconComponent('pencil-simple')
const IcCopy = iconComponent('copy')
const IcStopFill = iconComponent('stop', 'fill')
const IcTrash = iconComponent('trash')

const SOURCE_IMPORT_FILTERS = [
  { name: 'All Supported', extensions: ['mp4', 'avi', 'mov', 'mkv', 'wav', 'mp3', 'flac', 'ogg', 'aac', 'm4a', 'png', 'jpg', 'jpeg', 'bmp', 'webp', 'gif'] },
  { name: 'Video Files', extensions: ['mp4', 'avi', 'mov', 'mkv'] },
  { name: 'Images and GIFs', extensions: ['png', 'jpg', 'jpeg', 'bmp', 'webp', 'gif'] },
  { name: 'Audio Files', extensions: ['wav', 'mp3', 'flac', 'ogg', 'aac', 'm4a'] },
  { name: 'All Files', extensions: ['*'] },
]

// The settings inside a text picture, or null for any other source.
async function textRecipeOf(source) {
  if (!isStillSource(source)) return null
  try {
    return (await window.xleth?.project?.readTextMedia?.(source.filePath)) ?? null
  } catch {
    return null
  }
}

function previewRegionFor(source) {
  return {
    id: `source-${source.id}`,
    name: source.name,
    startTime: 0,
    endTime: source.duration || 0,
  }
}

/** What the remove dialog says: "6 samples and 24 clips use 'a.mp4'. 2 patterns will keep ..." */
export function sourceUsageText(name, { samples, clips, patterns }) {
  const users = countPhrase([[samples, 'sample'], [clips, 'clip']])
  return [
    users && `${users} ${samples + clips === 1 ? 'uses' : 'use'} '${name}'.`,
    patterns > 0 && (patterns === 1
      ? '1 pattern will keep its notes but lose its sample.'
      : `${patterns} patterns will keep their notes but lose their sample.`),
  ].filter(Boolean).join(' ')
}

export default function ProjectMediaTab({ onOpenPicker, query = '' }) {
  const { onOpenMidiImport } = useXlethRootContext()
  const { showToast } = useToast()
  const [sources, setSources] = useState([])
  const [thumbnails, setThumbnails] = useState({})   // { [sourceId]: dataURL }
  const [importing, setImporting] = useState(false)
  const [contextMenu, setContextMenu] = useState(null) // { x, y, source }
  const [labelPickerMenu, setLabelPickerMenu] = useState(null) // { x, y, source }
  // Color Grade bulk apply: { fromSourceId, fromName, grade, preselected? } while its dialog is open.
  const [bulkApply, setBulkApply] = useState(null)
  // { frame, edit: null | { source, recipe } } while the dialog is open.
  const [generate, setGenerate] = useState(null)
  const [selectedId, setSelectedId] = useState(null)
  const autoPreview = useBrowserStore((s) => s.autoPreview)
  const prevSourceFiles = useRef(new Map()) // id -> the file its thumbnail is of
  const sourceRequestId = useRef(0)
  const projectGeneration = useRef(0)

  // ── Fetch sources from engine ─────────────────────────────────────────────
  const fetchSources = useCallback(async () => {
    try {
      const srcs = await window.xleth?.timeline?.getSources()
      if (Array.isArray(srcs)) {
        // Normalize fileName → name so all UI components can use source.name
        return srcs.map(s => ({ ...s, name: s.name ?? s.fileName }))
      }
    } catch (e) {
      console.error('[Browser] Error fetching sources:', e)
    }
    return null
  }, [])

  // ── Fetch thumbnail for a source ──────────────────────────────────────────
  const fetchThumbnail = useCallback(async (source, generation = projectGeneration.current) => {
    if (!source.filePath) return
    try {
      const dataUrl = await window.xleth?.project?.getSourceThumbnail(source.filePath, source.duration)
      if (dataUrl && generation === projectGeneration.current) {
        setThumbnails(prev => ({ ...prev, [source.id]: dataUrl }))
      }
    } catch (e) {
      console.error(`[Browser] Thumbnail error for id=${source.id}:`, e)
    }
  }, [])

  // ── Initial load ──────────────────────────────────────────────────────────
  const refreshSources = useCallback(async ({ resetProject = false } = {}) => {
    if (resetProject) {
      projectGeneration.current += 1
      prevSourceFiles.current.clear()
      setThumbnails({})
    }

    const requestId = ++sourceRequestId.current
    const generation = projectGeneration.current
    const srcs = await fetchSources()
    if (!srcs || requestId !== sourceRequestId.current) return null

    setSources(srcs)
    const currentIds = new Set(srcs.map(s => String(s.id)))
    // A source that is gone can come back (undo): its still is fetched again then.
    for (const id of prevSourceFiles.current.keys()) {
      if (!currentIds.has(String(id))) prevSourceFiles.current.delete(id)
    }
    setThumbnails(prev => Object.fromEntries(
      Object.entries(prev).filter(([id]) => currentIds.has(id))
    ))

    for (const source of srcs) {
      // New, or relinked to another file (an edited text, a found file).
      if (prevSourceFiles.current.get(source.id) !== source.filePath) {
        prevSourceFiles.current.set(source.id, source.filePath)
        if (source.hasVideo !== false) fetchThumbnail(source, generation)
      }
    }
    return srcs
  }, [fetchSources, fetchThumbnail])

  // Refresh while this tab remains mounted; switching tabs must not be required.
  useEffect(() => {
    refreshSources()
    const onSourcesChanged = () => refreshSources()
    const offProjectLoaded = window.xleth?.onProjectLoaded?.(
      () => refreshSources({ resetProject: true })
    )
    timelineEvents.addEventListener('timeline-sources-changed', onSourcesChanged)
    return () => {
      sourceRequestId.current += 1
      offProjectLoaded?.()
      timelineEvents.removeEventListener('timeline-sources-changed', onSourcesChanged)
    }
  }, [refreshSources])

  // ── Import via dialog ─────────────────────────────────────────────────────
  const handleImportDialog = useCallback(async () => {
    if (importing) return
    setImporting(true)

    try {
      const picked = await openFilePicker({
        mode: 'openFiles',
        title: 'Import Sources',
        subtitle: 'Choose audio, video or image files to add to the current project.',
        actionLabel: 'Import',
        filters: SOURCE_IMPORT_FILTERS,
        legacyPicker: () => window.xleth?.project?.openImportDialog(),
      })
      const filePaths = getPickerPaths(picked)
      if (filePaths.length === 0) {
        return
      }
      await importFiles(filePaths)
    } catch (e) {
      console.error('[Browser] Import error:', e)
    } finally {
      setImporting(false)
    }
  }, [importing])

  // ── Import via drop ───────────────────────────────────────────────────────
  const handleFilesDropped = useCallback(async (filePaths) => {
    if (importing) return
    setImporting(true)
    try {
      await importFiles(filePaths)
    } catch (e) {
      console.error('[Browser] Drop import error:', e)
    } finally {
      setImporting(false)
    }
  }, [importing])

  // ── Shared import logic ───────────────────────────────────────────────────
  async function importFiles(filePaths) {
    let didImport = false

    for (const fp of filePaths) {
      const name = fp.replace(/^.*[\\/]/, '')

      try {
        const project = window.xleth?.project
        const sourceId = await project?.importSource(await project.prepareImport(fp))
        if (!Number.isFinite(sourceId) || sourceId < 0) {
          throw new Error('Engine rejected the media file.')
        }
        didImport = true
      } catch (e) {
        console.error(`[Browser] Error importing ${name}:`, e)
        showToast(`Import failed: ${name} (${e?.message || 'unknown error'})`, 'error')
      }
    }

    if (!didImport) return

    // Refresh sources list after all imports
    const srcs = await refreshSources()
    if (srcs) {
      timelineEvents.dispatchEvent(new Event('timeline-sources-changed'))
    }
  }

  // ── New solid colour / gradient / text source, or an edited text ─────────
  const openGenerated = useCallback(async (edit = null) => {
    let layout = null
    try { layout = await window.xleth?.timeline?.getGridLayout?.() } catch {}
    setGenerate({ edit, frame: { width: layout?.canvasWidth || 1920, height: layout?.canvasHeight || 1080 } })
  }, [])

  const handleCreateGenerated = useCallback(async (spec) => {
    const edited = generate?.edit?.source
    setImporting(true)
    try {
      const project = window.xleth?.project
      if (spec.kind !== 'text') {
        await importFiles([await project?.createGeneratedMedia(spec)])
      } else {
        const { recipe, width, height } = spec
        const pixels = await renderText(recipe, width, height)
        const filePath = await project.createTextMedia({ recipe, width, height, pixels })
        if (!edited) {
          await importFiles([filePath])
        } else if (filePath !== edited.filePath) {
          // The same source on a new file, so every clip of it follows.
          if (!(await project.relinkSource(edited.id, filePath))) throw new Error('Engine rejected the new picture.')
          await refreshSources()
          timelineEvents.dispatchEvent(new Event('timeline-sources-changed'))
          timelineEvents.dispatchEvent(new CustomEvent('timeline-regions-changed', { detail: { keepAudio: true } }))
        }
      }
      setGenerate(null)
    } catch (e) {
      console.error('[Browser] Generated source error:', e)
      const what = spec.kind === 'text' ? 'text' : 'colour source'
      showToast(`Could not ${edited ? 'save' : 'make'} the ${what} (${e?.message || 'unknown error'})`, 'error')
    } finally {
      setImporting(false)
    }
  }, [showToast, generate, refreshSources])

  // A copy is a source of its own: editing one writes a new file for it only.
  const duplicateText = useCallback(async (source) => {
    setImporting(true)
    try {
      await importFiles([source.filePath])
    } finally {
      setImporting(false)
    }
  }, [refreshSources])

  // ── Poll while any source is still transcoding ─────────────────────────────
  useEffect(() => {
    const anyTranscoding = sources.some(s => !s.proxyReady)
    if (!anyTranscoding) return

    const interval = setInterval(async () => {
      const updated = await window.xleth?.timeline?.getSources()
      if (Array.isArray(updated)) {
        const normalized = updated.map(s => ({ ...s, name: s.name ?? s.fileName }))
        setSources(normalized)
        if (normalized.every(s => s.proxyReady)) clearInterval(interval)
      }
    }, 2000)

    return () => clearInterval(interval)
  }, [sources])

  // ── Context menu ──────────────────────────────────────────────────────────
  const handleContextMenu = useCallback(async (e, source) => {
    e.preventDefault()
    const at = { x: e.clientX, y: e.clientY, source }
    setContextMenu({ ...at, recipe: await textRecipeOf(source) })
  }, [])

  const closeContextMenu = useCallback(() => {
    setContextMenu(null)
  }, [])

  const closeLabelPicker = useCallback(() => {
    setLabelPickerMenu(null)
  }, [])

  const contextMenuItems = contextMenu ? [
    {
      label: 'Reveal in Explorer',
      icon: IcFolderOpen,
      onClick: () => {
        window.xleth?.shell?.showItemInFolder(contextMenu.source.filePath)
      },
    },
    ...(contextMenu.recipe ? [
      {
        label: 'Edit text…',
        icon: IcPencil,
        onClick: () => openGenerated({ source: contextMenu.source, recipe: contextMenu.recipe }),
      },
      { label: 'Duplicate text', icon: IcCopy, onClick: () => duplicateText(contextMenu.source) },
    ] : []),
    // A still is dragged onto a track as it is: no samples, no proxy.
    ...(isStillSource(contextMenu.source) ? [] : [
      {
        label: 'Import as Sample',
        icon: SamplerIcon,
        onClick: () => {
          // Open label picker as a second context menu at the same position
          setLabelPickerMenu({ x: contextMenu.x, y: contextMenu.y, source: contextMenu.source })
        },
      },
      {
        label: 'Re-transcode Proxy',
        icon: IcArrowsClockwise,
        onClick: () => {
          // Future: dedicated re-transcode endpoint
        },
      },
    ]),
    // ── Color Grade (only for sources with a picture) ─────────────────────
    ...(contextMenu.source.hasVideo !== false ? [
      { type: 'separator' },
      {
        label: 'Color Grade…',
        icon: IcPalette,
        onClick: () => {
          const s = contextMenu.source
          openColorGrade({ level: 'source', id: s.id }, {
            name: s.name, stack: { source: { id: s.id, name: s.name } },
          })
        },
      },
      {
        label: 'Apply This Grade to Other Sources…',
        icon: IcPalette,
        onClick: async () => {
          const s = contextMenu.source
          const res = await getGrade({ level: 'source', id: s.id })
          if (res?.grade) setBulkApply({ fromSourceId: s.id, fromName: s.name, grade: res.grade })
        },
      },
      {
        label: 'Auto Grade Sources…',
        icon: IcWand,
        onClick: () => {
          // Each ticked source is analysed on its own; this one starts ticked.
          setBulkApply({ fromSourceId: null, fromName: '', grade: null, preselected: [contextMenu.source.id] })
        },
      },
    ] : []),
    { type: 'separator' },
    {
      label: 'Remove',
      icon: IcTrash,
      danger: true,
      onClick: async () => {
        const { id, name } = contextMenu.source
        try {
          const project = window.xleth.project
          const usage = await project.getSourceUsage(id)
          // The one sample a placed still has is never shown as a sample, so it is not
          // counted; if nothing else uses the still, that sample just goes with it.
          const shown = isStillSource(contextMenu.source) ? { ...usage, samples: 0 } : usage
          const inUse = shown.samples + shown.clips + shown.patterns > 0
          const answer = !inUse || await showConfirm({
            title: 'Remove media in use',
            text: sourceUsageText(name, shown),
            confirmLabel: 'Remove everything',
            altLabel: 'Media only',
          })
          if (!answer) return
          await project.removeSource(id, answer === true)
        } catch (e) {
          console.error(`[Browser] Engine removeSource failed: id=${id}`, e)
          showToast(`Could not remove "${name}": ${e?.message ?? e}`, 'error')
          return
        }
        // It can change the samples, clips and patterns too: every panel reads again,
        // this one included.
        announceHistoryStep()
      },
    },
  ] : []

  // Label picker items for "Import as Sample"
  const labelPickerItems = labelPickerMenu ? [
    ...[...DEFAULT_LABELS, ...loadCustomLabels()].map(label => ({
      label,
      icon: <span className={styles.swatch} style={{ background: labelColor(label) }} />,
      onClick: async () => {
        const src = labelPickerMenu.source
        const region = {
          sourceId:  src.id,
          startTime: 0,
          endTime:   src.duration || 0,
          label,
          name:      `${label} 1`,
        }
        try {
          await window.xleth?.timeline?.addRegion(region)
          timelineEvents.dispatchEvent(new Event('timeline-regions-changed'))
        } catch (e) {
          console.warn('[Browser] addRegion failed:', e.message)
        }
      },
    })),
  ] : []

  // ── Selection + preview ───────────────────────────────────────────────────
  // Selecting an audio-only source plays it through the shared preview path when
  // Auto-preview is on. A video source shows its still in the strip below and
  // previews its sound from the strip's play button.
  const handleSelect = useCallback(async (source) => {
    setSelectedId(source.id)
    if (!autoPreview || source.hasVideo !== false) return
    startPreview({
      region: previewRegionFor(source),
      sourceFilePath: source.filePath,
      mediaPort: await getMediaPort(),
    })
  }, [autoPreview])

  // Double-click / Enter on a still: a text opens its editor.
  const handleOpenStill = useCallback(async (source) => {
    handleSelect(source)
    const recipe = await textRecipeOf(source)
    if (recipe) openGenerated({ source, recipe })
  }, [handleSelect, openGenerated])

  const visibleSources = useMemo(() => {
    const q = query.trim().toLowerCase()
    return q ? sources.filter(s => String(s.name || '').toLowerCase().includes(q)) : sources
  }, [sources, query])

  const selected = sources.find(s => s.id === selectedId) || null

  // ── Render ────────────────────────────────────────────────────────────────
  return (
    <ImportDropZone
      onFilesDropped={handleFilesDropped}
      onMidiFileDropped={(fp) => onOpenMidiImport?.(fp)}
      disabled={importing}
    >
      <div className={styles.tab}>
        {/* ── List header ─────────────────────────────────────────────── */}
        <div className={styles.listHeader}>
          <span className={styles.listTitle}>Sources</span>
          <span className={styles.count}>{sources.length}</span>
          <span className={styles.spacer} />
          <IconButton
            size="sm"
            label="Import MIDI or FL Studio project"
            hint="Import a MIDI file or an FL Studio project (.flp) into patterns"
            hintMods="or drop a .mid / .flp on the list"
            onClick={() => onOpenMidiImport?.()}
          >
            <PianoRollIcon size={14} aria-hidden="true" />
          </IconButton>
          <IconButton
            size="sm"
            label="Import media"
            hint="Import audio, video, image or GIF files into this project"
            hintMods="Ctrl+I · or drop files on the list"
            onClick={handleImportDialog}
            disabled={importing}
          >
            <IcPlus size={14} aria-hidden="true" />
          </IconButton>
          <IconButton
            size="sm"
            label="New colour source"
            hint="Add a solid colour, gradient or text you can place like any video"
            onClick={() => openGenerated()}
            disabled={importing}
          >
            <IcPaintBrush size={14} aria-hidden="true" />
          </IconButton>
        </div>

        {/* ── Source list or empty state ──────────────────────────────── */}
        <div
          className={styles.list}
          role="listbox"
          aria-label="Project media"
          onKeyDown={moveRowFocus}
        >
          {sources.length === 0 ? (
            <EmptyState
              message="No media. Import audio, video or images, or drop files on this list."
              actionLabel="Import media"
              onAction={handleImportDialog}
            />
          ) : visibleSources.length === 0 ? (
            <EmptyState message={`No media matches "${query.trim()}".`} />
          ) : (
            visibleSources.map(source => (
              <SourceCard
                key={source.id}
                source={source}
                selected={source.id === selectedId}
                onSelect={handleSelect}
                onContextMenu={(e) => handleContextMenu(e, source)}
                onDoubleClick={onOpenPicker || null}
                onOpenStill={handleOpenStill}
              />
            ))
          )}
        </div>

        {/* ── Selection strip ─────────────────────────────────────────── */}
        {selected && (
          <SelectionStrip source={selected} thumbnail={thumbnails[selected.id] || null} />
        )}

        {/* ── Color Grade: bulk apply / Auto across sources ───────────── */}
        {bulkApply && (
          <BulkApplyDialog
            fromSourceId={bulkApply.fromSourceId}
            fromName={bulkApply.fromName}
            grade={bulkApply.grade}
            preselected={bulkApply.preselected ?? null}
            onClose={() => setBulkApply(null)}
          />
        )}

        {generate && (
          <GeneratedMediaDialog
            busy={importing}
            frame={generate.frame}
            edit={generate.edit}
            onCreate={handleCreateGenerated}
            onClose={() => setGenerate(null)}
          />
        )}

        {/* ── Context menu ────────────────────────────────────────────── */}
        {contextMenu && (
          <ContextMenu
            x={contextMenu.x}
            y={contextMenu.y}
            items={contextMenuItems}
            onClose={closeContextMenu}
          />
        )}

        {/* ── Label picker (for "Import as Sample") ──────────────────── */}
        {labelPickerMenu && (
          <ContextMenu
            x={labelPickerMenu.x}
            y={labelPickerMenu.y}
            items={labelPickerItems}
            onClose={closeLabelPicker}
          />
        )}
      </div>
    </ImportDropZone>
  )
}

/**
 * What the selected source is, under the list: its still (when it has picture),
 * resolution, frame rate, length, proxy state and a play/stop for its sound. A
 * ruled strip in the panel's own flow, not a card.
 */
function SelectionStrip({ source, thumbnail }) {
  const isVideo = source.hasVideo !== false
  const still = isStillSource(source)
  const playing = useSyncExternalStore(subscribePreview, getActivePreviewId) === `source-${source.id}`
  const facts = [
    isVideo && source.width ? `${source.width}×${source.height}` : null,
    still ? 'Still image' : isVideo && source.fps ? `${Math.round(source.fps)} fps` : null,
    still ? null : formatClock(source.duration || 0),
  ].filter(Boolean).join(' · ')

  const toggle = async () => {
    togglePreview({
      region: previewRegionFor(source),
      sourceFilePath: source.filePath,
      mediaPort: await getMediaPort(),
    })
  }

  return (
    <div className={styles.strip}>
      {isVideo && (
        <div className={styles.stripThumb}>
          {thumbnail
            ? <img src={thumbnail} alt={`Still from ${source.name}`} draggable={false} />
            : <span className={styles.stripThumbEmpty}>No still</span>}
        </div>
      )}
      <div className={styles.stripInfo}>
        <span className={styles.stripName} title={source.filePath}>{source.name}</span>
        <span className={styles.stripFacts}>{facts}</span>
        {still ? (
          <span className={styles.stripFacts}>Drag onto a track to place it</span>
        ) : (
          <span className={styles.stripFacts} data-state={source.proxyReady ? 'ready' : 'pending'}>
            {source.proxyReady ? 'Proxy ready' : 'Transcoding proxy…'}
          </span>
        )}
      </div>
      {isVideo && (
        <IconButton
          size="sm"
          label="Color grade"
          hint="Open this source's color grade: fix the footage once, and every clip and sample cut from it gets the fix"
          onClick={() => openColorGrade({ level: 'source', id: source.id }, {
            name: source.name, stack: { source: { id: source.id, name: source.name } },
          })}
        >
          <IcPalette size={14} aria-hidden="true" />
        </IconButton>
      )}
      {!still && <IconButton
        size="sm"
        label={playing ? 'Stop preview' : 'Preview sound'}
        pressed={playing}
        hint="Play this source's audio"
        onClick={toggle}
      >
        {playing ? <IcStopFill size={14} aria-hidden="true" /> : <IcPlay size={14} aria-hidden="true" />}
      </IconButton>}
    </div>
  )
}
