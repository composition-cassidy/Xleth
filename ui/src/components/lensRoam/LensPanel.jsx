import { useEffect, useMemo, useState } from 'react'
import {
  Button, NumberBox, ScopeChip, SectionHeader, SegmentedControl, Select,
} from '../../ui-kit'
import InspectorSection from '../inspector/InspectorSection.jsx'
import { termHint } from '../../glossary.js'
import { cellGeometry, lensIsNeutral } from '../../lensRoam/lensRoamModel.js'
import { ZOOM_SCALE, degFmt, pctFmt, zoomFmt } from '../../lensRoam/lensFormats.js'
import useLensPanelMode from '../../lensRoam/lensPanelMode.js'
import { PANCROP_PRESET_OPTIONS, panCropPreset } from '../../lensRoam/panCropPresets.js'
import {
  copyClipPanCrop, copyPanCrop, pasteClipPanCrop, pasteSourcePanCrop, usePanCropClipboard,
} from '../../lensRoam/panCropClipboard.js'
import { useLensValue, useTrackGeometry } from '../../lensRoam/useLensRoam.js'
import styles from '../inspector/Inspector.module.css'
import lens from './lensRoam.module.css'
import LensFrameCanvas from './LensFrameCanvas.jsx'
import { ClipLensAdvanced, SourceLensExtras } from './LensAdvanced.jsx'

// Lens: how the video is framed INSIDE its grid cell (docs/XLETH_LENS_ROAM_SPEC.md).
// One Lens panel for a Clip Track event or a Pattern Track source. Edits go
// through lensRoamApi: each commit is one engine UndoManager command, and
// nothing is sent while a gesture is in flight.
//
// Simple | Advanced: Advanced only REVEALS more (spec "UI"). Simple is the framing
// box, Fit, the number boxes and, for a Pattern Track source, the hit-curve
// presets with Strength and Short notes. Advanced adds the layer stack and the
// keyframe lanes (LensAdvanced.jsx). The choice is remembered per user.

export const FIT_OPTIONS = [
  { value: 'Stretch', label: 'Stretch', hint: 'Stretch the source to the layer, ignoring its shape. What projects made before PanCrop do.' },
  { value: 'Cover', label: 'Cover', hint: 'Fill the layer and crop what overflows. Zoom 1.00 is this fit.' },
  { value: 'Contain', label: 'Contain', hint: 'Fit the whole source inside the layer and leave the rest empty.' },
]

const MODE_OPTIONS = [
  { value: 'simple', label: 'Simple' },
  { value: 'advanced', label: 'Advanced' },
]

const FLIP_OPTIONS = [
  { value: 'FollowTrack', label: 'Follow track', hint: "Use the track's own flip cycle, unchanged." },
  { value: 'None', label: 'None', hint: 'Never flip this picture, whatever the track cycle says.' },
  { value: 'Horizontal', label: 'Horizontal', hint: 'Always mirror left to right, after the framing.' },
  { value: 'Vertical', label: 'Vertical', hint: 'Always mirror top to bottom, after the framing.' },
]

// The section's heading says who an edit here reaches, in words and as a chip: a source's
// PanCrop reaches every note that plays it; the picked notes have their own section below
// (LensAdvanced), with a different heading and tint.
const PANCROP_SCOPE = {
  clip: { title: 'PanCrop for this clip', chip: 'This clip', hint: 'Edits here change this clip only' },
  source: { title: 'PanCrop for every note', chip: 'All notes', hint: 'Edits here change every note that plays this sample on this track' },
}

function Row({ label, children }) {
  return (
    <div className={styles.row}>
      <span className={styles.rowLabel}>{label}</span>
      <div className={styles.rowControl}>{children}</div>
    </div>
  )
}

