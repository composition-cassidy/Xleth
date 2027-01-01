import { useCallback, useEffect, useState } from 'react'
import { Button, NumberBox, ScopeChip, SectionHeader, SegmentedControl, Select } from '../../ui-kit'
import { timelineEvents } from '../../timelineEvents.js'
import { PANCROP_PRESET_OPTIONS, panCropPreset } from '../../lensRoam/panCropPresets.js'
import {
  applyPanCropPresetToClips, pasteClipPanCrop, resetClipsPanCrop, setClipsPanCropFields, usePanCropClipboard,
} from '../../lensRoam/panCropClipboard.js'
import { getLensRoam } from '../../lensRoam/lensRoamApi.js'
import { normalizeLens } from '../../lensRoam/lensRoamModel.js'
import { REFRESH_EVENTS, useRefreshOn } from '../../lensRoam/useLensRoam.js'
import { ZOOM_SCALE, pctFmt, zoomFmt } from '../../lensRoam/lensFormats.js'
import { FIT_OPTIONS } from './LensPanel.jsx'
import { followProps } from './LensFraming.jsx'
import styles from '../inspector/Inspector.module.css'
import lens from './lensRoam.module.css'

const EVENTS = ['timeline-clips-changed', 'timeline-regions-changed', 'timeline-sources-changed']

/** The selected clips that have a picture (null while loading). */
function useVideoClipIds(clipIds) {
  const [ids, setIds] = useState(null)
  const key = clipIds.join(',')
  useEffect(() => {
    let alive = true
    const load = async () => {
      const tl = window.xleth?.timeline
      try {
        const [clips, regions, sources] = await Promise.all([tl?.getClips?.(), tl?.getRegions?.(), tl?.getSources?.()])
        if (!alive) return
        const want = new Set(clipIds)
        const video = new Set((sources ?? []).filter((s) => s.hasVideo !== false).map((s) => s.id))
        const regionSource = new Map((regions ?? []).map((r) => [r.id, r.sourceId]))
        setIds((clips ?? []).filter((c) => want.has(c.id) && video.has(regionSource.get(c.regionId))).map((c) => c.id))
      } catch (err) {
        console.error('[PanCrop] multi-clip refresh failed:', err?.message ?? err)
        if (alive) setIds([])
      }
    }
    load()
    EVENTS.forEach((e) => timelineEvents.addEventListener(e, load))
    return () => { alive = false; EVENTS.forEach((e) => timelineEvents.removeEventListener(e, load)) }
  }, [key]) // key is clipIds by value
  return ids
}

export const MIXED = '—'

/** A field across several framings: the shared value, or mixed when they differ. */
export function sharedField(lenses, key) {
  if (!lenses?.length) return { value: null, mixed: false }
  const first = lenses[0]?.[key]
  const mixed = lenses.some((l) => l?.[key] !== first)
  return { value: mixed ? null : first, mixed }
}

/** The clips' framings (null while loading). */
function useClipLenses(ids) {
  const [lenses, setLenses] = useState(null)
  const key = ids?.join(',') ?? ''
  const load = useCallback(async () => {
    if (!ids?.length) { setLenses([]); return }
    const res = await getLensRoam({ clipIds: ids })
    setLenses((res?.clips ?? []).filter((c) => c.lens).map((c) => normalizeLens(c.lens)))
  }, [key]) // key is ids by value
  useEffect(() => { load() }, [load])
  useRefreshOn(REFRESH_EVENTS, load)
  return lenses
}

/**
 * A number field over several clips: the shared value, or "—" when they differ. Typing or
 * dragging sets that one field on all of them; nothing else on any clip changes.
 */
function SharedNumber({ label, field, lenses, fmt, onSet, disabled, hint, ...box }) {
  const { value, mixed } = sharedField(lenses, field)
  const shown = value ?? box.defaultValue
  const follow = field === 'opacity' ? followProps(!mixed && value == null, () => onSet({ opacity: null }), fmt.format) : null
  return (
    <NumberBox
      {...box} {...follow} label={label} hideLabel width={88} disabled={disabled}
      value={shown} inherited={mixed || follow?.inherited}
      format={(v) => (mixed && v === shown ? MIXED : (follow ?? fmt).format(v))}
      parse={fmt.parse}
      onCommit={(v) => onSet({ [field]: v })}
      hint={mixed ? `${hint} The selected clips differ: a value here sets it on all of them.` : hint}
      data-mixed={mixed || undefined}
    />
  )
}

/**
 * Several clips selected: PanCrop for all of them at once (a preset, Paste,
 * Reset, and the framing fields, shared or "—" when they differ), each one undo
 * step. Audio-only clips in the selection are skipped.
 */
