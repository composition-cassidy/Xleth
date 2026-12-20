/**
 * @vitest-environment jsdom
 *
 * Note hover, shared with the Reel lane (stores/useNoteHoverStore.js):
 *  - the roll publishes the note under the pointer as { patternId, noteId };
 *  - it draws the hover mark on the OVERLAY for whatever the store holds for its
 *    pattern, so a Reel block hovered in the arrangement marks its note here;
 *  - a gesture, the pointer leaving, and the roll closing all clear it.
 */
import React, { act } from 'react'
import { createRoot } from 'react-dom/client'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import PianoRollCanvas from '../PianoRollCanvas.jsx'
import useNoteHoverStore from '../../../stores/useNoteHoverStore.js'
import { beatsToTicks } from '../../../constants/timeline.js'

globalThis.IS_REACT_ACT_ENVIRONMENT = true

const PPB = 80
const PPS = 14
const ctxByCanvas = new WeakMap()
const CTX_METHODS = [
  'clearRect', 'fillRect', 'strokeRect', 'beginPath', 'moveTo', 'lineTo', 'stroke', 'setLineDash',
  'save', 'restore', 'setTransform', 'fillText', 'rect', 'clip', 'arc', 'fill', 'closePath',
]
function stubCtxFor(canvasEl) {
  if (!ctxByCanvas.has(canvasEl)) {
    const ctx = { canvas: canvasEl, measureText: () => ({ width: 0 }) }
    for (const m of CTX_METHODS) ctx[m] = vi.fn()
    ctxByCanvas.set(canvasEl, ctx)
  }
  return ctxByCanvas.get(canvasEl)
}

let container = null
let root = null
const hover = () => useNoteHoverStore.getState().hover

beforeEach(() => {
  globalThis.HTMLCanvasElement.prototype.getContext = function () { return stubCtxFor(this) }
  useNoteHoverStore.getState().clear()
  container = document.createElement('div')
  document.body.appendChild(container)
  root = createRoot(container)
})

afterEach(() => {
  if (root) act(() => root.unmount())
  container.remove()
})

// Pitch 100 sits at y = 434 with PPS 14, inside the 500px test viewport.
const NOTE = { id: 7, positionTicks: beatsToTicks(2), durationTicks: beatsToTicks(2), pitch: 100, velocity: 1 }
const ON_NOTE = { x: 2 * PPB + 60, y: (131 - 100) * PPS + 7 }
const ON_EDGE = { x: 4 * PPB - 3, y: ON_NOTE.y }

function pointer(type, x, y, opts = {}) {
  return new globalThis.PointerEvent(type, { bubbles: true, cancelable: true, button: 0, pointerId: 1, clientX: x, clientY: y, ...opts })
}

function renderCanvas(props = {}) {
  act(() => root.render(
    <PianoRollCanvas
      patternId={1}
      notes={[NOTE]}
      patternLengthTicks={0}
      activeTool="select"
      stickyNoteLength={240}
      stickyVelocity={1}
      selectedNoteIds={new Set()}
      setSelectedNoteIds={vi.fn()}
      pixelsPerBeatRef={{ current: PPB }}
      pixelsPerSemitoneRef={{ current: PPS }}
      scrollXRef={{ current: 0 }}
      scrollYRef={{ current: 0 }}
      width={800}
      height={500}
      {...props}
    />,
  ))
  const el = container.querySelector('.piano-roll-canvas-container')
  el.getBoundingClientRect = () => ({ left: 0, top: 0, right: 800, bottom: 500, width: 800, height: 500, x: 0, y: 0 })
  const canvases = container.querySelectorAll('canvas')
  return { el, content: canvases[1].getContext('2d'), overlay: canvases[2].getContext('2d') }
}