/** The still the well shows: one JPEG of the source at `seconds`, best effort. */
export function useSourceFrame(frameRef) {
  const sourceId = frameRef?.sourceId ?? null
  const seconds = frameRef?.seconds ?? 0
  const [url, setUrl] = useState(null)
  useEffect(() => {
    let alive = true
    setUrl(null)
    const video = window.xleth?.video
    if (sourceId == null || typeof video?.getFrameAtTime !== 'function') return undefined
    const fetchFrame = () => Promise.resolve(video.getFrameAtTime(sourceId, seconds, 640, 640))
    fetchFrame()
      // A source that came in with a loaded project is not open in the frame
      // server yet (sampleStills.js does the same): open it once and ask again.
      .then(async (u) => {
        if (u || typeof video.openSource !== 'function') return u
        const opened = await video.openSource(sourceId)
        return opened?.success ? fetchFrame() : null
      })
      .then((u) => { if (alive) setUrl(u || null) })
      .catch(() => { if (alive) setUrl(null) })
    return () => { alive = false }
  }, [sourceId, Math.round(seconds * 30)])
  return url
}

/**
 * @param {object} props
 * @param {{kind:'clip', clipId:number} | {kind:'source', trackId:number, regionId:number}} props.target
 * @param {number} props.cellTrackId  the track whose cell this Lens frames (its aspect)
 * @param {string} props.context      the header line, e.g. "Chorus · applies to all notes"
 * @param {{sourceId:number, seconds:number, aspect:number|null}|null} props.frameRef
 * @param {{startTick:number, lengthTicks:number}} [props.clipTiming]  a clip target's place on the timeline (the lanes' time base)
 */
