import { useEffect, useMemo, useRef, useState } from 'react'
import { NumberBox, SegmentedControl, formatValue } from '../../ui-kit'
import { tokenValue } from '../../theming/tokenValue.ts'
import { useThemeEpoch } from '../../theming/useThemeEpoch.js'
import {
  STRENGTH_MAX, STRENGTH_MIN, VALUE_MIN, keysOfChannel, laneRange, matchPreset, noteCurveTime, noteSpan,
  noteTimeToCurveTime, scalePresetKeys, sortNoteKeys, valueToUnit, walkCurve, zoneSpan,
} from '../../lensRoam/lensKeyModel.js'
import styles from '../inspector/Inspector.module.css'
import lens from './lensRoam.module.css'

// A Pattern Track source's hit curve without its keys: the four presets and
// Strength. (Docs/XLETH_LENS_ROAM_SPEC.md, "Hit curve
// presets".) The preset keys come from the engine (timeline_getHitPresets); a
// curve that is not exactly a scaled preset is "Custom", and Strength waits for a
// preset to scale.

const REFERENCE_NOTE_TICKS = 960   // the sparkline's note: a quarter

function Row({ label, children }) {
  return (
    <div className={styles.row}>
      <span className={styles.rowLabel}>{label}</span>
      <div className={styles.rowControl}>{children}</div>
    </div>
  )
}

const strengthFmt = {
  format: (v) => formatValue(v * 100, '%', { decimals: 0 }),
  parse: (t) => { const n = Number.parseFloat(String(t).replace(/%/g, '').replace(/−/g, '-')); return Number.isFinite(n) ? n / 100 : null },
}

/** The zoom curve of a hit curve over one reference note: read-only, drawn from the real keys. */
function HitCurveSparkline({ keys, zones }) {
  const epoch = useThemeEpoch()
  const wrapRef = useRef(null)
  const canvasRef = useRef(null)
  const [width, setWidth] = useState(260)

  useEffect(() => {
    const el = wrapRef.current
    if (!el) return undefined
    const ro = new ResizeObserver((entries) => {
      const w = entries[0]?.contentRect?.width
      if (w && w > 40) setWidth(Math.round(w))
    })
    ro.observe(el)
    return () => ro.disconnect()
  }, [])

  const H = 44
  useEffect(() => {
    const canvas = canvasRef.current
    if (!canvas) return
    const dpr = window.devicePixelRatio || 1
    canvas.width = Math.round(width * dpr)
    canvas.height = Math.round(H * dpr)
    const ctx = canvas.getContext('2d')
    if (!ctx) return
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0)
    const g0 = tokenValue('--ui-g0'); const g1 = tokenValue('--ui-g1'); const g3 = tokenValue('--ui-g3')
    const inkC = tokenValue('--ui-ink'); const ink3 = tokenValue('--ui-ink-3')
    ctx.fillStyle = g0
    ctx.fillRect(0, 0, width, H)
    const span = noteSpan(REFERENCE_NOTE_TICKS, zones)
    const x0 = 6
    const w = width - 12
    const xOf = (t) => x0 + (t / REFERENCE_NOTE_TICKS) * w
    ;['Head', 'Body', 'Tail'].forEach((z) => {
      const [lo, hi] = zoneSpan(span, z)
      if (hi - lo < 1e-6) return
      ctx.fillStyle = z === 'Body' ? g0 : g1
      ctx.fillRect(xOf(lo), 0, xOf(hi) - xOf(lo), H)
    })
    const zoomKeys = sortNoteKeys(keysOfChannel(keys, 'zoom'), zones)
    const samples = []
    walkCurve({
      keys: zoomKeys, times: zoomKeys.map((k) => noteCurveTime(span, k.anchor, k.pos)), fallback: 1,
      x0, x1: x0 + w, pxPerTick: w / REFERENCE_NOTE_TICKS,
      timeAt: (x) => noteTimeToCurveTime(span, ((x - x0) / w) * REFERENCE_NOTE_TICKS),
    }, (x, v) => samples.push([x, v]))
    // The lane is logarithmic: an overshoot under 0 is shown at the bottom.
    const range = laneRange('zoom', [...samples.map(([, v]) => Math.max(v, VALUE_MIN.zoom)), ...zoomKeys.map((k) => k.value)])
    const y = (v) => 4 + (1 - Math.min(Math.max(valueToUnit(range, v), 0), 1)) * (H - 8)
    ctx.fillStyle = g3
    ctx.fillRect(x0, Math.round(y(1)), w, 1)
    ctx.beginPath()
    samples.forEach(([x, v], i) => { if (i === 0) ctx.moveTo(x, y(v)); else ctx.lineTo(x, y(v)) })
    ctx.strokeStyle = zoomKeys.length ? inkC : ink3
    ctx.lineWidth = 1.5
    ctx.stroke()
  }, [keys, zones, width, epoch])

  return (
    <div ref={wrapRef} className={lens.sparkline} data-theme-epoch={epoch}>
      <canvas
        ref={canvasRef}
        style={{ width, height: H, display: 'block' }}
        data-testid="lens-hit-sparkline"
        role="img"
        aria-label="The hit curve's zoom over a quarter note, with the Head, Body and Tail bands"
      />
    </div>
  )
}

