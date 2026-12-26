import React, { useRef, useEffect, useState, useCallback } from 'react'
import { tokenValue } from '../../theming/tokenValue.ts'
import { useThemeEpoch } from '../../theming/useThemeEpoch.js'
import { useDragLaw } from '../controls/dragLaw.js'

// Circular knob — FL-style vertical drag.
// Drag up = increase, drag down = decrease. Shift = fine adjust (10x slower).
// Ctrl/Cmd+click = reset to defaultValue. Double-click value label to type.
//
// Props:
//   value            current value (required)
//   min, max         numeric bounds (required)
//   defaultValue     ctrl+click reset target (default: min)
//   label            text below the knob (e.g. "SMP Start")
//   formatValue      optional (v) => string for center readout
//   onLiveChange     (v) => void  — called continuously during drag
//   onCommit         (v) => void  — called on drag-end / blur of text input
//   size             pixel diameter (default 52)
//   dragRange        pixels of vertical travel = full min→max sweep (default 180)
//   skew             JUCE NormalisableRange skew (default 1 = linear). Pass the
//                    engine parameter's own skew so knob travel matches the
//                    parameter curve — see the note above normFromValue().
//   color            optional CSS color for value-arc + pointer line; default is --theme-border-focus
//   appearance*      optional closed plugin-UI drawing props; omitted for legacy sampler use
//   mod              optional MODULATION registration — see below. Absent (the
//                    default, and the case for every knob outside the sampler)
//                    means not one line of the modulation path runs: no extra
//                    drawing, no extra hit-testing, no extra DOM attributes.
//
// ── The `mod` prop ───────────────────────────────────────────────────────────
// Opt-in, and a single object so an unregistered knob has exactly one thing to
// be undefined:
//
//   dropProps      spread onto the root element so a drag can hit-test it
//   highlight      a source card is hovering this knob → outline it
//   active         a route already drives it → draw the ring
//   amount         the route's amount, -1..+1 (the ring drag's starting point)
//   ringLo/ringHi  the modulated range, ALREADY in this knob's display units
//   color          ring color (a CSS custom property, resolved by the caller)
//   tooltip        hover text: source → target, amount, computed range
//   onRingPreview  (amount) => void — every ring-drag frame, LOCAL only
//   onRingCommit   (amount) => void — once, on ring-drag release
//   onToggleBipolar() => void — right-click on the knob
//
// The ring is drawn on the knob's OWN canvas, inside the value arc, never as a
// DOM overlay: an absolutely-positioned ring drifts against the canvas under
// panel scroll and zoom, and it would swallow the pointer events the value drag
// needs. For the same reason the ring drag is hit-tested by radius against the
// same canvas rather than layered on top of it.

