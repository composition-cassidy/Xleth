import React, { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { createPortal } from 'react-dom'
import { EmptyState, MotionDiv } from '../../ui-kit'
import useEffectChainStore, { resolveFxMode } from '../../stores/effectChainStore.js'
import useMixerStore from '../../stores/mixerStore.js'
import useVstStore from '../../stores/vstStore.js'
import { timelineEvents } from '../../timelineEvents.js'
import { getEffectChainRowKey, openFxGraphWorkspace } from '../mixer/EffectChainPanel.jsx'
import PluginBrowser from '../plugins/PluginBrowser.jsx'
import { pluginIdForPick } from '../../plugins/pickInsert.js'
import useTrackIdentityColors from '../inspector/useTrackIdentityColors.js'
import EffectDevice from './EffectDevice.jsx'
import ChainHead, { ChainRail } from './ChainHead.jsx'
import DeviceOrderStrip, { altArrowStep } from './DeviceOrderStrip.jsx'
import { deviceName } from './deviceNames.js'
import useDeviceRevealStore, { requestDeviceReveal } from './deviceRevealStore.js'
import { deviceKey } from './deviceUiStore.js'
import styles from './DeviceChain.module.css'

const EMPTY_CHAIN = []
const MAX_CHAIN = 100
const DRAG_THRESHOLD_PX = 4

/** Index the dragged device should take, from the pointer x and the other devices' centres. */
export function reorderIndexForPointer(clientX, rects, draggedIndex) {
  let index = 0
  rects.forEach((r, i) => {
    if (i === draggedIndex) return
    if (clientX > r.left + r.width / 2) index += 1
  })
  return index
}

export function moveInOrder(order, nodeId, toIndex) {
  const next = [...order]
  const from = next.findIndex((fx) => fx.nodeId === nodeId)
  if (from === -1) return order
  const [item] = next.splice(from, 1)
  next.splice(toIndex, 0, item)
  return next
}

// The selected mixer track's insert chain as devices, left to right in signal
// order (Devices tab). No track selected = the master chain.
// orderSlot: an element to draw the rail into (owner, Fold all, order strip: the Devices panel's
// pinned lane rail, so it costs no height); undefined = draw it inline above the chain; null = the
// slot is not mounted yet.
export default function DeviceChain({ orderSlot }) {
  const selectedChainKey = useMixerStore((s) => s.selectedChainKey)
  const mixerTracks = useMixerStore((s) => s.tracks)
  const key = selectedChainKey ?? 'master'
  const master = key === 'master'

  const chain = useEffectChainStore((s) => s.chains[key] ?? EMPTY_CHAIN)
  const fxMode = useEffectChainStore((s) => resolveFxMode(s.fxModes, key))
  const fetchChain = useEffectChainStore((s) => s.fetchChain)
  const addEffect = useEffectChainStore((s) => s.addEffect)
  const moveEffect = useEffectChainStore((s) => s.moveEffect)
  const fetchVst = useVstStore((s) => s.fetchPlugins)
  const vstPlugins = useVstStore((s) => s.plugins)

  const [dragOrder, setDragOrder] = useState(null)
  const [menuPos, setMenuPos] = useState(null)
  const dragRef = useRef(null)
  const rowRef = useRef(null)
  const stripRef = useRef(null)
  const suppressClickRef = useRef(false)

  useEffect(() => {
    fetchChain(key)
    fetchVst()
  }, [key, fetchChain, fetchVst])

  // Track identity colours, resolved the way the arrangement resolves them.
  const [timelineTracks, setTimelineTracks] = useState([])
  useEffect(() => {
    let alive = true
    const load = async () => {
      try {
        const t = await window.xleth?.timeline?.getTracks?.()
        if (alive && Array.isArray(t)) setTimelineTracks(t)
      } catch (e) {
        console.warn('[Device] getTracks failed:', e?.message)
      }
    }
    load()
    timelineEvents.addEventListener('timeline-tracks-changed', load)
    return () => { alive = false; timelineEvents.removeEventListener('timeline-tracks-changed', load) }
  }, [])
  const identity = useTrackIdentityColors(timelineTracks)
  const identityColor = master ? undefined : identity[Number(key)]
  // The timeline's own name first: it is refetched on every 'timeline-tracks-changed', so a
  // rename shows here at once, whether or not the mixer store has been synced yet.
  const chainName = master ? 'Master' : (
    timelineTracks.find((t) => t.id === Number(key))?.name || mixerTracks[Number(key)]?.name || `Track ${key}`
  )

  const displayChain = dragOrder ?? chain

  // Motion: a device enters only when it is ADDED to the chain on screen (the chain grew by one
  // for the same track). A track switch or a project load draws its chain complete.
  const shownRef = useRef({ key, length: chain.length })
  const insertEnter = shownRef.current.key === key && chain.length === shownRef.current.length + 1
  useEffect(() => { shownRef.current = { key, length: chain.length } }, [key, chain.length])

  // A device that is being added scrolls into view: first the chain store's placeholder
  // (nodeId -1, appended on every insert from any surface), then the real device that replaces
  // it, which may be wider.
  const adding = chain.length > 0 && chain[chain.length - 1].nodeId === -1
  const addingKeyRef = useRef(null)
  useEffect(() => {
    if (!adding && addingKeyRef.current !== key) { addingKeyRef.current = null; return }
    addingKeyRef.current = adding ? key : null
    rowRef.current?.querySelector(`[data-device-index="${chain.length - 1}"]`)
      ?.scrollIntoView?.({ inline: 'nearest', block: 'nearest' })
  }, [adding, key, chain.length])

  // A mixer strip's insert row asks for one device of a chain (deviceRevealStore): once that
  // chain is the one shown and the device exists, scroll it into view and outline it. The
  // outline goes on the next press inside the chain.
  const reveal = useDeviceRevealStore((s) => s.request)
  const clearReveal = useDeviceRevealStore((s) => s.clear)
  const revealedIndex = reveal && reveal.chainKey === key && reveal.index < chain.length ? reveal.index : -1
  const revealNonce = reveal?.nonce ?? 0
  useEffect(() => {
    if (revealedIndex < 0) return
    const el = rowRef.current?.querySelector(`[data-device-index="${revealedIndex}"]`)
    el?.scrollIntoView?.({ inline: 'nearest', block: 'nearest' })
  }, [revealedIndex, revealNonce])

  // ── Reorder: drag a device by its name. Local preview, one moveEffect on drop.
  const onPointerMove = useCallback((e) => {
    const d = dragRef.current
    if (!d) return
    if (!d.active) {
      if (Math.abs(e.clientX - d.startX) < DRAG_THRESHOLD_PX) return
      d.active = true
      document.body.style.cursor = 'grabbing'
      // Redraw now, so the dragged device is outlined before it has passed a neighbour.
      setDragOrder((prev) => prev ?? d.base)
    }
    const els = Array.from(d.scope.current?.querySelectorAll('[data-device-index]') ?? [])
    const rects = els.map((el) => el.getBoundingClientRect())
    const draggedIndex = els.findIndex((el) => el.getAttribute('data-device-node') === String(d.nodeId))
    const to = reorderIndexForPointer(e.clientX, rects, draggedIndex)
    if (to === d.currentIndex) return
    d.currentIndex = to
    setDragOrder((prev) => moveInOrder(prev ?? d.base, d.nodeId, to))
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
    if (d?.active && d.currentIndex !== d.fromIndex) {
      moveEffect(key, d.nodeId, d.currentIndex)
    }
  }, [key, moveEffect, onPointerMove])

  useEffect(() => () => {
    document.removeEventListener('pointermove', onPointerMove)
    document.removeEventListener('pointerup', endDrag)
    document.removeEventListener('pointercancel', endDrag)
  }, [onPointerMove, endDrag])

  // scope = the container whose [data-device-index] children are measured: the device row or the strip.
  const startDrag = (effect, index, scope = rowRef) => (e) => {
    if (e.button !== 0 || !Number.isInteger(effect.nodeId) || effect.nodeId < 0) return
    dragRef.current = { nodeId: effect.nodeId, fromIndex: index, currentIndex: index, startX: e.clientX, active: false, base: chain, scope }
    setDragOrder(null)
    document.addEventListener('pointermove', onPointerMove)
    document.addEventListener('pointerup', endDrag)
    document.addEventListener('pointercancel', endDrag)
  }

  const handlePick = useCallback((family, variant) => {
    const pluginId = pluginIdForPick(family, variant)
    if (pluginId) addEffect(key, pluginId)
  }, [addEffect, key])
  // Alt+Left/Right moves the focused device (or chip) one place. Text fields keep their own Alt keys.
  const moveByKey = (effect, index) => (e) => {
    const step = altArrowStep(e)
    const to = index + step
    if (!step || to < 0 || to >= chain.length) return
    moveEffect(key, effect.nodeId, to)
  }

  const graph = fxMode === 'graph'
  const rail = (
    <ChainRail
      name={chainName}
      identityColor={identityColor}
      foldKeys={graph ? EMPTY_CHAIN : chain.map((fx) => deviceKey(key, fx.nodeId))}
    >
      {!graph && chain.length > 1 ? (
        <DeviceOrderStrip
          stripRef={stripRef}
          items={displayChain.map((effect, index) => {
            const live = Number.isInteger(effect.nodeId) && effect.nodeId >= 0
            return {
              key: getEffectChainRowKey(effect, index),
              name: deviceName(effect, vstPlugins),
              bypassed: !!effect.bypassed,
              dragging: !!dragRef.current?.active && dragRef.current.nodeId === effect.nodeId,
              attrs: { 'data-device-index': index, 'data-device-node': effect.nodeId },
              // The same request a mixer insert row makes: scroll to the device and outline it.
              onClick: () => { if (!suppressClickRef.current) requestDeviceReveal(key, index) },
              onPointerDown: live ? startDrag(effect, index, stripRef) : undefined,
              onKeyDown: live ? moveByKey(effect, index) : undefined,
            }
          })}
        />
      ) : null}
    </ChainRail>
  )
  const railOut = orderSlot === undefined ? rail : (orderSlot ? createPortal(rail, orderSlot) : null)

  if (graph) {
    return (
      <div className={styles.scroller} data-testid="xleth-device-chain">
        {railOut}
        <div className={styles.row}>
          <ChainHead name={chainName} identityColor={identityColor} />
          <div className={styles.empty}>
            <EmptyState
              message={`${chainName} routes its effects in the FX Graph, so there is no chain to show here.`}
              actionLabel="Open FX Graph"
              onAction={() => openFxGraphWorkspace()}
            />
          </div>
        </div>
      </div>
    )
  }

  return (
    <div className={styles.scroller} data-testid="xleth-device-chain">
      {railOut}
      <div className={styles.row} ref={rowRef} aria-label={`${chainName} devices`} role="list" onPointerDownCapture={revealedIndex >= 0 ? clearReveal : undefined}>
        <ChainHead name={chainName} identityColor={identityColor} />
        {displayChain.map((effect, index) => {
          const live = Number.isInteger(effect.nodeId) && effect.nodeId >= 0
          const moveItems = live ? [
            { label: 'Move left', disabled: index === 0, onSelect: () => moveEffect(key, effect.nodeId, index - 1) },
            { label: 'Move right', disabled: index === displayChain.length - 1, onSelect: () => moveEffect(key, effect.nodeId, index + 1) },
            { label: 'Move to start', disabled: index === 0, onSelect: () => moveEffect(key, effect.nodeId, 0) },
            { label: 'Move to end', disabled: index === displayChain.length - 1, onSelect: () => moveEffect(key, effect.nodeId, displayChain.length - 1) },
          ] : []
          return (
            <MotionDiv
              recipe="insert"
              enter={insertEnter}
              key={getEffectChainRowKey(effect, index)}
              role="listitem"
              className={styles.slot}
              data-device-index={index}
              data-device-node={effect.nodeId}
              data-dragging={dragRef.current?.active && dragRef.current.nodeId === effect.nodeId ? true : undefined}
              data-revealed={index === revealedIndex ? true : undefined}
              onKeyDown={live ? moveByKey(effect, index) : undefined}
            >
              <EffectDevice
                effect={effect}
                storeKey={key}
                identityColor={identityColor}
                dragHandleProps={live ? { onPointerDown: startDrag(effect, index) } : undefined}
                moveItems={moveItems}
              />
            </MotionDiv>
          )
        })}
        <button
          type="button"
          className={styles.drop}
          disabled={chain.length >= MAX_CHAIN}
          data-hint={`Add an effect to ${chainName}`}
          onClick={(e) => {
            const el = e.currentTarget
            const rect = el.getBoundingClientRect()
            setMenuPos((p) => (p ? null : { anchor: rect, el }))
          }}
        >
          {chain.length === 0 ? `No effects on ${chainName} yet. Click to add one.` : 'Add effect'}
        </button>
      </div>
      {menuPos ? (
        <PluginBrowser
          anchor={menuPos.anchor}
          anchorEl={menuPos.el}
          onPick={handlePick}
          onClose={() => setMenuPos(null)}
        />
      ) : null}
    </div>
  )
}