/**
 * @param {object} props
 * @param {{curve: {keys: object[], zones: object}|null, write: Function, applyPreset: Function}} props.source  useSourceCurve()
 * @param {{name: string, keys: object[]}[]|null} props.presets   from the engine
 * @param {boolean} [props.showCurve]  false while the keyframe lanes below draw the same curve
 */
export default function LensHitControls({ source, presets, showCurve = true }) {
  const { curve, write, applyPreset } = source
  const [strengthDraft, setStrengthDraft] = useState(null)
  const ready = !!curve && !!presets
  const keys = curve?.keys ?? []
  const match = useMemo(() => (ready ? matchPreset(keys, presets) : null), [ready, keys, presets])
  const preset = match ? presets.find((p) => p.name === match.name) : null
  const canScale = !!preset && preset.keys.length > 0
  const shownStrength = strengthDraft ?? match?.strength ?? 1
  const previewKeys = strengthDraft != null && preset ? scalePresetKeys(preset.keys, strengthDraft) : keys

  const options = (presets ?? []).map((p) => ({
    value: p.name,
    label: p.name,
    hint: p.keys.length === 0
      ? 'No hit animation: every note holds the framing.'
      : `Every note plays the ${p.name} animation on its zoom. Notes set to Own keep their own curve.`,
  }))

  return (
    <div data-testid="lens-hit-controls">
      <Row label="Motion">
        {ready ? (
          <SegmentedControl
            size="sm" label="Hit curve preset" options={options} className={lens.presetGrid}
            value={match?.name ?? '__custom'}
            onChange={(name) => { setStrengthDraft(null); applyPreset(name) }}
            hint="The animation every note of this source plays when it hits. Keyframes below edits it key by key."
          />
        ) : (
          <span className={lens.note}>{presets === null ? 'Presets unavailable' : 'Loading…'}</span>
        )}
      </Row>
      {ready && !match && (
        <p className={lens.note} data-testid="lens-hit-custom">Custom curve. Pick a preset to start over from it.</p>
      )}
      <Row label="Strength">
        <NumberBox
          label="Hit curve strength" hideLabel width={88}
          min={STRENGTH_MIN} max={STRENGTH_MAX} defaultValue={1}
          value={shownStrength} format={strengthFmt.format} parse={strengthFmt.parse}
          disabled={!canScale}
          onChange={(s) => setStrengthDraft(s)}
          onCommit={(s) => {
            setStrengthDraft(null)
            if (preset) write(scalePresetKeys(preset.keys, s))
          }}
          onCancel={() => setStrengthDraft(null)}
          hint={canScale
            ? 'How far the preset moves the picture. 100 % is the preset as designed.'
            : 'Pick a preset with motion to scale it. Still has none, and a custom curve is edited in Keyframes.'}
        />
      </Row>
      {ready && showCurve && <HitCurveSparkline keys={previewKeys} zones={curve.zones} />}
    </div>
  )
}