export default function Knob({
  value,
  min,
  max,
  defaultValue,
  label,
  formatValue,
  onLiveChange,
  onCommit,
  size = 52,
  dragRange = 180,
  skew = 1,
  color,
  appearancePreset,
  capStyle = 'encoder-cap',
  ringStyle = 'metered-arc',
  pointerStyle = 'notch',
  tickStyle = 'numbered',
  tickDensity = 'normal',
  valueReadout = 'below',
  labelPlacement = 'bottom',
  depth = 'raised',
  appearanceTokens = null,
  // Resolved literal colors (e.g. from tokenValue() on a caller's own CSS
  // custom property) that win over the token-registry surface/text lookup.
  // Mirrors `color` (accent) below — null means "use the registry token",
  // so every existing caller is unaffected. See PluginUIKitKnob's
  // surfaceColor/textColor for the intended caller-facing escape hatch.
  surfaceColor = null,
  textColor = null,
  accentGlow = false,
  glyph = null,
  mod = null,
}) {
  const canvasRef = useRef(null)
  const ringDragRef = useRef(null) // { startY, startAmount, latest }
  const [editing, setEditing] = useState(false)
  const [editText, setEditText] = useState('')
  // Repaint the canvas when the active theme changes so the value-arc/pointer
  // colors track --theme-border-focus (accent) live.
  const themeEpoch = useThemeEpoch()

  const clamp = useCallback((v) => Math.max(min, Math.min(max, v)), [min, max])

  // ── Value ↔ knob-travel mapping ───────────────────────────────────────────
  // Mirrors juce::NormalisableRange exactly:
  //   toNorm(v)   = ((v - min) / (max - min)) ^ skew
  //   fromNorm(x) = min + (max - min) * x ^ (1 / skew)
  // A skew below 1 expands the low end, which is what engine params like the
  // delay's time_l (skew 0.4) rely on: without it a linear knob buries every
  // musically useful value in the bottom tenth of its travel.
  //
  // skew === 1 short-circuits to the plain linear expressions, so every
  // existing caller (none of which pass skew) is bit-identical to before.
  const effSkew = Number.isFinite(skew) && skew > 0 ? skew : 1
  const span = max - min

  const normFromValue = useCallback((v) => {
    if (!(span > 0)) return 0
    const p = (clamp(v) - min) / span
    return effSkew === 1 || p <= 0 ? p : Math.pow(p, effSkew)
  }, [clamp, min, span, effSkew])

  const valueFromNorm = useCallback((x) => {
    const p = Math.max(0, Math.min(1, x))
    return min + span * (effSkew === 1 || p <= 0 ? p : Math.pow(p, 1 / effSkew))
  }, [min, span, effSkew])

  const fraction = normFromValue(value)

  // Modulation state, flattened to primitives so the draw effect re-runs on a
  // real change rather than on every parent render (the `mod` object itself is
  // rebuilt each time by the registration hook).
  const modActive = !!mod?.active
  const modHighlight = !!mod?.highlight
  const modLo = mod?.ringLo
  const modHi = mod?.ringHi
  const modColorVar = mod?.colorVar
  // Handlers read the live object through a ref, so they never need `mod` in
  // their dependency lists.
  const modRef = useRef(mod)
  modRef.current = mod

  // Draw the knob
  useEffect(() => {
    const c = canvasRef.current
    if (!c) return
    const numericSize = Number(size)
    if (!Number.isFinite(numericSize) || numericSize <= 0) return
    const dpr = window.devicePixelRatio || 1
    c.width = size * dpr
    c.height = size * dpr
    c.style.width = `${size}px`
    c.style.height = `${size}px`
    const ctx = c.getContext('2d')
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0)
    ctx.clearRect(0, 0, size, size)

    const cx = size / 2
    const cy = size / 2
    const outerR = size / 2 - 2
    const trackR = outerR - 3
    const knobR  = outerR - 7

    // FL-style arc sweeps from bottom-left to bottom-right.
    const startAngle = Math.PI * 0.75   // 135° (bottom-left)
    const endAngle   = Math.PI * 2.25   // 405° / 45° (bottom-right), going clockwise
    const totalSweep = endAngle - startAngle

    const valueAngle = startAngle + totalSweep * fraction

    drawAppearanceKnob(ctx, {
      cx,
      cy,
      outerR,
      trackR,
      knobR,
      startAngle,
      endAngle,
      valueAngle,
      capStyle,
      ringStyle,
      pointerStyle,
      tickStyle,
      tickDensity,
      depth,
      accentGlow,
      glyph,
      surface: surfaceColor || readToken(appearanceTokens?.surfaceCssVar, tokenValue('--theme-fx-knob-lg-bg'), c, '#172033'),
      accent: readToken(appearanceTokens?.accentCssVar, color || tokenValue('--theme-border-focus'), c, '#52e5ff'),
      text: textColor || readToken(appearanceTokens?.textCssVar, tokenValue('--theme-text-muted'), c, '#cbd5e1'),
      track: readToken(null, tokenValue('--theme-fx-knob-lg-track'), c, '#263246'),
      border: readToken(null, tokenValue('--theme-fx-knob-lg-border'), c, 'rgba(203, 213, 225, 0.28)'),
    })

    // Modulation ring — same canvas, inside the value arc.
    if (modActive || modHighlight) {
      drawModRing(ctx, {
        cx,
        cy,
        radius: modRingRadius(size, glyph, accentGlow),
        startAngle,
        totalSweep,
        active: modActive,
        highlight: modHighlight,
        from: modActive ? normFromValue(modLo) : 0,
        to: modActive ? normFromValue(modHi) : 0,
        valueFraction: fraction,
        accent: readToken(modColorVar, tokenValue('--theme-accent'), c, '#52e5ff'),
      })
    }
  }, [
    size,
    fraction,
    color,
    modActive,
    modHighlight,
    modLo,
    modHi,
    modColorVar,
    normFromValue,
    capStyle,
    ringStyle,
    pointerStyle,
    tickStyle,
    tickDensity,
    depth,
    appearanceTokens,
    accentGlow,
    glyph,
    themeEpoch,
    surfaceColor,
    textColor,
  ])

  // The canonical drag law — grab-relative deltas, normalised accumulation
  // through the skew curve, fixed dragRange, fine-mode rebase, wheel, reset,
  // live/commit split — lives in the shared module so Knob and VolumeFader
  // never drift apart. See ui/src/components/controls/dragLaw.js.
  const drag = useDragLaw({
    value,
    toNorm: normFromValue,
    fromNorm: valueFromNorm,
    dragRange,
    resetValue: defaultValue != null ? defaultValue : min,
    onLiveChange,
    onCommit,
  })

  // Pointer-captured drag — replaces global window mouse listeners.
  // setPointerCapture ensures pointerup fires even when the pointer leaves the
  // window, eliminating zombie-drag on missed mouseup.
  // touch-action: none on the canvas prevents the browser from consuming
  // touch-pan gestures before pointermove fires.
  const handlePointerDown = useCallback((e) => {
    // Amount drag wins over value drag, but ONLY on the depth handle or its ring
    // band, and only when a route actually draws one — everywhere else on the cap
    // the knob behaves exactly as it always has.
    const m = modRef.current
    if (m?.active && e.button === 0 && !e.ctrlKey && !e.metaKey
        && (hitsModHandle(e, size, glyph, accentGlow) || hitsModRing(e, size, glyph, accentGlow))) {
      e.preventDefault()
      e.stopPropagation()
      try { e.currentTarget.setPointerCapture(e.pointerId) } catch (_) {}
      const startAmount = Number(m.amount) || 0
      ringDragRef.current = { startX: e.clientX, startY: e.clientY, startAmount, latest: startAmount }
      document.body.style.cursor = 'var(--cursor-nwse-resize)'
      return
    }
    drag.onPointerDown(e)
  }, [size, glyph, accentGlow, drag.onPointerDown])

  const handlePointerMove = useCallback((e) => {
    const ring = ringDragRef.current
    if (ring) {
      // The handle answers to BOTH axes: up OR right increases the amount, down
      // OR left decreases it, so you can nudge it whichever way feels natural.
      // 180 px of travel = the full -1..+1, matching the knob's half-sweep feel.
      // Shift is the same 10x fine ratio the value drag uses.
      const delta = (ring.startY - e.clientY) + (e.clientX - ring.startX)
      const sensitivity = e.shiftKey ? 10 : 1
      const next = Math.max(-1, Math.min(1, ring.startAmount + (delta / 180) / sensitivity))
      ring.latest = next
      modRef.current?.onRingPreview?.(next)
      return
    }
    drag.onPointerMove(e)
  }, [drag.onPointerMove])

  const handlePointerUp = useCallback(() => {
    const ring = ringDragRef.current
    if (ring) {
      ringDragRef.current = null
      document.body.style.cursor = ''
      // One commit, on release — the drag itself never crossed the bridge.
      modRef.current?.onRingCommit?.(ring.latest)
      return
    }
    drag.onPointerUp()
  }, [drag.onPointerUp])

  // The wheel goes through a non-passive native listener (dragLaw's wheelRef):
  // React's onWheel is passive, so the knob stepped AND the panel scrolled.
  const setCanvas = useCallback((node) => {
    canvasRef.current = node
    drag.wheelRef(node)
  }, [drag.wheelRef])

  // Edit mode — entered only via value label double-click, never the canvas.
  // Guard against accidental entry during an active drag.
  const handleDoubleClick = useCallback(() => {
    if (drag.isDragging()) return
    setEditing(true)
    // The value itself, to 4 decimals (rounding to an integer dropped the
    // fraction of every fractional parameter the moment it was edited).
    setEditText(String(Number(Number(value).toFixed(4))))
  }, [value, drag.isDragging])

  const commitEdit = useCallback(() => {
    const n = Number(editText)
    if (!Number.isNaN(n)) {
      const c = clamp(n)
      onLiveChange?.(c)
      onCommit?.(c)
    }
    setEditing(false)
  }, [editText, clamp, onLiveChange, onCommit])

  const display = formatValue ? formatValue(value) : String(Math.round(value))
  const isRing = glyph === 'rotary-arrow'
  const isPluginAppearance = !!appearancePreset
  const readoutMode = valueReadout || 'below'
  const labelMode = labelPlacement || 'bottom'
  const showValueReadout = readoutMode !== 'hidden' && readoutMode !== 'tooltip'
  const centerReadout = showValueReadout && readoutMode === 'center'
  const showBelowReadout = showValueReadout && !centerReadout
  const showLabel = !!label && labelMode !== 'hidden'
  const pluginTextColor = isPluginAppearance && appearanceTokens?.textCssVar
    ? `var(${appearanceTokens.textCssVar})`
    : null
  const valueColor = pluginTextColor || (isRing ? '#ededf0' : '#BBBBCC')
  const labelColor = pluginTextColor || 'var(--theme-fx-axis-label)'
  const rootDirection = isPluginAppearance && labelMode === 'left' ? 'row' : 'column'
  const baseTitle = readoutMode === 'tooltip'
    ? `${display} · Drag vertical · Shift = fine · Ctrl+click = reset`
    : 'Drag vertical · Shift = fine · Ctrl+click = reset'
  // A routed knob's tooltip is the route, not the drag hint — the hint is the
  // less useful half once there is something to explain.
  const canvasTitle = mod?.active && mod.tooltip
    ? `${mod.tooltip}\nDrag the handle = amount · Right-click = bipolar`
    : baseTitle

  const handleContextMenu = useCallback((e) => {
    if (!modRef.current?.active) return
    e.preventDefault()
    e.stopPropagation()
    modRef.current.onToggleBipolar?.()
  }, [])

  const labelNode = showLabel ? (
    <div style={{
      fontSize: 9, color: labelColor, textTransform: 'uppercase',
      letterSpacing: 0.5, fontWeight: 500,
    }}>
      {label}
    </div>
  ) : null

  const canvasNode = (
    <div style={{ position: 'relative', width: size, height: size }}>
      <canvas
        ref={setCanvas}
        onPointerDown={handlePointerDown}
        onPointerMove={handlePointerMove}
        onPointerUp={handlePointerUp}
        onPointerCancel={handlePointerUp}
        onContextMenu={mod ? handleContextMenu : undefined}
        style={{ cursor: 'var(--cursor-ns-resize)', display: 'block', touchAction: 'none' }}
        title={canvasTitle}
      />
      {centerReadout && !editing && (
        <div style={{
          position: 'absolute',
          left: 0,
          right: 0,
          top: '50%',
          transform: 'translateY(-50%)',
          pointerEvents: 'none',
          fontSize: 9,
          color: valueColor,
          textAlign: 'center',
          fontVariantNumeric: 'tabular-nums',
        }}>
          {display}
        </div>
      )}
    </div>
  )

  return (
    <div
      {...(mod?.dropProps || null)}
      style={{
        display: 'flex', flexDirection: rootDirection, alignItems: 'center',
        gap: 2, userSelect: 'none',
      }}
    >
      {isPluginAppearance && labelMode === 'top' && labelNode}
      {isPluginAppearance && labelMode === 'left' && labelNode}
      {canvasNode}
      {showBelowReadout && editing ? (
        <>
          <input
            autoFocus
            type="number"
            step="any"
            value={editText}
            onChange={(e) => setEditText(e.target.value)}
            onBlur={commitEdit}
            onKeyDown={(e) => {
              // The text field owns its keys: Escape cancels the edit and nothing else.
              e.stopPropagation()
              if (e.key === 'Enter') { e.preventDefault(); commitEdit() }
              else if (e.key === 'Escape') { e.preventDefault(); setEditing(false) }
            }}
            style={{
              width: size, fontSize: 10, textAlign: 'center',
              background: '#0a0a10', color: 'var(--theme-fx-knob-lg-indicator)',
              border: '1px solid var(--theme-border-focus)', borderRadius: 3,
              padding: '1px 2px',
            }}
          />
          <div style={{
            fontSize: 8, color: 'var(--theme-text-muted)',
            textAlign: 'center', lineHeight: 1.2, whiteSpace: 'nowrap',
          }}>
            ↵ apply · esc cancel
          </div>
        </>
      ) : showBelowReadout ? (
        <>
          <div
            onDoubleClick={handleDoubleClick}
            title="Double-click to edit"
            style={{
              fontSize: isRing ? 11 : 10,
              fontWeight: isRing ? 600 : 400,
              letterSpacing: isRing ? '0.01em' : undefined,
              color: valueColor, minHeight: 12,
              fontVariantNumeric: 'tabular-nums', cursor: 'var(--cursor-text)',
            }}
          >
            {display}
          </div>
          {isRing && (
            <span
              aria-hidden
              style={{
                width: 4, height: 4, borderRadius: '50%',
                background: color || 'var(--theme-accent)', opacity: 0.9,
              }}
            />
          )}
        </>
      ) : null}
      {(!isPluginAppearance || labelMode === 'bottom') && labelNode}
    </div>
  )
}


