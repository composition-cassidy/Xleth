import { useRef, useEffect, useState, useCallback, useMemo } from 'react'
import { timelineEvents } from '../../timelineEvents.js'
import { drawEnvelope, downsamplePeaks3 } from '../../utils/waveformRenderer.js'
import { tokenValue } from '../../theming/tokenValue.ts'
import { useThemeEpoch } from '../../theming/useThemeEpoch.js'
import { uiCanvasFont } from '../../styles/typography.js'
import { snapToZeroCrossing } from './zeroCrossing.js'
import { hintAttrs, requestHintRefresh } from '../../ui-kit'
import { formatTime, sampleCountText } from './samplerFormat.js'
import { crossfadeLength, seamColumn } from './loopSeam.js'
import {
  HANDLE_NAMES, beginHandleDrag, handleReadout, moveHandleDrag, pickHandle, resetHandle,
} from './waveHandles.js'
import { envLevelAt, envShape } from './modulation/modTime.js'
import useSamplerModulationStore from '../../stores/samplerModulationStore.js'

const HANDLE_MODS = 'Drag: move · Shift: fine, placed exactly · Alt: no zero-crossing snap · Ctrl+click or double-click: reset'
// About 40 s at 48 kHz: the most audio held for the crossfade preview.
const SEAM_MAX_SAMPLES = 2_000_000

// ── View window ─────────────────────────────────────────────────────────────
// The editor used to map the WHOLE sample onto the canvas, permanently. At a
// typical 660px that is ~360 samples per pixel for a five-second sample, so a
// loop point — which is sample-accurate — could not be placed by dragging at
// all. Everything below is now expressed against a [start, len] window in
// sample units, and the peaks request follows it, so zooming in buys real
// resolution from the mipmap rather than just scaling a blurry picture.

// Never zoom past the point where one sample spans a quarter of the canvas;
// past that the envelope is just steps and the handles have nothing to sit on.
const MIN_SAMPLES_PER_PX = 1 / 4

// Height of the overview strip along the top: the whole file, with the current
// view window drawn on it. Without this, being zoomed in is disorienting —
// there is no other cue for where in the sample you are.
const OVERVIEW_H = 14

// Time ruler under the overview: ms (seconds past one second) across the visible
// window, a labelled tick at least RULER_MIN_LABEL_PX apart.
const RULER_H = 16
const RULER_MIN_LABEL_PX = 72
const RULER_STEPS_MS = [0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 30000, 60000, 120000]

// A CSS colour (#rgb, #rrggbb or rgb()/rgba()) with a new alpha, for canvas fills.
function withAlpha(color, a) {
  const c = String(color || '').trim()
  let r = 0; let g = 0; let b = 0
  if (c.startsWith('#')) {
    let h = c.slice(1)
    if (h.length === 3) h = h.split('').map((ch) => ch + ch).join('')
    const n = parseInt(h.slice(0, 6), 16)
    if (Number.isNaN(n)) return c
    r = (n >> 16) & 255; g = (n >> 8) & 255; b = n & 255
  } else {
    const m = /rgba?\(([^)]+)\)/.exec(c)
    if (!m) return c
    ;[r, g, b] = m[1].split(/[\s,/]+/).map(Number)
  }
  return `rgba(${r},${g},${b},${a})`
}

// -- Peaks retry budget ------------------------------------------------------
// Mipmap generation runs on a background thread, so a not-ready answer is
// normally worth re-asking. It is NOT worth re-asking forever: the engine
// returns the same not-ready shape for a slot that has no audio mapped at all,
// and an un-rebuilt addon predates the `mapped` flag that tells those apart.
// A ceiling means the worst case is a stale "unavailable" label, not a
// permanent 150ms RPC storm against a single-threaded worker.
const PEAKS_RETRY_FAST_MS = 150
const PEAKS_RETRY_SLOW_MS = 600
const PEAKS_RETRY_FAST_ATTEMPTS = 10   // ~1.5s of eager polling, then back off
const PEAKS_MAX_ATTEMPTS = 25          // ~10.5s total before giving up

