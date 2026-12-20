import React from 'react'
import styles from './DeviceOrderStrip.module.css'

// The whole chain as small chips, in signal order: the chain's overview. A click on a chip
// scrolls its device into view; a movable chip can be dragged (or Alt+Arrow) to reorder without
// dragging a wide panel across the others. The Audio and the Video lane draw the same strip;
// each chain builds its own items and owns its drag state.
//
// items: [{ key, name, bypassed, dragging, attrs, onClick, onPointerDown?, onKeyDown? }]
//   attrs          data-* the owning chain measures chips by while one is dragged
//   onPointerDown  present = the chip can be reordered
//
// shortcut: one line that scrolls sideways, no wrap, because the drop index comes from the
// pointer's x alone; upgrade to a wrapping grid if chains of 15+ devices become common.

/**
 * Alt+Left / Alt+Right on a device or its chip moves it one place: returns -1, +1, or 0 when the
 * key press is not that (text fields keep their own Alt keys). Consumes the event when it is.
 */
export function altArrowStep(e) {
  if (!e.altKey || e.ctrlKey || e.metaKey || e.shiftKey || e.defaultPrevented) return 0
  if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return 0
  if (e.target.closest?.('input, textarea, select, [contenteditable="true"]')) return 0
  e.preventDefault()
  return e.key === 'ArrowLeft' ? -1 : 1
}

export default function DeviceOrderStrip({ items, stripRef, label = 'Device order' }) {
  return (
    <div className={styles.strip} ref={stripRef} role="toolbar" aria-label={label}>
      {items.map((item, index) => {
        const movable = !!item.onPointerDown
        return (
          <button
            type="button"
            key={item.key}
            className={styles.chip}
            {...item.attrs}
            data-movable={movable || undefined}
            data-bypassed={item.bypassed ? true : undefined}
            data-dragging={item.dragging ? true : undefined}
            data-hint={movable
              ? `${item.name}: click to show it, drag to reorder, Alt+Left/Right to move`
              : `${item.name}: click to show it`}
            aria-label={`${item.name}, position ${index + 1} of ${items.length}${item.bypassed ? ', off' : ''}`}
            onPointerDown={item.onPointerDown}
            onKeyDown={item.onKeyDown}
            onClick={item.onClick}
          >
            <span className={styles.pos}>{index + 1}</span>
            <span className={styles.name}>{item.name}</span>
          </button>
        )
      })}
    </div>
  )
}