function drawAppearanceKnob(ctx, opts) {
  const {
    cx,
    cy,
    outerR,
    trackR,
    knobR,
    startAngle,
    endAngle,
    valueAngle,
    capStyle,
    ringStyle,
    pointerStyle,
    tickStyle,
    tickDensity,
    depth,
    accentGlow,
    glyph,
    surface,
    accent,
    text,
    track,
    border,
  } = opts

  // Hollow recessed ring knob — a flat dark disk with a raised grey groove band
  // around the rim, a bright accent arc lighting the value portion, and a short
  // radial pointer tick at the current value. Matches the sampler/mixer mock.
  if (glyph === 'rotary-arrow') {
    const geometry = getRotaryRingGeometry({
      cx,
      cy,
      outerR,
      startAngle,
      endAngle,
      valueAngle,
      accentGlow,
    })
    const { ringWidth, ringR, innerR, marker } = geometry

    // Flat dark body — subtle top-lit sheen reads as a recessed disk.
    ctx.save()
    if (depth === 'raised') {
      ctx.shadowColor = 'rgba(0, 0, 0, 0.5)'
      ctx.shadowBlur = 5
      ctx.shadowOffsetY = 2
    }
    const body = ctx.createLinearGradient(cx, cy - outerR, cx, cy + outerR)
    body.addColorStop(0, '#202022')
    body.addColorStop(1, '#0e0e0f')
    ctx.fillStyle = body
    ctx.beginPath()
    safeArc(ctx, cx, cy, ringR + ringWidth / 2, 0, Math.PI * 2)
    ctx.fill()
    ctx.restore()

    // Hollow centre — a darker inset so the groove band reads as raised.
    if (innerR > 1) {
      const hole = ctx.createLinearGradient(cx, cy - innerR, cx, cy + innerR)
      hole.addColorStop(0, '#0b0b0c')
      hole.addColorStop(1, '#161618')
      ctx.fillStyle = hole
      ctx.beginPath()
      safeArc(ctx, cx, cy, innerR, 0, Math.PI * 2)
      ctx.fill()
    }

    // Unlit groove — the same open 270-degree sweep as the value arc.
    ctx.strokeStyle = '#2c2c2e'
    ctx.lineWidth = ringWidth
    ctx.lineCap = 'butt'
    ctx.beginPath()
    safeArc(ctx, cx, cy, ringR, startAngle, endAngle)
    ctx.stroke()

    // Soft top bevel along the band.
    ctx.strokeStyle = 'rgba(255, 255, 255, 0.06)'
    ctx.lineWidth = 1
    ctx.beginPath()
    safeArc(ctx, cx, cy, ringR + ringWidth / 2 - 0.5, Math.PI * 1.15, Math.PI * 1.85)
    ctx.stroke()

    // Lit value arc from the start angle to the current value. A wider, dim
    // under-stroke supplies a soft bloom; the bright stroke sits on top. The
    // bloom is drawn within the reserved margin so it never clips.
    ctx.lineCap = 'butt'
    if (accentGlow) {
      ctx.save()
      ctx.strokeStyle = withAlpha(accent, 0.3)
      ctx.lineWidth = ringWidth + 5
      ctx.beginPath()
      ctx.arc(cx, cy, ringR, startAngle, valueAngle)
      ctx.stroke()
      ctx.restore()
    }
    ctx.save()
    if (accentGlow) {
      ctx.shadowColor = withAlpha(accent, 0.9)
      ctx.shadowBlur = 5
    }
    ctx.strokeStyle = accent
    ctx.lineWidth = Math.max(2, ringWidth - 0.5)
    ctx.beginPath()
    ctx.arc(cx, cy, ringR, startAngle, valueAngle)
    ctx.stroke()
    ctx.restore()

    // Position marker — a short rectangular radial bar crossing the ring.
    ctx.save()
    if (accentGlow) {
      ctx.shadowColor = withAlpha(accent, 0.9)
      ctx.shadowBlur = 5
    }
    ctx.fillStyle = accent
    ctx.beginPath()
    ctx.moveTo(marker[0].x, marker[0].y)
    for (let i = 1; i < marker.length; i += 1) ctx.lineTo(marker[i].x, marker[i].y)
    ctx.closePath()
    ctx.fill()
    ctx.restore()
    return
  }

  drawTicks(ctx, {
    cx,
    cy,
    radius: trackR + 4,
    startAngle,
    endAngle,
    tickStyle,
    tickDensity,
    color: text,
  })

  drawCap(ctx, {
    cx,
    cy,
    outerR,
    knobR,
    capStyle,
    depth,
    surface,
    text,
    border,
  })

  if (ringStyle !== 'none') {
    const trackWidth = getTrackWidth(ringStyle)
    ctx.lineCap = 'round'

    // Soft glow applied only to the accent (value) arc when requested.
    const applyAccentGlow = () => {
      if (!accentGlow) return
      ctx.shadowColor = withAlpha(accent, 0.85)
      ctx.shadowBlur = 6
    }
    const clearGlow = () => {
      ctx.shadowColor = 'transparent'
      ctx.shadowBlur = 0
    }

    if (ringStyle === 'split-track') {
      // Dim full track
      ctx.strokeStyle = withAlpha(track || text, 0.25)
      ctx.lineWidth = trackWidth
      ctx.beginPath()
      ctx.arc(cx, cy, trackR, startAngle, endAngle)
      ctx.stroke()
      // Accent arc from midpoint to current value (bipolar split at center)
      const midAngle = startAngle + (endAngle - startAngle) * 0.5
      const arcFrom = Math.min(midAngle, valueAngle)
      const arcTo = Math.max(midAngle, valueAngle)
      ctx.save()
      applyAccentGlow()
      ctx.strokeStyle = accent
      ctx.lineWidth = trackWidth + 0.5
      ctx.beginPath()
      ctx.arc(cx, cy, trackR, arcFrom, arcTo)
      ctx.stroke()
      ctx.restore()
      clearGlow()
    } else {
      ctx.strokeStyle = withAlpha(track || text, ringStyle === 'thin-line' ? 0.45 : 0.62)
      ctx.lineWidth = trackWidth
      ctx.beginPath()
      ctx.arc(cx, cy, trackR, startAngle, endAngle)
      ctx.stroke()

      ctx.save()
      applyAccentGlow()
      ctx.strokeStyle = accent
      ctx.lineWidth = ringStyle === 'metered-arc' ? trackWidth + 1 : trackWidth
      ctx.beginPath()
      ctx.arc(cx, cy, trackR, startAngle, valueAngle)
      ctx.stroke()
      ctx.restore()
    }
    ctx.lineCap = 'butt'
  }

  drawPointer(ctx, {
    cx,
    cy,
    knobR,
    angle: valueAngle,
    pointerStyle,
    accent,
    text,
  })
}

