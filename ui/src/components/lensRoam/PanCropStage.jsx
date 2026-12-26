import { useCallback, useEffect, useMemo, useState } from 'react'
import { coalesce, readClips, readPatterns, readTracks, timelineEvents } from '../../timelineEvents.js'
import useInspectorStore from '../../stores/useInspectorStore.js'
import { cellGeometry } from '../../lensRoam/lensRoamModel.js'
import { panCropTarget } from '../../lensRoam/panCropTarget.js'
import { playheadTick, useLensValue, useTrackGeometry } from '../../lensRoam/useLensRoam.js'
import { sourceTimeForClip } from '../grid/zprTimeline/zprSourceFrame.js'
import { getTransportState } from '../../transportStore.js'
import { Select } from '../../ui-kit'
import { PANCROP_PRESET_OPTIONS, panCropPreset } from '../../lensRoam/panCropPresets.js'
import LensFrameCanvas from './LensFrameCanvas.jsx'
import { useSourceFrame } from './LensPanel.jsx'
import styles from './PanCropStage.module.css'

const EVENTS = [
  'timeline-tracks-changed', 'timeline-clips-changed', 'timeline-pattern-blocks-changed',
  'timeline-patterns-changed', 'timeline-regions-changed', 'timeline-sources-changed',
]
const EMPTY = { tracks: [], clips: [], blocks: [], patterns: [], regions: [], sources: [] }
const list = (v) => (Array.isArray(v) ? v : [])

/**
 * The viewer's PanCrop tool: the whole source of what is selected, with the
 * framing box over it, in place of the picture. The same box, values and undo
 * steps as the Inspector's PanCrop section, only large; the magnet snaps it.
 */
export default function PanCropStage() {
  const selection = useInspectorStore((s) => s.selection)
  const [data, setData] = useState(EMPTY)

  const load = useCallback(async () => {
    const tl = window.xleth?.timeline
    try {
      const [tracks, clips, blocks, patterns, regions, sources] = await Promise.all([
        readTracks(), readClips(), tl?.getPatternBlocks?.(), readPatterns(), tl?.getRegions?.(), tl?.getSources?.(),
      ])
      setData({
        tracks: list(tracks), clips: list(clips), blocks: list(blocks),
        patterns: list(patterns), regions: list(regions), sources: list(sources),
      })
    } catch (err) {
      console.error('[PanCrop] viewer refresh failed:', err?.message ?? err)
    }
  }, [])

  useEffect(() => {
    load()
    const on = coalesce(load)
    EVENTS.forEach((e) => timelineEvents.addEventListener(e, on))
    return () => EVENTS.forEach((e) => timelineEvents.removeEventListener(e, on))
  }, [load])

  const found = useMemo(() => panCropTarget(selection, data, playheadTick()), [selection, data])
  return (
    <div className={styles.stage} data-testid="pancrop-stage">
      {found.target ? <Frame key={JSON.stringify(found.target)} found={found} /> : (
        <p className={styles.note} role="status">{found.reason}</p>
      )}
    </div>
  )
}

function Frame({ found }) {
  const { target, trackId, clip, region, source, label } = found
  const { lens, ready, preview, commit, commitDraft, cancel } = useLensValue(target)
  const { layout, track } = useTrackGeometry(trackId)
  const geo = useMemo(() => cellGeometry(layout, track), [layout, track])
  const aspect = source.width > 0 && source.height > 0 ? source.width / source.height : null
  const frameRef = useMemo(() => ({
    sourceId: region.sourceId,
    seconds: clip
      ? sourceTimeForClip(clip, region, clip.positionTicks ?? 0, getTransportState()?.bpm ?? 120)
      : region.startTime ?? 0,
    aspect,
  }), [clip, region, aspect])
  const frameUrl = useSourceFrame(frameRef)
  const cellAspect = geo?.aspect ?? (layout ? layout.canvasWidth / layout.canvasHeight : 16 / 9)

  if (!ready) return <p className={styles.note} role="status">Loading PanCrop…</p>
  return (
    <>
      <div className={styles.top}>
        <p className={styles.label} title={label}>{`PanCrop · ${label}`}</p>
        <Select
          size="sm" ariaLabel="PanCrop preset" value={null} options={PANCROP_PRESET_OPTIONS}
          placeholder="Preset"
          onChange={(id) => { const preset = panCropPreset(id); if (preset) commit(preset.lens) }}
          hint="Ready-made framings. Each sets the whole framing in one undo step; keys stay."
        />
      </div>
      <div className={styles.well}>
        <LensFrameCanvas
          fill
          lens={lens}
          cellAspect={cellAspect}
          srcAspect={aspect ?? cellAspect}
          frameUrl={frameUrl}
          onPreview={preview}
          onCommit={commitDraft}
          onCancel={cancel}
        />
      </div>
    </>
  )
}