describe('Piano Roll note hover', () => {
  it('publishes the note under the pointer and marks it on the overlay, without repainting the notes', () => {
    const { el, content, overlay } = renderCanvas()
    content.fillRect.mockClear()
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x, ON_NOTE.y)) })
    expect(hover()).toEqual({ patternId: 1, noteId: 7 })
    expect(overlay.strokeRect).toHaveBeenCalledTimes(1)   // the ink ring
    expect(content.fillRect).not.toHaveBeenCalled()       // the content layer was not redrawn

    overlay.strokeRect.mockClear()
    act(() => { el.dispatchEvent(pointer('pointermove', 20, 20)) })   // empty grid
    expect(hover()).toBeNull()
    expect(overlay.strokeRect).not.toHaveBeenCalled()
  })

  it('moving inside one note publishes nothing new; reaching its right edge adds the resize grip', () => {
    const { el, overlay } = renderCanvas()
    let notified = 0
    const off = useNoteHoverStore.subscribe(() => { notified++ })
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x, ON_NOTE.y)) })
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x + 5, ON_NOTE.y)) })
    expect(notified).toBe(1)
    overlay.fillRect.mockClear()
    act(() => { el.dispatchEvent(pointer('pointermove', ON_EDGE.x, ON_EDGE.y)) })
    off()
    expect(notified).toBe(1)
    expect(el.dataset.cursor).toBe('ew-resize')
    expect(overlay.fillRect).toHaveBeenCalledTimes(2)     // the wash, then the grip
  })

  it('marks the note whose Reel block is hovered in the arrangement, for its own pattern only', () => {
    const { overlay } = renderCanvas()
    act(() => { useNoteHoverStore.getState().setHover(1, 7) })
    expect(overlay.strokeRect).toHaveBeenCalledTimes(1)
    overlay.strokeRect.mockClear()
    act(() => { useNoteHoverStore.getState().setHover(2, 7) })   // note 7 of ANOTHER pattern
    expect(overlay.strokeRect).not.toHaveBeenCalled()
  })

  it('a selected note keeps its selection ring: the hover adds no second outline', () => {
    const { overlay } = renderCanvas({ selectedNoteIds: new Set([7]) })
    act(() => { useNoteHoverStore.getState().setHover(1, 7) })
    expect(overlay.fillRect).toHaveBeenCalled()
    expect(overlay.strokeRect).not.toHaveBeenCalled()
  })

  it('a gesture, the pointer leaving, and closing the roll each clear the hover', () => {
    const { el } = renderCanvas()
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x, ON_NOTE.y)) })
    act(() => { el.dispatchEvent(pointer('pointerdown', ON_NOTE.x, ON_NOTE.y)) })
    expect(hover()).toBeNull()
    act(() => { el.dispatchEvent(pointer('pointerup', ON_NOTE.x, ON_NOTE.y)) })

    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x, ON_NOTE.y)) })
    expect(hover()).not.toBeNull()
    // React listens for pointerout to synthesise pointerleave.
    act(() => { el.dispatchEvent(pointer('pointerout', 900, 600, { relatedTarget: document.body })) })
    expect(hover()).toBeNull()

    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x, ON_NOTE.y)) })
    act(() => root.unmount())
    root = null
    expect(hover()).toBeNull()
  })

  it('leaves another pattern\'s hover alone when it closes', () => {
    renderCanvas()
    useNoteHoverStore.getState().setHover(2, 3)
    act(() => root.unmount())
    root = null
    expect(hover()).toEqual({ patternId: 2, noteId: 3 })
  })
})

// Escape in the Piano Roll calls cancelGesture() on the canvas handle.
describe('Piano Roll cancelGesture (Escape)', () => {
  it('drops a note drag in progress: nothing is committed, and the note is back on the content layer', () => {
    const canvasRef = React.createRef()
    const onMoveNote = vi.fn()
    const onMoveNotesBatch = vi.fn()
    const { el, content } = renderCanvas({ ref: canvasRef, onMoveNote, onMoveNotesBatch })
    act(() => { el.dispatchEvent(pointer('pointerdown', ON_NOTE.x, ON_NOTE.y)) })
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x + PPB, ON_NOTE.y)) })
    content.fillRect.mockClear()

    let cancelled
    act(() => { cancelled = canvasRef.current.cancelGesture() })
    expect(cancelled).toBe(true)
    expect(content.fillRect).toHaveBeenCalled()           // redrawn at its original place

    act(() => { el.dispatchEvent(pointer('pointerup', ON_NOTE.x + PPB, ON_NOTE.y)) })
    expect(onMoveNote).not.toHaveBeenCalled()
    expect(onMoveNotesBatch).not.toHaveBeenCalled()
  })

  it('drops a lasso without changing the selection, and reports false when nothing is in progress', () => {
    const canvasRef = React.createRef()
    const setSelectedNoteIds = vi.fn()
    const { el } = renderCanvas({ ref: canvasRef, setSelectedNoteIds })
    expect(canvasRef.current.cancelGesture()).toBe(false)
    act(() => { el.dispatchEvent(pointer('pointerdown', 20, 20)) })
    act(() => { el.dispatchEvent(pointer('pointermove', 400, 480)) })   // would catch the note
    act(() => { expect(canvasRef.current.cancelGesture()).toBe(true) })
    act(() => { el.dispatchEvent(pointer('pointerup', 400, 480)) })
    expect(setSelectedNoteIds).not.toHaveBeenCalled()
  })

  it('leaves a committed drag that is still settling alone', () => {
    const canvasRef = React.createRef()
    const onMoveNote = vi.fn()
    const { el } = renderCanvas({ ref: canvasRef, onMoveNote })
    act(() => { el.dispatchEvent(pointer('pointerdown', ON_NOTE.x, ON_NOTE.y)) })
    act(() => { el.dispatchEvent(pointer('pointermove', ON_NOTE.x + PPB, ON_NOTE.y)) })
    act(() => { el.dispatchEvent(pointer('pointerup', ON_NOTE.x + PPB, ON_NOTE.y)) })
    expect(onMoveNote).toHaveBeenCalledTimes(1)
    expect(canvasRef.current.cancelGesture()).toBe(false)
  })
})