// ── Modulation ring geometry ─────────────────────────────────────────────────
// The ring sits INSIDE the value arc: the hollow centre of the rotary-ring
// glyph, or just inside the track on the classic cap. Exported because the ring
// drag hit-tests against exactly this radius — draw and hit-test must never be
// able to drift apart.
export const MOD_RING_WIDTH = 2.5
export const MOD_RING_HIT_PAD = 3.5

// The depth handle — a small grabbable node at the ring's upper-left, the way
// Serum marks a modulated knob. Dragging it sets the route's amount. A fixed
// angle (not one that tracks the depth) keeps it a predictable grab point.
export const MOD_HANDLE_ANGLE = Math.PI * 1.25   // 225° — upper-left ("top-left")
export const MOD_HANDLE_R = 3.2                  // drawn node radius
export const MOD_HANDLE_HIT_R = 7                 // generous grab radius

export function modRingRadius(size /* , glyph, accentGlow */) {
  // The modulation ring hugs the knob's rim, just outside the value arc, so it
  // reads as a ring AROUND the knob (Serum-style) rather than a faint inner
  // circle. Kept a hair inside outerR so the stroke + handle stay on-canvas.
  const outerR = size / 2 - 2
  return Math.max(2, outerR - 0.5)
}

// Canvas-space centre of the depth handle.
export function modHandleCenter(size, glyph, accentGlow = false) {
  const c = size / 2
  const r = modRingRadius(size, glyph, accentGlow)
  return { x: c + Math.cos(MOD_HANDLE_ANGLE) * r, y: c + Math.sin(MOD_HANDLE_ANGLE) * r }
}