export default function LensPanel({ target, cellTrackId, context, frameRef, clipTiming }) {
  const { lens: value, ready, preview, commit, commitDraft, cancel, reset } = useLensValue(target)
  const { layout, track } = useTrackGeometry(cellTrackId)
  const geo = useMemo(() => cellGeometry(layout, track), [layout, track])
  const frameUrl = useSourceFrame(frameRef)
  const panelMode = useLensPanelMode((st) => st.mode)
  const setPanelMode = useLensPanelMode((st) => st.setMode)
  const advanced = panelMode === 'advanced'
  const copied = usePanCropClipboard((s) => s.copied)

  const scope = PANCROP_SCOPE[target.kind] ?? PANCROP_SCOPE.source
  const chip = <ScopeChip hint={scope.hint}>{scope.chip}</ScopeChip>

  if (!ready) {
    return (
      <section className={styles.section} aria-label="PanCrop">
        <SectionHeader actions={chip} hint={termHint('panCrop')}>{scope.title}</SectionHeader>
        <p className={lens.context}>{context}</p>
        <p className={lens.note}>Loading PanCrop…</p>
      </section>
    )
  }

  const cellAspect = geo?.aspect ?? (layout ? layout.canvasWidth / layout.canvasHeight : 16 / 9)
  const srcAspect = frameRef?.aspect ?? cellAspect

  const set = (patch) => { commit(patch) }

  const neutral = lensIsNeutral(value)
  const label = context.split(' · ')[0] || 'PanCrop'
  const copy = () => (target.kind === 'clip'
    ? copyClipPanCrop(target.clipId, label)
    : copyPanCrop(value, null, label))
  const paste = () => (target.kind === 'clip'
    ? pasteClipPanCrop([target.clipId])
    : pasteSourcePanCrop(target.trackId, target.regionId))

  return (
    <InspectorSection
      id={`pancrop.${target.kind}`} title={scope.title} label="PanCrop" actions={chip} testId="xleth-lens-panel"
      hint={termHint('panCrop', scope.hint)}
    >
      <div className={lens.modeRow}>
        <p className={lens.context} title={context} data-testid="xleth-lens-context">{context}</p>
        <SegmentedControl
          size="sm" label="PanCrop panel mode" options={MODE_OPTIONS} value={panelMode}
          onChange={setPanelMode}
          hint="Simple is the framing and the presets. Advanced adds the keyframe lanes and per-note editing: notes you pick in the Piano Roll then take over the Inspector. Nothing in Simple moves."
        />
      </div>

      <LensFrameCanvas
        lens={value}
        cellAspect={cellAspect}
        srcAspect={srcAspect}
        frameUrl={frameUrl}
        onPreview={preview}
        onCommit={commitDraft}
        onCancel={cancel}
      />

      <Row label="Look">
        <Select
          size="sm" ariaLabel="PanCrop preset" value={null} options={PANCROP_PRESET_OPTIONS}
          placeholder="Apply a preset"
          onChange={(id) => { const preset = panCropPreset(id); if (preset) set(preset.lens) }}
          hint="Ready-made framings. Each sets the whole framing in one undo step; keys stay."
        />
      </Row>
      <Row label="Fit">
        <SegmentedControl
          size="sm"
          label="PanCrop fit"
          options={FIT_OPTIONS}
          value={value.fit}
          onChange={(fit) => set({ fit })}
          hint="How the source is fitted to the layer before the framing. Zoom 1.00 is this fit."
        />
      </Row>
      <Row label="Zoom">
        <NumberBox
          label="Zoom" hideLabel width={88} scale={ZOOM_SCALE} defaultValue={1}
          value={value.zoom} format={zoomFmt.format} parse={zoomFmt.parse}
          onChange={(zoom) => preview({ zoom })}
          onCommit={(zoom) => set({ zoom })}
          onCancel={cancel}
          hint="Zoom into the frame. 1.00 is the chosen fit; above 1 crops in, below 1 pulls out."
        />
      </Row>
      <Row label="Center X">
        <NumberBox
          label="Center X" hideLabel width={88} min={0} max={1} defaultValue={0.5}
          value={value.centerX} format={pctFmt.format} parse={pctFmt.parse}
          onChange={(centerX) => preview({ centerX })}
          onCommit={(centerX) => set({ centerX })}
          onCancel={cancel}
          hint="Which point of the source sits at the middle of the layer, across the source. 50 % is centred."
        />
      </Row>
      <Row label="Center Y">
        <NumberBox
          label="Center Y" hideLabel width={88} min={0} max={1} defaultValue={0.5}
          value={value.centerY} format={pctFmt.format} parse={pctFmt.parse}
          onChange={(centerY) => preview({ centerY })}
          onCommit={(centerY) => set({ centerY })}
          onCancel={cancel}
          hint="Which point of the source sits at the middle of the layer, down the source. 50 % is centred."
        />
      </Row>
      <Row label="Rotate">
        <NumberBox
          label="Rotate" hideLabel width={88} min={-360} max={360} defaultValue={0} pxPerRange={1440}
          value={value.rotationDeg} format={degFmt.format} parse={degFmt.parse}
          onChange={(rotationDeg) => preview({ rotationDeg })}
          onCommit={(rotationDeg) => set({ rotationDeg })}
          onCancel={cancel}
          hint="Turn the picture inside the layer. Positive is clockwise."
        />
      </Row>
      <Row label="Flip">
        <Select
          size="sm" ariaLabel="PanCrop flip" value={value.flip} options={FLIP_OPTIONS}
          onChange={(flip) => set({ flip })}
          hint="Mirror the framed picture. Follow track keeps the track's own flip cycle."
        />
      </Row>
      <div className={lens.actions}>
        <Button
          size="sm" onClick={() => reset()} disabled={neutral}
          hint="Put zoom, centre, rotation and flip back to neutral. The fit stays."
        >
          Reset
        </Button>
        <Button
          size="sm" onClick={copy}
          hint={target.kind === 'clip'
            ? 'Copy this clip\'s framing and its keys, to paste on other clips (several at once from the clip menu or a multi-selection)'
            : 'Copy this source\'s framing, to paste on clips or other sources'}
        >
          Copy
        </Button>
        <Button
          size="sm" onClick={paste} disabled={!copied}
          hint={!copied
            ? 'Paste: copy a PanCrop first'
            : `Paste the PanCrop copied from ${copied.label}${target.kind === 'source' ? ' (framing only; a source has no clip keys)' : ''}`}
        >
          Paste
        </Button>
      </div>
      {target.kind === 'source' && <SourceLensExtras target={target} lens={value} advanced={advanced} />}
      {target.kind === 'clip' && advanced && (
        <ClipLensAdvanced clipId={target.clipId} trackId={cellTrackId} lens={value} clipTiming={clipTiming} />
      )}
    </InspectorSection>
  )
}