export default function MultiClipPanCrop({ clipIds }) {
  const copied = usePanCropClipboard((s) => s.copied)
  const ids = useVideoClipIds(clipIds)
  const lenses = useClipLenses(ids)
  const [busy, setBusy] = useState(false)
  const n = ids?.length ?? 0
  const run = async (fn) => {
    setBusy(true)
    try { await fn(ids) } finally { setBusy(false) }
  }
  const off = busy || !n
  const setFields = (patch) => run((list) => setClipsPanCropFields(list, patch))
  const fit = sharedField(lenses, 'fit')

  return (
    <div className={styles.root} data-testid="xleth-inspector-multi">
      <header className={styles.head}>
        <div className={styles.headText}>
          <h2 className={styles.title}>{clipIds.length} clips</h2>
          <span className={styles.meta}>Multiple selection</span>
        </div>
      </header>
      <div className={styles.body}>
        <section className={styles.section} aria-label="PanCrop" data-testid="xleth-multi-pancrop">
          <SectionHeader actions={<ScopeChip tone="picked" hint="Edits here change every selected clip">{n} clips</ScopeChip>}>
            PanCrop for the selected clips
          </SectionHeader>
          <p className={lens.context}>
            {ids == null ? 'Loading clips…'
              : n === clipIds.length ? `Applies to all ${n} clips`
                : `Applies to the ${n} of ${clipIds.length} clips that have a picture`}
          </p>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Look</span>
            <div className={styles.rowControl}>
              <Select
                size="sm" ariaLabel="PanCrop preset for the selected clips" value={null}
                options={PANCROP_PRESET_OPTIONS} placeholder="Apply a preset" disabled={off}
                onChange={(id) => run((list) => applyPanCropPresetToClips(list, panCropPreset(id)))}
                hint="Put one ready-made framing on every selected clip, in one undo step. Their keys stay."
              />
            </div>
          </div>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Fit</span>
            <div className={styles.rowControl}>
              <SegmentedControl
                size="sm" label="PanCrop fit for the selected clips" options={FIT_OPTIONS}
                value={fit.mixed ? null : fit.value} disabled={off || !lenses}
                onChange={(v) => setFields({ fit: v })}
                hint={fit.mixed
                  ? 'The selected clips use different fits: none is lit. Pick one to set it on all of them.'
                  : 'How the source is fitted to the layer, on every selected clip.'}
              />
            </div>
          </div>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Zoom</span>
            <div className={styles.rowControl}>
              <SharedNumber
                label="Zoom for the selected clips" field="zoom" lenses={lenses} fmt={zoomFmt} onSet={setFields}
                scale={ZOOM_SCALE} defaultValue={1} disabled={off || !lenses}
                hint="Zoom into the frame, on every selected clip."
              />
            </div>
          </div>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Center X</span>
            <div className={styles.rowControl}>
              <SharedNumber
                label="Center X for the selected clips" field="centerX" lenses={lenses} fmt={pctFmt} onSet={setFields}
                min={0} max={1} defaultValue={0.5} disabled={off || !lenses}
                hint="The point of the source at the middle of the layer, across, on every selected clip."
              />
            </div>
          </div>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Center Y</span>
            <div className={styles.rowControl}>
              <SharedNumber
                label="Center Y for the selected clips" field="centerY" lenses={lenses} fmt={pctFmt} onSet={setFields}
                min={0} max={1} defaultValue={0.5} disabled={off || !lenses}
                hint="The point of the source at the middle of the layer, down, on every selected clip."
              />
            </div>
          </div>
          <div className={styles.row}>
            <span className={styles.rowLabel}>Opacity</span>
            <div className={styles.rowControl}>
              <SharedNumber
                label="Opacity for the selected clips" field="opacity" lenses={lenses} fmt={pctFmt} onSet={setFields}
                min={0} max={1} defaultValue={1} disabled={off || !lenses}
                hint="How solid the picture is, on every selected clip."
              />
            </div>
          </div>
          <div className={lens.actions}>
            <Button
              size="sm" disabled={off || !copied}
              onClick={() => run((list) => pasteClipPanCrop(list))}
              hint={copied
                ? `Paste the PanCrop copied from ${copied.label} onto every selected clip, in one undo step`
                : 'Paste: select one clip and Copy its PanCrop first (or right-click a clip, Copy PanCrop)'}
            >
              Paste PanCrop
            </Button>
            <Button
              size="sm" disabled={off}
              onClick={() => run((list) => resetClipsPanCrop(list))}
              hint="Neutral framing and no keys on every selected clip, in one undo step"
            >
              Reset
            </Button>
          </div>
          <p className={lens.note}>Select one clip for its keys, Rotate and Flip, or to copy its PanCrop.</p>
        </section>
      </div>
    </div>
  )
}