// True when a pointer event landed in the ring's radial band. Uses the canvas's
// own rect, so it is correct under panel scroll and zoom.
export function hitsModRing(e, size, glyph, accentGlow = false) {
  const rect = e.currentTarget?.getBoundingClientRect?.()
  if (!rect || !(rect.width > 0)) return false
  const scale = size / rect.width
  const dx = (e.clientX - rect.left) * scale - size / 2
  const dy = (e.clientY - rect.top) * scale - size / 2
  const r = Math.sqrt(dx * dx + dy * dy)
  const ringR = modRingRadius(size, glyph, accentGlow)
  return Math.abs(r - ringR) <= MOD_RING_HIT_PAD
}

// True when a pointer event landed on the depth handle. A generous radius makes
// the small node easy to grab; it takes priority over the ring band.
export function hitsModHandle(e, size, glyph, accentGlow = false) {
  const rect = e.currentTarget?.getBoundingClientRect?.()
  if (!rect || !(rect.width > 0)) return false
  const scale = size / rect.width
  const { x, y } = modHandleCenter(size, glyph, accentGlow)
  const px = (e.clientX - rect.left) * scale
  const py = (e.clientY - rect.top) * scale
  return Math.hypot(px - x, py - y) <= MOD_HANDLE_HIT_R
}