export default function SamplerWaveform({
  regionId,
  slotIndex = 0, numSamples,
  loopEnabled, loopStart, loopEnd, loopMode = 0,
  onCommitLoopPoints,
  smpStart = 0, smpLength = 0, declickMs = 1.5,
  fadeInMs = 0, fadeOutMs = 0, sampleRate = 48000,
  crossfadeSamples = 0,
  onCommitSmpPoints,
  width: requestedWidth = 520, height: requestedHeight = 100,
  responsive = false,
  snapZero = true,
  onViewChange,
  // Set to this waveform's playhead draw function, (sample | null) => void, while mounted.
  playheadRef,
  // The slot's identity colour, as a CSS custom property NAME (resolved at draw time).
  colorVar = '--ui-value',
  // Project tempo, for a tempo-synced amp envelope.
  bpm = 140,
}) {
  const canvasRef = useRef(null)
  const playheadCanvasRef = useRef(null)
  const playPositionRef = useRef(null)
  const [responsiveWidth, setResponsiveWidth] = useState(0)
  const [responsiveHeight, setResponsiveHeight] = useState(0)
  const [peaks, setPeaks] = useState(null)
  const [loadError, setLoadError] = useState(false)
  // Distinct from loadError: the slot is fine, it just has nothing in it.
  const [slotEmpty, setSlotEmpty] = useState(false)
  // The mipmap's OWN rate/length. The peaks RPC takes seconds, so the view
  // window (samples) has to be converted with the rate of the buffer actually
  // being drawn — which is the baked buffer when PREP has run, not necessarily
  // the source file's rate.
  const [mipmapRate, setMipmapRate] = useState(0)
  const themeEpoch = useThemeEpoch()
  const width = responsive && responsiveWidth > 0 ? responsiveWidth : requestedWidth
  // Height follows the well too, not just width: the well now stretches to the
  // height of the column beside it, and a fixed-height canvas left a band of
  // dead space under the waveform for no reason.
  const height = responsive && responsiveHeight > 0 ? responsiveHeight : requestedHeight
  const waveH = Math.max(1, height - OVERVIEW_H - RULER_H)

  const [view, setView] = useState({ start: 0, len: 0 })
  const viewRef = useRef(view)
  viewRef.current = view

  // A view of len 0 means "not initialised yet" — resolve it to the whole
  // sample as soon as one is known, and re-fit whenever the sample changes
  // underneath us (slot switch, swap, PREP bake landing).
  useEffect(() => {
    setView({ start: 0, len: numSamples })
  }, [numSamples, slotIndex, regionId])

  const effRate = mipmapRate > 0 ? mipmapRate : (sampleRate > 0 ? sampleRate : 48000)
  const viewLen = view.len > 0 ? view.len : numSamples
  const viewStart = Math.max(0, Math.min(view.start, Math.max(0, numSamples - 1)))
  const zoomed = numSamples > 0 && viewLen < numSamples

  // ── Amp envelope (Env 1) ───────────────────────────────────────────────────
  // Every note's level follows it, so the waveform is drawn through it: the
  // shaped signal over a ghost of the raw one, and the envelope as a line, from
  // the trim start to the end of the first pass (the loop end when a loop plays,
  // else the trim end), key held. Null when it is flat (level 1 throughout).
  const ampEnvCfg = useSamplerModulationStore((st) => st.config?.envs?.[0])
  const ampShape = useMemo(() => {
    if (!ampEnvCfg) return null
    const sh = envShape(ampEnvCfg, bpm)
    return (sh.delaySec <= 0 && sh.attackSec <= 0 && sh.sustain >= 1) ? null : sh
  }, [ampEnvCfg, bpm])

  // ── Loop seam audio ────────────────────────────────────────────────────────
  // The crossfade zone of a Forward loop shows what plays there: the two reads
  // mixed (loopSeam.js). The whole slot is held here, so the picture follows a
  // crossfade, loop or trim drag with no fetch in between.
  // shortcut: slots over SEAM_MAX_SAMPLES draw the curves without the mixed
  // audio; fetch only the two windows if long loops ever need it.
  const wantSeam = loopEnabled && loopMode === 0 && numSamples > 0 && numSamples <= SEAM_MAX_SAMPLES
  const [seam, setSeam] = useState(null)
  const [audioEpoch, setAudioEpoch] = useState(0)
  useEffect(() => {
    if (!regionId || !wantSeam) { setSeam(null); return undefined }
    let cancelled = false
    Promise.resolve(window.xleth?.waveform?.getRawSamples?.(regionId, 0, numSamples, -1, slotIndex))
      .then((res) => {
        if (cancelled) return
        setSeam(res?.samples?.length === numSamples ? res.samples : null)
      })
      .catch(() => { if (!cancelled) setSeam(null) })
    return () => { cancelled = true }
  }, [regionId, slotIndex, wantSeam, numSamples, audioEpoch])

  useEffect(() => {
    if (!responsive || typeof ResizeObserver === 'undefined') return undefined
    const container = canvasRef.current?.parentElement
    if (!container) return undefined

    const update = (nextWidth, nextHeight) => {
      const w = Math.max(1, Math.round(nextWidth))
      const h = Math.max(1, Math.round(nextHeight))
      setResponsiveWidth((current) => current === w ? current : w)
      setResponsiveHeight((current) => current === h ? current : h)
    }
    update(container.clientWidth, container.clientHeight)

    const observer = new ResizeObserver((entries) => {
      if (entries[0]) update(entries[0].contentRect.width, entries[0].contentRect.height)
    })
    observer.observe(container)
    return () => observer.disconnect()
  }, [responsive])

  // Loop marker drag state
  const loopDragRef = useRef(null)
  const [loopDrag, setLoopDrag] = useState(null)

  // Trim marker drag state
  const smpDragRef = useRef(null)
  const [smpDrag, setSmpDrag] = useState(null)

  // Pan drag state (a drag on empty canvas scrolls the view).
  const panRef = useRef(null)

  // The handle under the pointer (waveHandles.js ids), and a counter a reset
  // bumps so a snap still in flight from the same clicks cannot overwrite it.
  const [hover, setHover] = useState(null)
  const commitSeqRef = useRef(0)

  // ── Peaks fetch, scoped to the view window ─────────────────────────────────
  // One cancellation token for EVERY chain, not one per call site. Handing the
  // change-listener its own `{cancelled}` object meant no cleanup path could
  // ever reach it, so each `timeline-sampler-changed` event left behind a
  // retry loop that outlived the component — they stack, and they never stop.
  const fetchSignalRef = useRef({ cancelled: false })

  // Supersede every chain started so far and hand out a fresh token.
  const restartFetch = useCallback(() => {
    fetchSignalRef.current.cancelled = true
    const signal = { cancelled: false }
    fetchSignalRef.current = signal
    return signal
  }, [])

  useEffect(() => () => { fetchSignalRef.current.cancelled = true }, [])

  const fetchPeaks = useCallback(async (signal, attempt = 0) => {
    if (!regionId) { setLoadError(true); return }
    const v = viewRef.current
    const len = v.len > 0 ? v.len : numSamples
    // Until a length is known, ask for the whole sample (endTime < 0).
    const haveWindow = len > 0 && numSamples > 0
    const rate = mipmapRate > 0 ? mipmapRate : (sampleRate > 0 ? sampleRate : 48000)
    const startTime = haveWindow ? (v.start / rate) : 0
    const endTime = haveWindow ? ((v.start + len) / rate) : -1
    try {
      const data = await window.xleth?.waveform?.getRegionPeaks?.(
        regionId, startTime, endTime, width, -1, slotIndex)
      if (signal?.cancelled) return
      if (data && data.ready && data.peaks?.length > 0) {
        setPeaks(data.peaks)  // stride-3 [min,max,rms,...]
        if (data.sampleRate > 0) setMipmapRate(data.sampleRate)
        setSlotEmpty(false)
        setLoadError(false)
      } else if (data && data.mapped === false) {
        // Nothing is mapped into this region/slot. No amount of waiting fixes
        // that, so say so instead of polling. Strict `=== false` on purpose:
        // an addon built before the flag existed reports undefined and falls
        // through to the retry path below, which now terminates on its own.
        setSlotEmpty(true)
        setLoadError(true)
      } else if (data && !data.ready) {
        // Mipmap still generating — retry on a budget.
        if (attempt >= PEAKS_MAX_ATTEMPTS) { setLoadError(true); return }
        const delay = attempt < PEAKS_RETRY_FAST_ATTEMPTS
          ? PEAKS_RETRY_FAST_MS
          : PEAKS_RETRY_SLOW_MS
        setTimeout(() => {
          if (!signal?.cancelled) fetchPeaks(signal, attempt + 1)
        }, delay)
      } else {
        setLoadError(true)
      }
    } catch { if (!signal?.cancelled) setLoadError(true) }
  }, [regionId, width, slotIndex, numSamples, mipmapRate, sampleRate])

  useEffect(() => {
    const signal = restartFetch()
    fetchPeaks(signal)
    return () => { signal.cancelled = true }
  }, [fetchPeaks, restartFetch, viewStart, viewLen])

  // Re-fetch when audio data changes (swap / normalize / reverse / bake landing)
  useEffect(() => {
    if (!regionId) return
    const onChanged = (e) => {
      if (e.detail?.regionId && e.detail.regionId !== regionId) return
      // restartFetch, not a fresh local token: the audio changed, so whatever
      // the previous chain is still polling for is stale anyway.
      fetchPeaks(restartFetch())
      setAudioEpoch((n) => n + 1)
    }
    // 'timeline-waveform-invalidate' is all the browser's Swap Audio / Revert Audio announces.
    timelineEvents.addEventListener('timeline-sampler-changed', onChanged)
    timelineEvents.addEventListener('timeline-waveform-invalidate', onChanged)
    return () => {
      timelineEvents.removeEventListener('timeline-sampler-changed', onChanged)
      timelineEvents.removeEventListener('timeline-waveform-invalidate', onChanged)
    }
  }, [regionId, fetchPeaks, restartFetch])

  // ── Sample <-> pixel, through the view window ──────────────────────────────
  const sampleToX = useCallback((s) => {
    if (viewLen <= 0) return 0
    return ((s - viewStart) / viewLen) * width
  }, [viewStart, viewLen, width])

  const clampView = useCallback((start, len) => {
    if (numSamples <= 0) return { start: 0, len: 0 }
    const maxLen = numSamples
    const minLen = Math.max(1, Math.ceil(width * MIN_SAMPLES_PER_PX))
    const l = Math.max(Math.min(minLen, maxLen), Math.min(Math.round(len), maxLen))
    const s = Math.max(0, Math.min(Math.round(start), maxLen - l))
    return { start: s, len: l }
  }, [numSamples, width])

  // ── Render ─────────────────────────────────────────────────────────────────
  useEffect(() => {
    const c = canvasRef.current
    if (!c) return
    const dpr = window.devicePixelRatio || 1
    c.width  = width * dpr
    c.height = height * dpr
    c.style.width = `${width}px`
    c.style.height = `${height}px`
    const ctx = c.getContext('2d')
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0)

    // Colours: read at draw time (never at module scope). Chrome stays neutral;
    // the waveform carries the slot's identity colour, the loop and crossfade the
    // value colour, handles and the playhead ink.
    const g0 = tokenValue('--ui-g0')
    const g4 = tokenValue('--ui-g4')
    const ink = tokenValue('--ui-ink')
    const ink2 = tokenValue('--ui-ink-2')
    const ink3 = tokenValue('--ui-ink-3')
    const value = tokenValue('--ui-value')
    const slotCol = tokenValue(colorVar) || value

    // Background
    ctx.fillStyle = g0
    ctx.fillRect(0, 0, width, height)

    if (!peaks) {
      ctx.fillStyle = ink3
      ctx.font = uiCanvasFont('11px')
      ctx.textAlign = 'center'
      ctx.fillText(
        slotEmpty ? 'No sample in this slot'
          : loadError ? 'Waveform unavailable'
            : 'Loading…',
        width / 2, height / 2)
      return
    }

    // ── Ruler (time across the visible window) ───────────────────────────────
    if (numSamples > 0 && viewLen > 0 && effRate > 0) {
      const y0 = OVERVIEW_H
      const viewMs = (viewLen / effRate) * 1000
      const startMs = (viewStart / effRate) * 1000
      const pxPerMs = width / viewMs
      let step = RULER_STEPS_MS[RULER_STEPS_MS.length - 1]
      for (const s of RULER_STEPS_MS) { if (s * pxPerMs >= RULER_MIN_LABEL_PX) { step = s; break } }
      const minor = step / 5
      ctx.strokeStyle = g4
      ctx.lineWidth = 1
      ctx.beginPath()
      ctx.moveTo(0, y0 + RULER_H - 0.5)
      ctx.lineTo(width, y0 + RULER_H - 0.5)
      ctx.stroke()
      if (minor * pxPerMs >= 6) {
        ctx.beginPath()
        for (let t = Math.ceil(startMs / minor) * minor; t <= startMs + viewMs; t += minor) {
          const x = Math.round((t - startMs) * pxPerMs) + 0.5
          ctx.moveTo(x, y0 + RULER_H - 4)
          ctx.lineTo(x, y0 + RULER_H)
        }
        ctx.stroke()
      }
      ctx.strokeStyle = ink3
      ctx.fillStyle = ink2
      ctx.font = uiCanvasFont('10px')
      ctx.textAlign = 'left'
      ctx.textBaseline = 'top'
      ctx.beginPath()
      for (let t = Math.ceil(startMs / step - 1e-9) * step; t <= startMs + viewMs; t += step) {
        const x = Math.round((t - startMs) * pxPerMs) + 0.5
        ctx.moveTo(x, y0 + 2)
        ctx.lineTo(x, y0 + RULER_H)
        const tr = Math.round(t * 1000) / 1000
        ctx.fillText(tr < 1000 ? `${tr.toFixed(step < 1 ? 1 : 0)} ms` : formatTime(tr), x + 3, y0 + 3)
      }
      ctx.stroke()
      ctx.textBaseline = 'alphabetic'
    }

    // Everything below the overview strip and the ruler is the editable
    // waveform; shift the origin once rather than offsetting every call site.
    ctx.save()
    ctx.translate(0, OVERVIEW_H + RULER_H)

    // Waveform (envelope + RMS body via the shared renderer), in the slot colour.
    const ds   = downsamplePeaks3(peaks, width)
    const cols = Math.floor(ds.length / 3)
    const mid  = waveH / 2

    // Amp envelope level at a sample index, key held: along the sample until the
    // end of the first pass (the loop end when a loop plays), then held at the
    // level the note gets there with (the tail after a loop is only reached
    // later, on release). 1 outside the trim.
    const envStart = smpDrag?.start ?? smpStart
    const envTrimEnd = smpDrag != null ? smpDrag.end : (smpLength > 0 ? smpStart + smpLength : numSamples)
    const loopS = loopDrag?.start ?? loopStart
    const loopE = loopDrag?.end ?? (loopEnd || numSamples)
    const envEnd = loopEnabled ? Math.min(envTrimEnd, loopE) : envTrimEnd
    // The handle being dragged, else the one under the pointer: drawn heavier, with its value beside it.
    const hot = smpDragRef.current?.handle ?? loopDragRef.current?.handle ?? hover
    const levelAt = (smp) => (ampShape && smp >= envStart && smp < envTrimEnd && effRate > 0
      ? envLevelAt(ampShape, (Math.min(smp, envEnd) - envStart) / effRate) : 1)

    if (ampShape && cols > 0) {
      // The raw signal as a neutral ghost; in the slot colour, what the envelope leaves of it.
      drawEnvelope(ctx, ds, 0, 0, width, waveH, 0, cols, withAlpha(ink, 0.08), withAlpha(ink, 0.14))
      const shaped = new Float32Array(ds.length)
      for (let j = 0; j < cols; j++) {
        const g = levelAt(viewStart + ((j + 0.5) / cols) * viewLen)
        shaped[j * 3] = ds[j * 3] * g
        shaped[j * 3 + 1] = ds[j * 3 + 1] * g
        shaped[j * 3 + 2] = ds[j * 3 + 2] * g
      }
      drawEnvelope(ctx, shaped, 0, 0, width, waveH, 0, cols, withAlpha(slotCol, 0.45), slotCol)
    } else {
      drawEnvelope(
        ctx, ds,
        0, 0, width, waveH,
        0, cols,
        withAlpha(slotCol, 0.45),  // envelope
        slotCol,                   // RMS body
      )
    }

    // Centre line
    ctx.strokeStyle = g4
    ctx.lineWidth = 1
    ctx.beginPath()
    ctx.moveTo(0, mid + 0.5)
    ctx.lineTo(width, mid + 0.5)
    ctx.stroke()

    // ── Trim (start / length), declick and fades ─────────────────────────────
    if (numSamples > 0) {
      const liveSmpStart  = smpDrag?.start ?? smpStart
      const liveSmpLength = smpDrag != null ? (smpDrag.end - smpDrag.start) : smpLength
      const effectiveEnd  = liveSmpStart + (liveSmpLength > 0 ? liveSmpLength : numSamples - liveSmpStart)
      const xTrimStart    = sampleToX(liveSmpStart)
      const xTrimEnd      = sampleToX(effectiveEnd)

      // Outside the trim the waveform dims toward the ground.
      ctx.fillStyle = withAlpha(g0, 0.7)
      if (xTrimStart > 0)     ctx.fillRect(0,        0, Math.min(xTrimStart, width), waveH)
      if (xTrimEnd   < width) ctx.fillRect(Math.max(0, xTrimEnd), 0, width - Math.max(0, xTrimEnd), waveH)

      const pxPerSample = viewLen > 0 ? width / viewLen : 0

      // Declick: the Hann edge, in samples so it scales with zoom.
      const declickSamples = Math.max(0, (declickMs / 1000) * effRate)
      const fadeWidth = declickSamples * pxPerSample
      if (fadeWidth > 0.5) {
        const fadeInGrad = ctx.createLinearGradient(xTrimStart, 0, xTrimStart + fadeWidth, 0)
        fadeInGrad.addColorStop(0, withAlpha(g0, 0.55))
        fadeInGrad.addColorStop(1, withAlpha(g0, 0))
        ctx.fillStyle = fadeInGrad
        ctx.fillRect(xTrimStart, 0, fadeWidth, waveH)
        const fadeOutGrad = ctx.createLinearGradient(xTrimEnd - fadeWidth, 0, xTrimEnd, 0)
        fadeOutGrad.addColorStop(0, withAlpha(g0, 0))
        fadeOutGrad.addColorStop(1, withAlpha(g0, 0.55))
        ctx.fillStyle = fadeOutGrad
        ctx.fillRect(xTrimEnd - fadeWidth, 0, fadeWidth, waveH)
      }

      // Fades are linear gain ramps: drawn as the ramp itself, with the part of
      // the waveform the ramp removes dimmed above it.
      const ramp = (x0, x1, rising) => {
        if (Math.abs(x1 - x0) < 0.5) return
        ctx.fillStyle = withAlpha(g0, 0.5)
        ctx.beginPath()
        ctx.moveTo(x0, 0)
        ctx.lineTo(x1, 0)
        ctx.lineTo(rising ? x0 : x1, waveH)
        ctx.closePath()
        ctx.fill()
        ctx.strokeStyle = ink2
        ctx.lineWidth = 1
        ctx.beginPath()
        ctx.moveTo(x0, rising ? waveH : 0)
        ctx.lineTo(x1, rising ? 0 : waveH)
        ctx.stroke()
      }
      if (fadeInMs > 0 && effRate > 0) {
        const fiPx = Math.min((fadeInMs / 1000) * effRate * pxPerSample, xTrimEnd - xTrimStart)
        if (fiPx > 0.5) ramp(xTrimStart, xTrimStart + fiPx, true)
      }
      if (fadeOutMs > 0 && effRate > 0) {
        const foPx = Math.min((fadeOutMs / 1000) * effRate * pxPerSample, xTrimEnd - xTrimStart)
        if (foPx > 0.5) ramp(xTrimEnd - foPx, xTrimEnd, false)
      }

      // Trim start / end: an ink line with a square bracket cap at the TOP that
      // points into the trim, and the word. Heavier while hovered or dragged.
      ctx.strokeStyle = ink
      ctx.fillStyle = ink
      for (const [id, x, into] of [['smpStart', xTrimStart, 1], ['smpEnd', xTrimEnd, -1]]) {
        if (x < -12 || x > width + 12) continue
        const on = hot === id
        const lx = Math.round(x) + 0.5
        ctx.lineWidth = on ? 3 : 2
        ctx.beginPath()
        ctx.moveTo(lx, 0)
        ctx.lineTo(lx, waveH)
        ctx.stroke()
        const capW = on ? 12 : 8
        ctx.fillRect(into > 0 ? lx - 1 : lx + 1 - capW, 0, capW, on ? 6 : 4)
      }
      if (xTrimEnd - xTrimStart > 80 && xTrimEnd > 40 && xTrimEnd <= width + 12) {
        ctx.fillStyle = ink2
        ctx.font = uiCanvasFont('10px')
        ctx.textAlign = 'right'
        ctx.fillText('Trim', Math.min(xTrimEnd, width) - 12, 12)
        ctx.textAlign = 'left'
      }
    }

    // ── Loop region ───────────────────────────────────────────────────────────
    // Always drawn: a loop that does not play is dashed and hollow, so its points
    // are still seen (and can be set) before the slot is switched to Loop.
    if (numSamples > 0) {
      const lsSamples = loopS
      const leSamples = loopE
      const xStart = sampleToX(lsSamples)
      const xEnd   = sampleToX(leSamples)
      const xTS = sampleToX(envStart)
      const xTE = sampleToX(envTrimEnd)
      const loopCol = loopEnabled ? value : ink3

      if (loopEnabled) {
        ctx.fillStyle = withAlpha(value, 0.1)
        ctx.fillRect(xStart, 0, Math.max(0, xEnd - xStart), waveH)
      }

      // Loop handles: a line with a triangular flag at the BOTTOM that points into
      // the loop. On a trim line the loop keeps to the lower half (the half that
      // grabs it, waveHandles.js), so both read; an idle loop there is its flag only.
      ctx.strokeStyle = loopCol
      ctx.fillStyle = loopCol
      for (const [id, x, into] of [['loopStart', xStart, 1], ['loopEnd', xEnd, -1]]) {
        if (x < -12 || x > width + 12) continue
        const on = hot === id
        const lx = Math.round(x) + 0.5
        const onTrim = Math.abs(x - xTS) < 2 || Math.abs(x - xTE) < 2
        const flag = on ? 12 : 8
        ctx.lineWidth = loopEnabled ? (on ? 3 : 2) : (on ? 2 : 1)
        ctx.setLineDash(loopEnabled ? [] : [2, 3])
        ctx.beginPath()
        ctx.moveTo(lx, onTrim ? (loopEnabled ? waveH / 2 : waveH - flag) : 0)
        ctx.lineTo(lx, waveH)
        ctx.stroke()
        ctx.setLineDash([])
        ctx.beginPath()
        ctx.moveTo(lx, waveH - flag)
        ctx.lineTo(lx + into * flag, waveH)
        ctx.lineTo(lx, waveH)
        ctx.closePath()
        if (loopEnabled) ctx.fill()
        else { ctx.lineWidth = 1; ctx.stroke() }
      }
      if (xEnd - xStart > 80 && xStart < width - 40 && xStart >= -12) {
        ctx.fillStyle = loopEnabled ? value : ink3
        ctx.font = uiCanvasFont('10px')
        ctx.textAlign = 'left'
        ctx.fillText(loopEnabled ? 'Loop' : 'Loop off', Math.max(xStart, 0) + 12, waveH - 4)
      }

      // ── Crossfade, drawn as its actual shape ──────────────────────────────
      // The engine (Sampler.cpp) crossfades over [loopEnd - N, loopEnd] with an
      // equal-power quarter-sine: the outgoing audio by cos(p·π/2), the incoming
      // audio, read from [loopStart, loopStart + N], by sin(p·π/2); the wrap then
      // lands at loopStart + N. N is clamped like the engine clamps it.
      // Ping-pong reflects at the ends instead, so it has no crossfade to draw.
      if (loopEnabled) {
        const xfSrc = crossfadeLength({
          crossfadeSamples, loopStart: lsSamples, loopEnd: leSamples, loopMode,
          trimStart: smpDrag?.start ?? smpStart,
          trimEnd: smpDrag != null ? smpDrag.end : (smpLength > 0 ? smpStart + smpLength : numSamples),
        })
        if (xfSrc > 0) {
          const xfPx = xfSrc * (viewLen > 0 ? width / viewLen : 0)
          const aStartX = xEnd - xfPx
          const effStartX = xStart + xfPx
          ctx.save()
          // Where the incoming audio is read from.
          ctx.fillStyle = withAlpha(value, 0.08)
          ctx.fillRect(xStart, 0, xfPx, waveH)
          // The crossfade zone and its two gain curves (top = full level).
          ctx.fillStyle = withAlpha(value, 0.12)
          ctx.fillRect(aStartX, 0, xfPx, waveH)
          // What plays there (Forward): the two reads mixed, on the waveform's
          // own columns and drawn by the same routine, so the zone reads as one
          // more stretch of waveform (through the amp envelope like the rest).
          if (seam && cols > 0 && lsSamples + xfSrc <= seam.length) {
            const zone = new Float32Array(ds.length)
            const smpPerCol = viewLen / cols
            for (let j = 0; j < cols; j++) {
              const s0 = viewStart + j * smpPerCol
              const c = seamColumn(seam, lsSamples, leSamples, xfSrc, s0, s0 + smpPerCol)
              if (!c) continue
              const g = levelAt(s0)
              zone[j * 3] = c[0] * g
              zone[j * 3 + 1] = c[1] * g
              zone[j * 3 + 2] = c[2] * g
            }
            ctx.beginPath()
            ctx.rect(aStartX, 0, xfPx, waveH)
            ctx.clip()
            ctx.fillStyle = g0
            ctx.fillRect(aStartX, 0, xfPx, waveH)
            ctx.fillStyle = withAlpha(value, 0.22)
            ctx.fillRect(aStartX, 0, xfPx, waveH)
            drawEnvelope(ctx, zone, 0, 0, width, waveH, 0, cols, withAlpha(slotCol, 0.45), slotCol)
            ctx.restore()
            ctx.save()
          }
          const steps = Math.max(8, Math.min(96, Math.round(xfPx / 2)))
          ctx.lineWidth = 1.5
          ctx.strokeStyle = value
          ctx.beginPath()
          for (let i = 0; i <= steps; i++) {
            const p = i / steps
            const x = aStartX + p * xfPx
            const y = (1 - Math.cos(p * Math.PI / 2)) * waveH
            if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
          }
          ctx.stroke()
          ctx.strokeStyle = ink2
          ctx.beginPath()
          for (let i = 0; i <= steps; i++) {
            const p = i / steps
            const x = aStartX + p * xfPx
            const y = (1 - Math.sin(p * Math.PI / 2)) * waveH
            if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y)
          }
          ctx.stroke()
          // The effective wrap point.
          ctx.strokeStyle = value
          ctx.lineWidth = 1
          ctx.setLineDash([3, 3])
          ctx.beginPath()
          ctx.moveTo(Math.round(effStartX) + 0.5, 0)
          ctx.lineTo(Math.round(effStartX) + 0.5, waveH)
          ctx.stroke()
          ctx.setLineDash([])
          ctx.restore()
        }
      }
    }

    // ── Amp envelope line (top = full level, like the crossfade curves) ─────────
    if (ampShape && numSamples > 0 && envEnd > envStart && effRate > 0) {
      const x0 = Math.max(0, sampleToX(envStart))
      const x1 = Math.min(width, sampleToX(envEnd))
      if (x1 > x0) {
        ctx.strokeStyle = ink
        ctx.lineWidth = 1.5
        ctx.beginPath()
        for (let x = x0, first = true; x <= x1; x += 2, first = false) {
          const y = (1 - levelAt(viewStart + (x / width) * viewLen)) * (waveH - 2) + 1
          if (first) ctx.moveTo(x, y); else ctx.lineTo(x, y)
        }
        ctx.stroke()
        ctx.fillStyle = ink2
        ctx.font = uiCanvasFont('10px')
        ctx.textAlign = 'left'
        ctx.fillText('Env 1', x0 + 4, 12)
      }
    }

    // ── Handle readout ───────────────────────────────────────────────────────
    // The hovered or dragged handle's value (time and samples) and the span it
    // bounds, beside it: at the top for trim, at the bottom for the loop.
    if (hot && numSamples > 0) {
      const isTrim = hot.startsWith('smp')
      const span = isTrim ? { start: envStart, end: envTrimEnd } : { start: loopS, end: loopE }
      const text = handleReadout(hot, span, effRate)
      ctx.font = uiCanvasFont('10px')
      const tw = (ctx.measureText(text)?.width ?? 0) + 8
      const hx = sampleToX(hot.endsWith('Start') ? span.start : span.end)
      const bx = Math.max(0, Math.min(width - tw, hx + 10 + tw > width ? hx - 10 - tw : hx + 10))
      const by = isTrim ? 8 : waveH - 26
      ctx.fillStyle = g0
      ctx.fillRect(bx, by, tw, 15)
      ctx.strokeStyle = isTrim ? ink2 : value
      ctx.lineWidth = 1
      ctx.strokeRect(Math.round(bx) + 0.5, by + 0.5, tw - 1, 14)
      ctx.fillStyle = ink
      ctx.textAlign = 'left'
      ctx.fillText(text, bx + 4, by + 11)
    }

    ctx.restore()

    // ── Overview strip ───────────────────────────────────────────────────────
    // The whole file as a flat bar: the trim in the slot colour, the visible
    // window as an outlined box.
    if (numSamples > 0) {
      ctx.fillStyle = withAlpha(ink, 0.05)
      ctx.fillRect(0, 0, width, OVERVIEW_H - 1)

      const tStart = (smpDrag?.start ?? smpStart) / numSamples * width
      const tLen = smpLength > 0 ? smpLength : numSamples - smpStart
      const tEnd = ((smpDrag != null ? smpDrag.end : smpStart + tLen) / numSamples) * width
      ctx.fillStyle = withAlpha(slotCol, 0.35)
      ctx.fillRect(tStart, 0, Math.max(1, tEnd - tStart), OVERVIEW_H - 1)

      const vx = (viewStart / numSamples) * width
      const vw = Math.max(2, (viewLen / numSamples) * width)
      ctx.fillStyle = withAlpha(ink, 0.12)
      ctx.fillRect(vx, 0, vw, OVERVIEW_H - 1)
      ctx.strokeStyle = ink2
      ctx.lineWidth = 1
      ctx.strokeRect(Math.round(vx) + 0.5, 0.5, Math.max(2, Math.round(vw) - 1), OVERVIEW_H - 2)

      ctx.strokeStyle = g4
      ctx.beginPath()
      ctx.moveTo(0, OVERVIEW_H - 0.5)
      ctx.lineTo(width, OVERVIEW_H - 0.5)
      ctx.stroke()
    }
  }, [peaks, loadError, slotEmpty, width, height, waveH,
      loopEnabled, loopStart, loopEnd, loopDrag,
      smpStart, smpLength, declickMs, smpDrag,
      fadeInMs, fadeOutMs, effRate,
      crossfadeSamples, sampleToX, viewStart, viewLen,
      colorVar, loopMode, ampShape, seam, hover,
      numSamples, themeEpoch])

  // ── Playhead ───────────────────────────────────────────────────────────────
  // On its own canvas over the waveform, so a tick costs one line and no render.
  // Only drawn when the engine actually reports a sounding voice for this
  // slot. Nothing is interpolated or simulated here: a playhead that guessed
  // would drift against the audio and be worse than none at all.
  const hasPeaks = !!peaks
  useEffect(() => {
    const c = playheadCanvasRef.current
    if (!c) return undefined
    const dpr = window.devicePixelRatio || 1
    c.width  = width * dpr
    c.height = height * dpr
    c.style.width = `${width}px`
    c.style.height = `${height}px`
    const ctx = c.getContext('2d')
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0)
    ctx.strokeStyle = tokenValue('--ui-ink')
    ctx.lineWidth = 1

    const drawPlayhead = (position) => {
      playPositionRef.current = position
      ctx.clearRect(0, 0, width, height)
      if (position == null || position < 0 || numSamples <= 0 || !hasPeaks) return
      const px = sampleToX(position)
      if (px < -1 || px > width + 1) return
      ctx.beginPath()
      ctx.moveTo(Math.round(px) + 0.5, OVERVIEW_H + RULER_H)
      ctx.lineTo(Math.round(px) + 0.5, OVERVIEW_H + RULER_H + waveH)
      ctx.stroke()
    }
    drawPlayhead(playPositionRef.current)
    if (!playheadRef) return undefined
    playheadRef.current = drawPlayhead
    return () => { playheadRef.current = null }
  }, [playheadRef, width, height, waveH, sampleToX, numSamples, hasPeaks, themeEpoch])

  // ── Shared helpers ──────────────────────────────────────────────────────────
  const getLocalX = useCallback((e) => {
    const rect = canvasRef.current?.getBoundingClientRect()
    if (!rect) return 0
    return e.clientX - rect.left
  }, [])

  const isOverOverview = useCallback((e) => {
    const rect = canvasRef.current?.getBoundingClientRect()
    if (!rect) return false
    return (e.clientY - rect.top) < OVERVIEW_H
  }, [])

  // ── Handles ─────────────────────────────────────────────────────────────────
  const trimEnd = smpLength > 0 ? smpStart + smpLength : numSamples

  // The handle under a pointer event, or null (waveHandles.js has the rule).
  const handleAt = useCallback((e) => {
    const rect = canvasRef.current?.getBoundingClientRect()
    if (!rect || numSamples <= 0 || isOverOverview(e)) return null
    return pickHandle({
      x: e.clientX - rect.left,
      y: e.clientY - rect.top - OVERVIEW_H - RULER_H,
      waveH,
      trimStartX: sampleToX(smpStart),
      trimEndX: sampleToX(trimEnd),
      loopStartX: sampleToX(loopStart),
      loopEndX: sampleToX(loopEnd || numSamples),
      loopActive: !!loopEnabled,
    })
  }, [numSamples, isOverOverview, waveH, sampleToX, smpStart, trimEnd, loopStart, loopEnd, loopEnabled])

  // Reset one handle (Ctrl+click or double-click): one commit.
  const resetOne = useCallback((handle) => {
    commitSeqRef.current += 1
    const next = resetHandle(handle, {
      smpStart, smpLength, loopStart, loopEnd: loopEnd || numSamples, numSamples,
    })
    if (handle.startsWith('smp')) onCommitSmpPoints?.(next)
    else onCommitLoopPoints?.(next)
  }, [smpStart, smpLength, loopStart, loopEnd, numSamples, onCommitSmpPoints, onCommitLoopPoints])

  // The hint bar names the handle under the pointer; off a handle it re-reads the canvas hint.
  const hintedRef = useRef(null)
  useEffect(() => {
    if (hover === hintedRef.current) return
    hintedRef.current = hover
    requestHintRefresh(hover ? { hint: `${HANDLE_NAMES[hover]}: drag to move it. Its value is printed beside it.`, mods: HANDLE_MODS } : null)
  }, [hover])

  // ── Zoom ────────────────────────────────────────────────────────────────────
  // Wheel zooms about the pointer, so the sample under the cursor stays put —
  // the only zoom that lets you keep a loop point in sight while you tighten
  // around it. Shift+wheel pans instead.
  const handleWheel = useCallback((e) => {
    if (numSamples <= 0) return
    e.preventDefault()
    const v = clampView(viewStart, viewLen)

    if (e.shiftKey) {
      const delta = (e.deltaY || e.deltaX) > 0 ? 1 : -1
      setView(clampView(v.start + delta * v.len * 0.15, v.len))
      return
    }

    const x = Math.max(0, Math.min(width, getLocalX(e)))
    const anchor = v.start + (x / width) * v.len
    const factor = (e.deltaY > 0) ? 1.25 : 0.8
    const nextLen = v.len * factor
    // Keep `anchor` under the cursor after the resize.
    const nextStart = anchor - (x / width) * nextLen
    setView(clampView(nextStart, nextLen))
  }, [numSamples, clampView, viewStart, viewLen, width, getLocalX])

  // Wheel must be a NON-PASSIVE native listener: React's synthetic onWheel is
  // registered passively, so preventDefault() there is ignored and the panel
  // scrolls behind the zoom.
  useEffect(() => {
    const c = canvasRef.current
    if (!c) return undefined
    c.addEventListener('wheel', handleWheel, { passive: false })
    return () => c.removeEventListener('wheel', handleWheel)
  }, [handleWheel])

  const zoomToFit = useCallback(() => {
    setView(clampView(0, numSamples))
  }, [clampView, numSamples])

  // Zoom to the trim selection — the single most common thing to want a close
  // look at, and otherwise a lot of wheel work to reach.
  const zoomToSelection = useCallback(() => {
    if (numSamples <= 0) return
    const len = smpLength > 0 ? smpLength : numSamples - smpStart
    if (len <= 0) return
    const pad = Math.round(len * 0.05)
    setView(clampView(smpStart - pad, len + pad * 2))
  }, [clampView, numSamples, smpStart, smpLength])

  // ── mouseDown: handles first, then overview scrub, then pan ─────────────────
  const handleMouseDown = useCallback((e) => {
    if (numSamples <= 0) return

    // Overview strip: click/drag to move the view window there.
    if (isOverOverview(e)) {
      e.preventDefault()
      const jump = (ev) => {
        const rect = canvasRef.current?.getBoundingClientRect()
        if (!rect) return
        const frac = Math.max(0, Math.min(1, (ev.clientX - rect.left) / width))
        const v = viewRef.current
        const len = v.len > 0 ? v.len : numSamples
        setView(clampView(frac * numSamples - len / 2, len))
      }
      jump(e)
      const onMove = (ev) => jump(ev)
      const onUp = () => {
        window.removeEventListener('mousemove', onMove)
        window.removeEventListener('mouseup', onUp)
      }
      window.addEventListener('mousemove', onMove)
      window.addEventListener('mouseup', onUp)
      return
    }

    // A handle (waveHandles.js says which): Ctrl+click resets it, a drag moves it.
    const handle = handleAt(e)
    if (handle) {
      e.preventDefault()
      if (e.ctrlKey || e.metaKey) { resetOne(handle); return }
      const span = handle.startsWith('smp')
        ? { start: smpStart, end: trimEnd }
        : { start: loopStart, end: loopEnd || numSamples }
      // `was` is what is committed at the press; `span` follows the drag (the ref, not
      // the state, is what the release reads, so a commit never runs inside a render).
      const drag = {
        handle, alt: e.altKey, was: span, span,
        d: beginHandleDrag(handle.endsWith('Start') ? span.start : span.end, e.clientX, e.shiftKey),
      }
      if (handle.startsWith('smp')) { smpDragRef.current = drag; setSmpDrag(span) }
      else { loopDragRef.current = drag; setLoopDrag(span) }
      return
    }

    // Nothing under the pointer — drag the view.
    e.preventDefault()
    panRef.current = { startX: e.clientX, startView: clampView(viewStart, viewLen) }
  }, [numSamples, isOverOverview, handleAt, resetOne, smpStart, trimEnd,
      loopStart, loopEnd, clampView, viewStart, viewLen, width])

  // ── Global mousemove / mouseup ───────────────────────────────────────────────
  useEffect(() => {
    const onMove = (e) => {
      const rect = canvasRef.current?.getBoundingClientRect()
      if (!rect) return

      // Pan
      const pan = panRef.current
      if (pan) {
        const dx = e.clientX - pan.startX
        const perPx = pan.startView.len / width
        setView(clampView(pan.startView.start - dx * perPx, pan.startView.len))
        return
      }

      // Handle drag: grab-relative with Shift fine (waveHandles.js), kept inside the view.
      const drag = smpDragRef.current || loopDragRef.current
      if (!drag) return
      const val = Math.max(viewStart, Math.min(viewStart + viewLen, Math.round(
        moveHandleDrag(drag.d, e.clientX, e.shiftKey, width > 0 ? viewLen / width : 0))))
      drag.span = drag.handle.endsWith('Start')
        ? { start: Math.min(val, drag.span.end - 1), end: drag.span.end }
        : { start: drag.span.start, end: Math.max(val, drag.span.start + 1) }
      ;(smpDragRef.current ? setSmpDrag : setLoopDrag)(drag.span)
    }

    // Snap a just-released handle to the nearest zero crossing, then commit. Async:
    // a click-and-release with no movement still round-trips, which is the cheapest
    // way to snap an existing point. `exact` (Alt, or a Shift-fine drag) places the
    // point where it was dropped. Nothing is committed when nothing changed (a
    // plain click is not an undo entry, as on every kit control), or when a reset
    // came in while the snap was in flight.
    const finish = async ({ span, was, alt, d }, commit) => {
      const seq = commitSeqRef.current
      let { start, end } = span
      if (snapZero && !(alt || d.usedFine)) {
        const [s, e2] = await Promise.all([
          snapToZeroCrossing(regionId, slotIndex, start, viewLen, width, numSamples),
          snapToZeroCrossing(regionId, slotIndex, end, viewLen, width, numSamples),
        ])
        start = s
        end = Math.max(s + 1, e2)
      }
      if (seq !== commitSeqRef.current) return
      if (start === was.start && end === was.end) return
      commit(start, end)
    }

    // The dropped position stays drawn until its commit has landed (the snap is a
    // round trip), then the committed values take over: the handle never flicks back.
    const onUp = () => {
      if (panRef.current) { panRef.current = null; return }
      for (const [ref, setDrag, commit] of [
        [smpDragRef, setSmpDrag, (start, end) => onCommitSmpPoints?.({ smpStart: start, smpLength: end - start })],
        [loopDragRef, setLoopDrag, (start, end) => onCommitLoopPoints?.({ loopStart: start, loopEnd: end })],
      ]) {
        const drag = ref.current
        if (!drag) continue
        ref.current = null
        finish(drag, commit).finally(() => { if (!ref.current) setDrag(null) })
        return
      }
    }

    window.addEventListener('mousemove', onMove)
    window.addEventListener('mouseup', onUp)
    return () => {
      window.removeEventListener('mousemove', onMove)
      window.removeEventListener('mouseup', onUp)
    }
  }, [onCommitLoopPoints, onCommitSmpPoints, numSamples, width, clampView, snapZero, regionId, slotIndex,
      viewStart, viewLen])

  // ── Cursor feedback ─────────────────────────────────────────────────────────
  const [cursor, setCursor] = useState('var(--cursor-default)')
  const handleMouseMove = useCallback((e) => {
    const handle = handleAt(e)
    setHover(handle)
    if (numSamples <= 0) { setCursor('var(--cursor-default)'); return }
    if (isOverOverview(e)) { setCursor('var(--cursor-pointer)'); return }
    if (handle) { setCursor('var(--cursor-ew-resize)'); return }
    setCursor(zoomed ? 'var(--cursor-grab)' : 'var(--cursor-default)')
  }, [numSamples, isOverOverview, handleAt, zoomed])

  // Expose the zoom actions to the panel's waveform header without making it
  // reach into this component's state.
  const api = useMemo(() => ({ zoomToFit, zoomToSelection, zoomed, viewStart, viewLen }),
    [zoomToFit, zoomToSelection, zoomed, viewStart, viewLen])
  useEffect(() => { onViewChange?.({ start: viewStart, len: viewLen, api }) }, [api, onViewChange, viewStart, viewLen])

  return (
    <>
    <canvas
      ref={canvasRef}
      style={{ cursor, display: 'block' }}
      onMouseDown={handleMouseDown}
      onMouseMove={handleMouseMove}
      onMouseLeave={() => setHover(null)}
      onDoubleClick={(e) => {
        e.preventDefault()
        const handle = handleAt(e)
        if (handle) resetOne(handle)
        else zoomToFit()
      }}
      {...hintAttrs({
        hint: numSamples > 0
          ? `Waveform: ${sampleCountText(numSamples)} (${formatTime((numSamples / effRate) * 1000)}). Drag the top bracket caps to trim, the bottom flags to set the loop${loopEnabled ? '' : ' (dashed: the loop is off)'}. Where the two meet, the top half takes the trim${loopEnabled ? ' and the bottom half the loop' : ''}.`
          : 'Waveform',
        hintMods: 'Wheel: zoom · Shift+wheel: scroll · Drag: pan · Double-click: fit · Handles: Shift fine, Alt no snap, Ctrl+click reset',
      })}
    />
    <canvas ref={playheadCanvasRef} aria-hidden="true" style={{ display: 'block', pointerEvents: 'none' }} />
    </>
  )
}
