import { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { IconButton } from '../../ui-kit'
import useTrackIdentityColors from '../inspector/useTrackIdentityColors.js'
import styles from './VideoTrackList.module.css'
import { timelineEvents } from '../../timelineEvents.js'
import useInspectorStore, { revealInspector, selectedTrackIdOf } from '../../stores/useInspectorStore.js'
import TrackContextMenu from './TrackContextMenu.jsx'
import {
  partitionAndSortTracks,
  buildPlacementMenuItems,
  commitReorder,
  placeTrack,
} from './trackPlacement.js'
import {
  HOLD_THRESHOLD_PRESETS,
  getHoldThresholdBeats,
  formatHoldThreshold,
} from './holdLastFrame.js'
import { iconComponent } from '../../ui-kit/icons'
import { isTrailClone } from '../../clones/cloneModel.js'

const IcDotsSixVertical = iconComponent('dots-six-vertical')
const IcSlidersHorizontal = iconComponent('sliders-horizontal')
const IcPlus = iconComponent('plus')

const notifyTracks = () => timelineEvents.dispatchEvent(new Event('timeline-tracks-changed'))

/**
 * Flat, drag-reorderable list of EVERY track in the project, sorted by real
 * compositing zOrder. Rows visually echo the Audio-tab TrackHeader (color stripe
 * + name). The tracks in the video form the ordered layer stack (frontmost at
 * the top); the others sit in a clearly-separated section below, each with a +
 * that adds it to the video. A click selects the layer on the picture.
 *
 * Reorder is drag-buffered locally and committed once on drop via
 * setPlacementZOrder (never setTrackOrder). Right-click opens the shared
 * TrackContextMenu with the video-relevant items + add to / remove from video.
 *
 * Props:
 *   tracks – array of track objects (getTracks order)
 *   layout – current layout (its fullscreenLayers are the layers)
 *   identity – optional { [trackId]: hex } identity colours (computed here if absent)
 *
 * The vtl-* class names are test/hook names only; styling is the CSS module.
 */
export default function VideoTrackList({ tracks = [], layout, identity: identityProp, compact = false }) {
  const ownIdentity = useTrackIdentityColors(identityProp ? null : tracks)
  const identity = identityProp ?? ownIdentity
  // Edit = select the track in the arrangement and show it in the Inspector.
  const requestTrackSelection = useInspectorStore((s) => s.requestTrackSelection)
  const selectedTrack = useInspectorStore((s) => selectedTrackIdOf(s.selection))
  const openTrackVideoProperties = useCallback((trackId) => {
    requestTrackSelection(trackId)
    revealInspector()
  }, [requestTrackSelection])

  const [menu, setMenu] = useState(null) // { track, x, y }

  // A Trail clone has no layer of its own (it always draws under its source,
  // docs/XLETH_CLONE_SPEC.md), so it is neither listed nor placeable here. A Voice
  // clone owns a layer like any track.
  const { placed, unplaced } = useMemo(
    () => partitionAndSortTracks((tracks ?? []).filter((t) => !isTrailClone(t)), layout),
    [tracks, layout]
  )

  // ── Drag-reorder (EffectChainPanel / TrackFlipSection pattern) ─────────────
  // Pointer-driven, local preview only, single IPC commit on mouseup. Buffers
  // the intermediate order in `dragOrder`; commits fresh zOrders on drop.
  const dragRef = useRef(null)            // { id, currentIdx }
  const [dragOrder, setDragOrder] = useState(null) // ephemeral placed[] preview
  const displayPlaced = dragOrder ?? placed

  useEffect(() => {
    const onUp = () => {
      if (!dragRef.current) return
      const order = dragRef.current.order
      dragRef.current = null
      document.body.style.cursor = ''
      setDragOrder(null)
      if (!order) return
      const orderedIds = order.map(e => e.track.id)
      commitReorder(orderedIds, layout)
    }
    document.addEventListener('mouseup', onUp)
    return () => document.removeEventListener('mouseup', onUp)
  }, [layout])

  const handleDragStart = useCallback((id, idx, e) => {
    if (placed.length < 2) return
    e.preventDefault()
    const start = [...placed]
    dragRef.current = { id, currentIdx: idx, order: start }
    setDragOrder(start)
    document.body.style.cursor = 'grabbing'
  }, [placed])

  const handleDragOver = useCallback((toIdx) => {
    if (!dragRef.current) return
    if (toIdx === dragRef.current.currentIdx) return
    dragRef.current.currentIdx = toIdx
    setDragOrder(prev => {
      if (!prev) return prev
      const srcIdx = prev.findIndex(e => e.track.id === dragRef.current.id)
      if (srcIdx === -1) return prev
      const out = [...prev]
      const [moved] = out.splice(srcIdx, 1)
      out.splice(toIdx, 0, moved)
      dragRef.current.order = out
      return out
    })
  }, [])

  // ── Row context menu ───────────────────────────────────────────────────────
  const openMenu = useCallback((track, e) => {
    e.preventDefault()
    e.stopPropagation()
    setMenu({ track, x: e.clientX, y: e.clientY })
  }, [])

  const handleToggleHold = useCallback(async (track) => {
    try {
      await window.xleth?.timeline?.setVideoHoldLastFrame(track.id, !track.videoHoldLastFrame)
      console.log(`[VideoTabList] track ${track.id} videoHoldLastFrame → ${!track.videoHoldLastFrame}`)
      notifyTracks()
    } catch (err) {
      console.error('[VideoTabList] setVideoHoldLastFrame failed:', err)
    }
  }, [])

  const handleSetHoldThreshold = useCallback(async (track, beats) => {
    try {
      await window.xleth?.timeline?.setVideoHoldLastFrameThreshold(track.id, beats)
      console.log(`[VideoTabList] track ${track.id} videoHoldLastFrameThresholdBeats → ${
        beats < 0 ? 'unlimited' : beats}`)
      notifyTracks()
    } catch (err) {
      console.error('[VideoTabList] setVideoHoldLastFrameThreshold failed:', err)
    }
  }, [])

  const handleDeleteTrack = useCallback(async (track) => {
    try {
      await window.xleth?.timeline?.removeTrack(track.id)
      console.log(`[VideoTabList] track ${track.id} removed`)
      notifyTracks()
    } catch (err) {
      console.error('[VideoTabList] removeTrack failed:', err)
    }
  }, [])

  const menuItems = useMemo(() => {
    if (!menu?.track) return []
    const track = menu.track
    return [
      {
        label: 'Show in Inspector',
        checked: !!track.videoFlipConfig?.enabled,
        onClick: () => openTrackVideoProperties(track.id),
      },
      {
        label: 'Hold Last Frame',
        checked: !!track.videoHoldLastFrame,
        onClick: () => handleToggleHold(track),
      },
      {
        // Only the duration of an *enabled* hold; meaningless while it's off.
        label: `Hold Threshold: ${formatHoldThreshold(getHoldThresholdBeats(track))}`,
        disabled: !track.videoHoldLastFrame,
        submenu: HOLD_THRESHOLD_PRESETS.map(({ beats, label }) => ({
          label,
          checked: getHoldThresholdBeats(track) === beats,
          onClick: () => handleSetHoldThreshold(track, beats),
        })),
      },
      { type: 'separator' },
      ...buildPlacementMenuItems(track, layout),
      { type: 'separator' },
      { label: 'Delete Track', danger: true, onClick: () => handleDeleteTrack(track) },
    ]
  }, [menu, layout, openTrackVideoProperties, handleToggleHold, handleSetHoldThreshold, handleDeleteTrack])

  const renderRow = (track, placement, draggable, dragIdx) => {
    return (
      <div
        key={track.id}
        className={`vtl-row ${styles.row}`}
        style={{ '--track-color': identity[track.id] }}
        data-draggable={draggable || undefined}
        aria-current={selectedTrack === track.id ? 'true' : undefined}
        role="listitem"
        tabIndex={0}
        onMouseEnter={draggable ? () => handleDragOver(dragIdx) : undefined}
        onClick={() => requestTrackSelection(track.id)}
        onDoubleClick={() => openTrackVideoProperties(track.id)}
        onKeyDown={(e) => {
          if (e.key === 'Enter') openTrackVideoProperties(track.id)
        }}
        onContextMenu={(e) => openMenu(track, e)}
        data-hint={draggable
          ? `${track.name}: click to select it on the picture, double-click to show it in the Inspector, drag the grip to reorder.`
          : `${track.name}: not in the video. Press + to add it as a layer.`}
      >
        <span
          className={`vtl-row-handle ${styles.handle}`}
          data-disabled={draggable ? undefined : true}
          title={draggable ? 'Drag to reorder compositing order' : undefined}
          aria-hidden={draggable ? undefined : true}
          onMouseDown={draggable ? (e) => handleDragStart(track.id, dragIdx, e) : undefined}
        >
          <IcDotsSixVertical size={14} aria-hidden="true" />
        </span>
        <span className={`vtl-row-name ${styles.name}`} title={track.name}>{track.name}</span>
        {placement.kind === 'unplaced' && (
          <IconButton
            size="sm"
            className="vtl-row-add"
            label={`Add ${track.name} to the video`}
            onClick={(e) => {
              e.stopPropagation()
              placeTrack(track, layout)
            }}
          >
            <IcPlus aria-hidden="true" />
          </IconButton>
        )}
        <IconButton
          size="sm"
          className="vtl-row-edit"
          label={`Show ${track.name} in the Inspector`}
          onClick={(e) => {
            e.stopPropagation()
            openTrackVideoProperties(track.id)
          }}
        >
          <IcSlidersHorizontal aria-hidden="true" />
        </IconButton>
      </div>
    )
  }

  return (
    <div className={styles.root} data-compact={compact || undefined}>
      <div className={styles.listHeader}>
        <span className={styles.count}>{placed.length} {placed.length === 1 ? 'layer' : 'layers'}, frontmost first</span>
      </div>

      <div className={`vtl-list ${styles.list}`} role="list" aria-label="Placed video tracks">
        {displayPlaced.length === 0 && (
          <p className={styles.empty}>No layers yet. Add a track with +, or use Auto-arrange.</p>
        )}
        {displayPlaced.map((entry, idx) =>
          renderRow(entry.track, entry.placement, true, idx))}
      </div>

      {unplaced.length > 0 && (
        <>
          <div className={styles.listHeader}>
            <span>Not in the video</span>
            <span className={styles.count}>{unplaced.length}</span>
          </div>
          <div className={`vtl-list vtl-list--unplaced ${styles.list}`} role="list" aria-label="Unplaced tracks">
            {unplaced.map((track) =>
              renderRow(track, { kind: 'unplaced' }, false, -1))}
          </div>
        </>
      )}

      {menu && (
        <TrackContextMenu
          x={menu.x}
          y={menu.y}
          items={menuItems}
          onClose={() => setMenu(null)}
        />
      )}
    </div>
  )
}