function drawModRing(ctx, {
  cx, cy, radius, startAngle, totalSweep, active, highlight, from, to,
  valueFraction, accent,
}) {
  ctx.save()
  ctx.lineCap = 'butt'

  // Drop-target outline — the whole ring track, so an unrouted knob still shows
  // where the card is about to land.
  if (highlight) {
    ctx.strokeStyle = withAlpha(accent, 0.55)
    ctx.lineWidth = MOD_RING_WIDTH
    ctx.setLineDash([3, 3])
    ctx.beginPath()
    safeArc(ctx, cx, cy, radius, startAngle, startAngle + totalSweep)
    ctx.stroke()
    ctx.setLineDash([])
  }

  if (active) {
    const a = startAngle + totalSweep * Math.max(0, Math.min(1, from))
    const b = startAngle + totalSweep * Math.max(0, Math.min(1, to))
    ctx.strokeStyle = accent
    ctx.lineWidth = MOD_RING_WIDTH
    ctx.beginPath()
    safeArc(ctx, cx, cy, radius, Math.min(a, b), Math.max(a, b))
    ctx.stroke()

    // Base tick at the knob's current value — the point the range is measured
    // from. Without it a symmetric bipolar ring gives no clue where zero is.
    const baseAngle = startAngle + totalSweep * Math.max(0, Math.min(1, valueFraction))
    const inner = Math.max(0, radius - MOD_RING_WIDTH)
    const outer = radius + MOD_RING_WIDTH
    ctx.strokeStyle = withAlpha(accent, 0.9)
    ctx.lineWidth = 1.2
    ctx.beginPath()
    ctx.moveTo(cx + Math.cos(baseAngle) * inner, cy + Math.sin(baseAngle) * inner)
    ctx.lineTo(cx + Math.cos(baseAngle) * outer, cy + Math.sin(baseAngle) * outer)
    ctx.stroke()

    // Depth handle — a small ring-with-a-dot node at the upper-left, the grab
    // point for setting the amount (drag up/down or left/right).
    const hx = cx + Math.cos(MOD_HANDLE_ANGLE) * radius
    const hy = cy + Math.sin(MOD_HANDLE_ANGLE) * radius
    ctx.shadowColor = withAlpha(accent, 0.9)
    ctx.shadowBlur = 4
    ctx.fillStyle = accent
    ctx.beginPath()
    ctx.arc(hx, hy, MOD_HANDLE_R, 0, Math.PI * 2)
    ctx.fill()
    ctx.shadowBlur = 0
    // Punch a dark hole so it reads as a ring, then a small centre dot.
    ctx.fillStyle = 'rgba(6, 8, 16, 0.92)'
    ctx.beginPath()
    ctx.arc(hx, hy, Math.max(0.5, MOD_HANDLE_R - 1.4), 0, Math.PI * 2)
    ctx.fill()
    ctx.fillStyle = accent
    ctx.beginPath()
    ctx.arc(hx, hy, 1, 0, Math.PI * 2)
    ctx.fill()
  }
  ctx.restore()
}

