import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import { EmptyState } from '../../../ui-kit'
import useMixerStore from '../../../stores/mixerStore.js'
import TrackContextMenu from '../../timeline/TrackContextMenu.jsx'
import useTrackIdentityColors from '../../inspector/useTrackIdentityColors.js'
import ChainHead, { ChainRail } from '../ChainHead.jsx'
import DeviceOrderStrip, { altArrowStep } from '../DeviceOrderStrip.jsx'
import chainStyles from '../DeviceChain.module.css'
import VideoChainDevice, { chainDeviceKey } from './VideoChainDevice.jsx'
import NoteDevice, { noteDeviceKey } from './NoteDevice.jsx'
import useVideoTracks from './useVideoTracks.js'
import useVideoDeviceStore from './videoDeviceStore.js'
import {
  CHAIN_PICKER, NOTE_DEVICES, chainName, noteDeviceActive,
} from './videoFxCatalog.js'
import { addChainEffect, moveChainEffect, setNoteDeviceEnabled } from './videoFxWrites.js'
import styles from './VideoDeviceChain.module.css'

const DRAG_THRESHOLD_PX = 4
const EMPTY = []
// What the Video lane processes, printed in its rail (see the scope note on VideoDeviceChain).
const SCOPE = 'This track’s picture'
const SCOPE_HINT = 'Every clip and note this track shows passes through this chain. Per-note devices restart on each note or clip the track plays.'
const PER_NOTE_HINT = 'Per-note devices restart on each note or clip this track plays. Their order is fixed.'

/** Index the dragged device should take, from the pointer x and the other devices' centres. */
export function chainIndexForPointer(clientX, rects, draggedIndex) {
  let index = 0
  rects.forEach((r, i) => {
    if (i === draggedIndex) return
    if (clientX > r.left + r.width / 2) index += 1
  })
  return index
}

/** The per-note devices this track shows: in use, or added this session. Fixed order. */
export function visibleNoteDevices(track, shownIds = EMPTY) {
  if (!track) return []
  const pattern = track.type === 'Pattern'
  return NOTE_DEVICES.filter((d) => (!d.patternOnly || pattern)
    && (noteDeviceActive(track, d.id) || shownIds.includes(d.id)))
}

/** Add-menu items: the same grammar (and component) as the audio chain's picker. */
export function buildVideoPickerItems({ track, chain, shownIds, onAddNote, onAddChain }) {
  const pattern = track?.type === 'Pattern'
  const notes = NOTE_DEVICES.filter((d) => !d.patternOnly || pattern)
  const present = new Set(visibleNoteDevices(track, shownIds).map((d) => d.id))
  return [
    {
      label: `Per note (${notes.length})`,
      submenu: notes.map((d) => ({
        label: d.name,
        checked: present.has(d.id),
        disabled: present.has(d.id),
        onClick: () => onAddNote(d.id),
      })),
    },
    {
      label: `Chain (${CHAIN_PICKER.length})`,
      submenu: CHAIN_PICKER.map((type) => ({
        label: chainName(type),
        checked: chain.some((fx) => fx.type === type),
        onClick: () => onAddChain(type),
      })),
    },
  ]
}

/**
 * The Video view of the Devices tab: the selected track's picture as devices.
 * First the pinned per-note group (configs the engine evaluates per triggered
 * note, in a fixed order: no reorder exists for them), then the visual effect
 * chain in its evaluation order, then the drop zone. Reorder = drag a chain
 * device by its name: local preview, ONE setTrackVisualEffectChainOrder on drop.
 *
 * Scope, as the engine has it (FrameCollector.cpp): the chain belongs to the TRACK and every
 * frame the track shows passes through it (there is no per-clip or per-note chain); the
 * per-note devices are track settings that restart on each note or clip the track plays.
 *
 * orderSlot: an element to draw the rail into (owner, scope, Fold all, order strip: the Devices
 * panel's pinned lane rail); undefined = draw it inline above the chain; null = not mounted yet.
 */
