import { useEffect, useState } from 'react'
import { Button, SectionHeader, Select } from '../../ui-kit'
import { timelineEvents } from '../../timelineEvents.js'
import { PANCROP_PRESET_OPTIONS, panCropPreset } from '../../lensRoam/panCropPresets.js'
import {
  applyPanCropPresetToClips, pasteClipPanCrop, resetClipsPanCrop, usePanCropClipboard,
} from '../../lensRoam/panCropClipboard.js'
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

/**
 * Several clips selected: PanCrop for all of them at once (a preset, Paste,
 * Reset), each one undo step. Audio-only clips in the selection are skipped.
 */
export default function MultiClipPanCrop({ clipIds }) {
  const copied = usePanCropClipboard((s) => s.copied)
  const ids = useVideoClipIds(clipIds)
  const [busy, setBusy] = useState(false)
  const n = ids?.length ?? 0
  const run = async (fn) => {
    setBusy(true)
    try { await fn(ids) } finally { setBusy(false) }
  }
  const off = busy || !n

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
          <SectionHeader>PanCrop</SectionHeader>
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
          <p className={lens.note}>Select one clip to edit its PanCrop or copy it.</p>
        </section>
      </div>
    </div>
  )
}