export function getRotaryRingGeometry({
  cx,
  cy,
  outerR,
  startAngle,
  endAngle,
  valueAngle,
  accentGlow = false,
}) {
  const glowPad = accentGlow ? 4 : 1
  const ringWidth = Math.max(2.5, Math.min(7, outerR * 0.3))
  const ringR = outerR - ringWidth / 2 - glowPad
  const innerR = Math.max(1, ringR - ringWidth / 2 - 1.5)
  const markerInner = ringR - ringWidth / 2 - 1
  const markerOuter = ringR + ringWidth / 2 + 1
  const markerHalfWidth = Math.max(1, ringWidth * 0.24)
  const radialX = Math.cos(valueAngle)
  const radialY = Math.sin(valueAngle)
  const tangentX = -radialY
  const tangentY = radialX
  const point = (radius, tangentOffset) => ({
    x: cx + radialX * radius + tangentX * tangentOffset,
    y: cy + radialY * radius + tangentY * tangentOffset,
  })

  return {
    startAngle,
    endAngle,
    valueAngle,
    ringWidth,
    ringR,
    innerR,
    marker: [
      point(markerInner, -markerHalfWidth),
      point(markerOuter, -markerHalfWidth),
      point(markerOuter, markerHalfWidth),
      point(markerInner, markerHalfWidth),
    ],
  }
}

function safeArc(ctx, x, y, r, startAngle, endAngle, anticlockwise) {
  if (!Number.isFinite(r) || r <= 0) return
  ctx.arc(x, y, r, startAngle, endAngle, anticlockwise)
}

function drawCap(ctx, { cx, cy, outerR, knobR, capStyle, depth, surface, text, border }) {
  const capSurface = normalizeCanvasColor(surface, '#172033')
  const capText = normalizeCanvasColor(text, '#cbd5e1')
  const capBorder = normalizeCanvasColor(border, withAlpha(capText, 0.28))

  ctx.save()
  if (depth === 'raised') {
    ctx.shadowColor = 'rgba(0, 0, 0, 0.42)'
    ctx.shadowBlur = 7
    ctx.shadowOffsetY = 3
  }

  const outerFill = ctx.createRadialGradient(cx - outerR * 0.28, cy - outerR * 0.36, 1, cx, cy, outerR)
  outerFill.addColorStop(0, withAlpha(capText, 0.18))
  outerFill.addColorStop(0.28, capSurface)
  outerFill.addColorStop(0.72, '#111827')
  outerFill.addColorStop(1, '#050812')
  ctx.fillStyle = outerFill
  ctx.beginPath()
  safeArc(ctx, cx, cy, outerR, 0, Math.PI * 2)
  ctx.fill()
  ctx.restore()

  ctx.strokeStyle = capBorder
  ctx.lineWidth = 1
  ctx.beginPath()
  safeArc(ctx, cx, cy, outerR, 0, Math.PI * 2)
  ctx.stroke()

  if (capStyle === 'soft-disk' || capStyle === 'hardware-cap' || capStyle === 'encoder-cap') {
    const innerFill = makeRadialFill(ctx, cx, cy, knobR, capSurface, capText)
    ctx.fillStyle = innerFill
    ctx.beginPath()
    safeArc(ctx, cx, cy, knobR, 0, Math.PI * 2)
    ctx.fill()

    ctx.strokeStyle = withAlpha(capText, 0.16)
    ctx.lineWidth = 1
    ctx.beginPath()
    safeArc(ctx, cx, cy, knobR - 0.5, 0, Math.PI * 2)
    ctx.stroke()

    ctx.strokeStyle = withAlpha(capText, 0.18)
    ctx.lineWidth = 1.2
    ctx.lineCap = 'round'
    ctx.beginPath()
    safeArc(ctx, cx, cy, knobR - 4, Math.PI * 1.12, Math.PI * 1.72)
    ctx.stroke()
    ctx.lineCap = 'butt'
  }

  if (capStyle === 'hardware-cap') {
    ctx.strokeStyle = withAlpha(capText, 0.2)
    ctx.lineWidth = 1
    ctx.beginPath()
    safeArc(ctx, cx, cy, knobR - 5, 0, Math.PI * 2)
    ctx.stroke()
  } else if (capStyle === 'encoder-cap') {
    ctx.strokeStyle = withAlpha(capText, 0.18)
    ctx.lineWidth = 1
    ctx.beginPath()
    safeArc(ctx, cx, cy, knobR - 7, 0, Math.PI * 2)  // negative at size<32 — safeArc skips
    ctx.stroke()
  } else if (depth === 'sunken') {
    ctx.strokeStyle = withAlpha(capText, 0.2)
    ctx.lineWidth = 1
    ctx.beginPath()
    safeArc(ctx, cx, cy, outerR - 4, 0, Math.PI * 2)
    ctx.stroke()
  }
}