export default function VideoDeviceChain({ orderSlot }) {
  const selectedChainKey = useMixerStore((s) => s.selectedChainKey)
  const key = selectedChainKey ?? 'master'
  const master = key === 'master'
  const trackId = master ? null : Number(key)

  const { tracks, loaded } = useVideoTracks()
  const identity = useTrackIdentityColors(tracks)
  const track = useMemo(() => tracks.find((t) => t.id === trackId) ?? null, [tracks, trackId])
  const chain = track?.visualEffectChain ?? EMPTY
  const shownIds = useVideoDeviceStore((s) => (trackId == null ? EMPTY : s.shown[trackId] ?? EMPTY))
  const showNoteDevice = useVideoDeviceStore((s) => s.showNoteDevice)

  const [dragOrder, setDragOrder] = useState(null) // array of original indices
  const [menuPos, setMenuPos] = useState(null)
  const dragRef = useRef(null)
  const rowRef = useRef(null)
  const stripRef = useRef(null)
  const suppressClickRef = useRef(false)
  const noteDevices = visibleNoteDevices(track, shownIds)

  // A chain refetch while dragging (another surface wrote) ends the preview.
  useEffect(() => { setDragOrder(null) }, [chain])

  // One device to scroll into view and outline until the next press in the chain: its chip was
  // clicked, or it was just added (its slot only exists once the refetch lands, hence the counts).
  // Each request scrolls once.
  const [reveal, setReveal] = useState(null) // { slot: 'note:<id>' | 'chain:<index>' }
  const scrolledRef = useRef(null)
  useEffect(() => { setReveal(null) }, [trackId])
  useEffect(() => {
    if (!reveal || scrolledRef.current === reveal) return
    const el = rowRef.current?.querySelector(`[data-video-slot="${reveal.slot}"]`)
    if (!el) return
    scrolledRef.current = reveal
    el.scrollIntoView?.({ inline: 'nearest', block: 'nearest' })
  }, [reveal, chain.length, noteDevices.length])

  const onPointerMove = useCallback((e) => {
    const d = dragRef.current
    if (!d) return
    if (!d.active) {
      if (Math.abs(e.clientX - d.startX) < DRAG_THRESHOLD_PX) return
      d.active = true
      document.body.style.cursor = 'var(--cursor-grabbing)'
      // Redraw now, so the dragged device is outlined before it has passed a neighbour.
      setDragOrder((prev) => prev ?? Array.from({ length: d.length }, (_, i) => i))
    }
    const els = Array.from(d.scope.current?.querySelectorAll(`[${d.attr}]`) ?? [])
    const rects = els.map((el) => el.getBoundingClientRect())
    const draggedSlot = els.findIndex((el) => el.getAttribute(d.attr) === String(d.fromIndex))
    const to = chainIndexForPointer(e.clientX, rects, draggedSlot)
    if (to === d.toIndex) return
    d.toIndex = to
    const order = Array.from({ length: d.length }, (_, i) => i)
    const [moved] = order.splice(d.fromIndex, 1)
    order.splice(to, 0, moved)
    setDragOrder(order)
  }, [])

  const endDrag = useCallback(() => {
    const d = dragRef.current
    dragRef.current = null
    document.removeEventListener('pointermove', onPointerMove)
    document.removeEventListener('pointerup', endDrag)
    document.removeEventListener('pointercancel', endDrag)
    document.body.style.cursor = ''
    setDragOrder(null)
    if (d?.active) {
      // The click that follows a chip drag must not also scroll to the device.
      suppressClickRef.current = true
      setTimeout(() => { suppressClickRef.current = false }, 0)
    }
    if (d?.active && d.toIndex !== d.fromIndex) moveChainEffect(d.trackId, d.length, d.fromIndex, d.toIndex)
  }, [onPointerMove])

  useEffect(() => () => {
    document.removeEventListener('pointermove', onPointerMove)
    document.removeEventListener('pointerup', endDrag)
    document.removeEventListener('pointercancel', endDrag)
  }, [onPointerMove, endDrag])

  // scope + attr = what is measured while dragging: the device slots of the row, or the chips of the strip.
  const startDrag = (index, scope = rowRef, attr = 'data-video-chain-index') => (e) => {
    if (e.button !== 0 || !track) return
    dragRef.current = {
      trackId: track.id, fromIndex: index, toIndex: index, length: chain.length, startX: e.clientX, active: false, scope, attr,
    }
    document.addEventListener('pointermove', onPointerMove)
    document.addEventListener('pointerup', endDrag)
    document.addEventListener('pointercancel', endDrag)
  }

  // Alt+Left/Right moves the focused chain device (or its chip) one place, as in the Audio lane.
  const moveByKey = (index) => (e) => {
    const step = altArrowStep(e)
    const to = index + step
    if (!step || !track || to < 0 || to >= chain.length) return
    moveChainEffect(track.id, chain.length, index, to)
  }

  const onAddChain = useCallback(async (type) => {
    if (!track) return
    if (chain.some((fx) => fx.type === type)
      && !window.confirm(`This track already has a ${chainName(type)}. Add another?`)) return
    setReveal({ slot: `chain:${chain.length}` }) // the engine appends: the new entry takes this index
    await addChainEffect(track.id, type)
  }, [track, chain])

  const onAddNote = useCallback(async (id) => {
    if (!track) return
    showNoteDevice(track.id, id)
    setReveal({ slot: `note:${id}` })
    await setNoteDeviceEnabled(track, id, true)
  }, [track, showNoteDevice])

  const menuItems = useMemo(
    () => buildVideoPickerItems({ track, chain, shownIds, onAddNote, onAddChain }),
    [track, chain, shownIds, onAddNote, onAddChain],
  )

  const name = master ? 'Master' : (track?.name ?? `Track ${key}`)
  const identityColor = master ? undefined : identity[trackId]

  const order = dragOrder ?? chain.map((_, i) => i)
  // The lane's overview: the per-note devices (fixed order, click to show), then the chain
  // (click to show, drag or Alt+Arrow to reorder).
  const stripItems = track ? [
    ...noteDevices.map((d) => ({
      key: `note:${d.id}`,
      name: d.name,
      bypassed: !noteDeviceActive(track, d.id),
      onClick: () => setReveal({ slot: `note:${d.id}` }),
    })),
    ...order.filter((index) => chain[index]).map((index) => ({
      key: `chain:${index}:${chain[index].type}`,
      name: chainName(chain[index].type),
      bypassed: !!chain[index].bypassed,
      dragging: !!dragRef.current?.active && dragRef.current.fromIndex === index,
      attrs: { 'data-video-chip-index': index },
      onClick: () => { if (!suppressClickRef.current) setReveal({ slot: `chain:${index}` }) },
      onPointerDown: startDrag(index, stripRef, 'data-video-chip-index'),
      onKeyDown: moveByKey(index),
    })),
  ] : EMPTY
  const rail = (
    <ChainRail
      name={name}
      identityColor={identityColor}
      scope={track ? SCOPE : undefined}
      scopeHint={SCOPE_HINT}
      foldKeys={track ? [
        ...noteDevices.map((d) => noteDeviceKey(track.id, d.id)),
        ...chain.map((_, index) => chainDeviceKey(track.id, index)),
      ] : EMPTY}
    >
      {stripItems.length > 1 ? <DeviceOrderStrip items={stripItems} stripRef={stripRef} label="Video device order" /> : null}
    </ChainRail>
  )
  const railOut = orderSlot === undefined ? rail : (orderSlot ? createPortal(rail, orderSlot) : null)

  if (master || !track) {
    return (
      <div className={chainStyles.scroller} data-testid="xleth-video-chain">
        {railOut}
        <div className={chainStyles.row}>
          <ChainHead name={name} identityColor={identityColor} />
          <div className={styles.empty}>
            <EmptyState
              message={master
                ? 'Master has no picture. Select a track to see its video effects.'
                : (loaded ? 'This track no longer exists.' : 'Loading track…')}
            />
          </div>
        </div>
      </div>
    )
  }

  return (
    <div className={chainStyles.scroller} data-testid="xleth-video-chain" aria-label={`${name} video devices`} role="list">
      {railOut}
      <div className={chainStyles.row} ref={rowRef} onPointerDownCapture={reveal ? () => setReveal(null) : undefined}>
        <ChainHead name={name} identityColor={identityColor} />

        {noteDevices.length > 0 ? (
          <div className={styles.group} role="group" aria-label="Per note" data-testid="xleth-video-note-group">
            <span className={styles.groupLabel} aria-hidden="true" data-hint={PER_NOTE_HINT}>Per note</span>
            {noteDevices.map((d) => (
              <div
                key={d.id}
                role="listitem"
                className={chainStyles.slot}
                data-video-note={d.id}
                data-video-slot={`note:${d.id}`}
                data-revealed={reveal?.slot === `note:${d.id}` ? true : undefined}
              >
                <NoteDevice track={track} id={d.id} identityColor={identityColor} />
              </div>
            ))}
          </div>
        ) : null}


        {order.map((index, pos) => {
          const fx = chain[index]
          if (!fx) return null
          const last = chain.length - 1
          const moveItems = [
            { label: 'Move left', disabled: pos === 0, onSelect: () => moveChainEffect(track.id, chain.length, index, index - 1) },
            { label: 'Move right', disabled: pos === last, onSelect: () => moveChainEffect(track.id, chain.length, index, index + 1) },
            { label: 'Move to start', disabled: pos === 0, onSelect: () => moveChainEffect(track.id, chain.length, index, 0) },
            { label: 'Move to end', disabled: pos === last, onSelect: () => moveChainEffect(track.id, chain.length, index, last) },
          ]
          return (
            <div
              key={`${index}:${fx.type}`}
              role="listitem"
              className={chainStyles.slot}
              data-video-chain-index={index}
              data-video-slot={`chain:${index}`}
              data-dragging={dragRef.current?.active && dragRef.current.fromIndex === index ? true : undefined}
              data-revealed={reveal?.slot === `chain:${index}` ? true : undefined}
              onKeyDown={moveByKey(index)}
            >
              <VideoChainDevice
                track={track}
                fx={fx}
                index={index}
                identityColor={identityColor}
                dragHandleProps={{ onPointerDown: startDrag(index) }}
                moveItems={moveItems}
              />
            </div>
          )
        })}

        <button
          type="button"
          className={chainStyles.drop}
          data-hint={`Add a video effect to ${name}`}
          onClick={(e) => {
            const rect = e.currentTarget.getBoundingClientRect()
            setMenuPos((p) => (p ? null : { x: rect.left + 8, y: rect.top + 8 }))
          }}
        >
          {stripItems.length === 0 ? `No video effects on ${name} yet. Click to add one.` : 'Add video effect'}
        </button>
      </div>
      {menuPos ? (
        <TrackContextMenu
          x={menuPos.x}
          y={menuPos.y}
          items={menuItems}
          onClose={() => setMenuPos(null)}
          menuClassName="effect-chain-add-menu"
          submenuClassName="effect-chain-add-submenu"
        />
      ) : null}
    </div>
  )
}