function drawPointer(ctx, { cx, cy, knobR, angle, pointerStyle, accent, text }) {
  if (pointerStyle === 'none') return

  const px = cx + Math.cos(angle) * knobR
  const py = cy + Math.sin(angle) * knobR
  ctx.strokeStyle = accent
  ctx.fillStyle = accent
  ctx.lineCap = 'round'

  if (pointerStyle === 'dot') {
    ctx.beginPath()
    ctx.arc(px, py, 2.5, 0, Math.PI * 2)
    ctx.fill()
  } else if (pointerStyle === 'notch') {
    const inner = Math.max(0, knobR - 7)
    ctx.lineWidth = 2.4
    ctx.beginPath()
    ctx.moveTo(cx + Math.cos(angle) * inner, cy + Math.sin(angle) * inner)
    ctx.lineTo(px, py)
    ctx.stroke()
  } else if (pointerStyle === 'needle') {
    ctx.lineWidth = 1.5
    ctx.beginPath()
    ctx.moveTo(cx + Math.cos(angle + Math.PI) * 3, cy + Math.sin(angle + Math.PI) * 3)
    ctx.lineTo(px, py)
    ctx.stroke()
    ctx.fillStyle = withAlpha(text, 0.55)
    ctx.beginPath()
    ctx.arc(cx, cy, 2.5, 0, Math.PI * 2)
    ctx.fill()
  } else {
    const inner = knobR * 0.26
    const outer = knobR - 3
    ctx.lineWidth = 2.2
    ctx.beginPath()
    ctx.moveTo(cx + Math.cos(angle) * inner, cy + Math.sin(angle) * inner)
    ctx.lineTo(cx + Math.cos(angle) * outer, cy + Math.sin(angle) * outer)
    ctx.stroke()
  }
  ctx.lineCap = 'butt'
}

function drawTicks(ctx, { cx, cy, radius, startAngle, endAngle, tickStyle, tickDensity, color }) {
  if (tickStyle === 'none') return

  const numbered = tickStyle === 'numbered'
  const count = tickDensity === 'dense' ? 19 : tickDensity === 'sparse' ? 7 : 11
  const majorEvery = tickStyle === 'minor' ? 3 : 1
  // numbered: slightly more prominent than major — text labels are a future pass
  ctx.strokeStyle = withAlpha(color, numbered ? 0.55 : 0.44)
  ctx.lineCap = 'round'

  for (let i = 0; i < count; i += 1) {
    const t = count === 1 ? 0 : i / (count - 1)
    const angle = startAngle + (endAngle - startAngle) * t
    const major = i % majorEvery === 0
    const tickLen = major ? (numbered ? 6 : 4) : 2
    const inner = radius - tickLen
    ctx.lineWidth = major ? (numbered ? 1.6 : 1.2) : 0.8
    ctx.beginPath()
    ctx.moveTo(cx + Math.cos(angle) * inner, cy + Math.sin(angle) * inner)
    ctx.lineTo(cx + Math.cos(angle) * radius, cy + Math.sin(angle) * radius)
    ctx.stroke()
  }
}

function getTrackWidth(ringStyle) {
  if (ringStyle === 'thin-line') return 1.5
  if (ringStyle === 'metered-arc') return 3
  if (ringStyle === 'split-track') return 2
  return 2.5
}

function makeRadialFill(ctx, cx, cy, radius, surface, text) {
  const fillSurface = normalizeCanvasColor(surface, '#172033')
  const fillText = normalizeCanvasColor(text, '#cbd5e1')
  // Top-lit linear gradient — no centre blob that looks like a floating orb at small sizes.
  const gradient = ctx.createLinearGradient(cx, cy - radius, cx, cy + radius)
  gradient.addColorStop(0, withAlpha(fillText, 0.10))
  gradient.addColorStop(0.35, fillSurface)
  gradient.addColorStop(1, '#050810')
  return gradient
}

function readToken(cssVar, fallback, element, hardFallback) {
  const safeFallback = fallback || hardFallback || '#cbd5e1'
  if (!cssVar) return safeFallback
  const inherited = element && typeof getComputedStyle === 'function'
    ? getComputedStyle(element).getPropertyValue(cssVar).trim()
    : ''
  return inherited || tokenValue(cssVar) || safeFallback
}

function withAlpha(color, alpha) {
  const value = String(color || '').trim()
  if (!value || value.startsWith('var(')) return `rgba(203, 213, 225, ${alpha})`
  const hex = value.match(/^#([0-9a-f]{6})$/i)
  if (hex) {
    const n = Number.parseInt(hex[1], 16)
    const r = (n >> 16) & 255
    const g = (n >> 8) & 255
    const b = n & 255
    return `rgba(${r}, ${g}, ${b}, ${alpha})`
  }
  const rgb = value.match(/^rgb\(\s*([0-9.]+)\s*,\s*([0-9.]+)\s*,\s*([0-9.]+)\s*\)$/i)
  if (rgb) return `rgba(${rgb[1]}, ${rgb[2]}, ${rgb[3]}, ${alpha})`
  return value
}

function normalizeCanvasColor(color, fallback) {
  const value = String(color || '').trim()
  if (!value || value.startsWith('var(')) return fallback
  return value
}
