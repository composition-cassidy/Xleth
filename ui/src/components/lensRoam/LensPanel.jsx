import { useEffect, useMemo, useState } from 'react'
import { Button, SectionHeader, SegmentedControl, Select } from '../../ui-kit'
import InspectorSection from '../inspector/InspectorSection.jsx'
import { useFold } from '../inspector/TrackSection.jsx'
import { termHint } from '../../glossary.js'
import { cellGeometry, lensIsNeutral } from '../../lensRoam/lensRoamModel.js'
import { PANCROP_PRESET_OPTIONS, panCropPreset } from '../../lensRoam/panCropPresets.js'
import {
  copyClipPanCrop, copyPanCrop, pasteClipPanCrop, pasteSourcePanCrop, usePanCropClipboard,
} from '../../lensRoam/panCropClipboard.js'
import { useHitPresets, useSelectedNotes, useSourceCurve } from '../../lensRoam/useLensKeys.js'
import { useLensValue, useTrackGeometry } from '../../lensRoam/useLensRoam.js'
import styles from '../inspector/Inspector.module.css'
import lens from './lensRoam.module.css'
import LensFraming from './LensFraming.jsx'
import LensHitControls from './LensHitControls.jsx'
import { ClipKeyframes, HitKeyframes, KEYFRAMES_FOLD, KeyframesHeader } from './LensKeyframes.jsx'
import LensNotePanel from './LensNotePanel.jsx'

// PanCrop: how the video is framed INSIDE its grid cell (docs/XLETH_LENS_ROAM_SPEC.md).
// One panel for a Clip Track event or a Pattern Track source. Edits go through
// lensRoamApi: each commit is one engine UndoManager command, and nothing is sent
// while a gesture is in flight.
//
// One scope at a time. A Pattern Track source has two (the picked notes, or every
// note that plays it) and the switch at the top chooses which one the WHOLE panel
// edits, so a control never has to say who it reaches. Picking notes opens theirs.
// What needs keys or numbers to understand (Keyframes, Layer values) is folded.

export const FIT_OPTIONS = [
  { value: 'Stretch', label: 'Stretch', hint: 'Stretch the source to the layer, ignoring its shape. What projects made before PanCrop do.' },
  { value: 'Cover', label: 'Cover', hint: 'Fill the layer and crop what overflows. Zoom 1.00 is this fit.' },
  { value: 'Contain', label: 'Contain', hint: 'Fit the whole source inside the layer and leave the rest empty.' },
]

const FLIP_OPTIONS = [
  { value: 'FollowTrack', label: 'Follow track', hint: "Use the track's own flip cycle, unchanged." },
  { value: 'None', label: 'None', hint: 'Never flip this picture, whatever the track cycle says.' },
  { value: 'Horizontal', label: 'Horizontal', hint: 'Always mirror left to right, after the framing.' },
  { value: 'Vertical', label: 'Vertical', hint: 'Always mirror top to bottom, after the framing.' },
]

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

const NO_TARGET = {}

/**
 * @param {object} props
 * @param {{kind:'clip', clipId:number} | {kind:'source', trackId:number, regionId:number}} props.target
 * @param {number} props.cellTrackId  the track whose cell this PanCrop frames (its aspect)
 * @param {string} props.name         the clip or track, for the copy label
 * @param {{sourceId:number, seconds:number, aspect:number|null}|null} props.frameRef
 * @param {{startTick:number, lengthTicks:number}} [props.clipTiming]  a clip target's place on the timeline (the lanes' time base)
 */
export default function LensPanel({ target, cellTrackId, name, frameRef, clipTiming }) {
  const isSource = target.kind === 'source'
  const { trackId = null, regionId = null } = isSource ? target : NO_TARGET
  const value = useLensValue(target)
  const { layout, track } = useTrackGeometry(cellTrackId)
  const geo = useMemo(() => cellGeometry(layout, track), [layout, track])
  const frameUrl = useSourceFrame(frameRef)
  const notes = useSelectedNotes(trackId, regionId, isSource)
  const source = useSourceCurve(trackId, regionId)

  // A new pick opens that pick; "Every note" lasts until then.
  const [everyNote, setEveryNote] = useState(false)
  const picked = notes.entries.map((e) => `${e.patternId}:${e.noteId}`).join()
  useEffect(() => { setEveryNote(false) }, [picked])
  const hasNotes = notes.count > 0
  const editsNotes = hasNotes && !everyNote

  const cellAspect = geo?.aspect ?? (layout ? layout.canvasWidth / layout.canvasHeight : 16 / 9)
  const stage = { cellAspect, srcAspect: frameRef?.aspect ?? cellAspect, frameUrl }

  return (
    <InspectorSection
      id={`pancrop.${target.kind}`} title="PanCrop" testId="xleth-lens-panel" hint={termHint('panCrop')}
    >
      {!value.ready ? <p className={lens.note}>Loading PanCrop…</p> : (
        <>
          {isSource && (
            <div className={lens.scope}>
              <SegmentedControl
                label="PanCrop scope"
                options={[
                  {
                    value: 'notes', label: notes.count > 1 ? `${notes.count} notes` : 'This note', disabled: !hasNotes,
                    hint: hasNotes ? 'Edit only the picked notes' : 'Pick a note in the Piano Roll or in Motion view\'s Reel row to edit it alone',
                  },
                  { value: 'every', label: 'Every note', hint: 'Edit every note that plays this sample on this track' },
                ]}
                value={editsNotes ? 'notes' : 'every'}
                onChange={(v) => setEveryNote(v === 'every')}
                hint="Which notes this panel edits"
              />
            </div>
          )}
          {isSource && !hasNotes && <p className={styles.status}>To change one note, pick it in the Piano Roll.</p>}
          {editsNotes ? (
            <LensNotePanel notes={notes} base={value.lens} curve={source.curve} trackId={trackId} stage={stage} />
          ) : (
            <Framing target={target} name={name} value={value} stage={stage} />
          )}
          {isSource && !editsNotes && <HitCurve source={source} trackId={trackId} />}
          {!isSource && (
            <ClipKeyframes clipId={target.clipId} trackId={cellTrackId} base={value.lens} clipTiming={clipTiming} />
          )}
        </>
      )}
    </InspectorSection>
  )
}

/** What every note of the source does when it hits. */
function HitCurve({ source, trackId }) {
  const presets = useHitPresets()
  const [folded, toggle] = useFold(KEYFRAMES_FOLD, true)
  return (
    <>
      <SectionHeader hint={termHint('hitCurve')}>Hit curve</SectionHeader>
      <LensHitControls source={source} presets={presets} showCurve={folded} />
      <KeyframesHeader folded={folded} onToggle={toggle} count={source.curve?.keys?.length ?? 0} />
      {!folded && <HitKeyframes source={source} trackId={trackId} />}
    </>
  )
}

/** The static framing of a clip, or the one every note of a source starts from. */
function Framing({ target, name, value: { lens: value, preview, commit, commitDraft, cancel, reset }, stage }) {
  const copied = usePanCropClipboard((s) => s.copied)
  const label = name || 'PanCrop'
  const copy = () => (target.kind === 'clip'
    ? copyClipPanCrop(target.clipId, label)
    : copyPanCrop(value, null, label))
  const paste = () => (target.kind === 'clip'
    ? pasteClipPanCrop([target.clipId])
    : pasteSourcePanCrop(target.trackId, target.regionId))

  return (
    <>
      <LensFraming
        lens={value} stage={stage}
        onPreview={preview} onCommit={commit} onCommitDraft={commitDraft} onCancel={cancel}
        onFollowOpacity={() => commit({ opacity: null })}
      />
      <Row label="Fit">
        <SegmentedControl
          size="sm"
          label="PanCrop fit"
          options={FIT_OPTIONS}
          value={value.fit}
          onChange={(fit) => commit({ fit })}
          hint="How the source is fitted to the layer before the framing. Zoom 1.00 is this fit."
        />
      </Row>
      <Row label="Flip">
        <Select
          size="sm" ariaLabel="PanCrop flip" value={value.flip} options={FLIP_OPTIONS}
          onChange={(flip) => commit({ flip })}
          hint="Mirror the framed picture. Follow track keeps the track's own flip cycle."
        />
      </Row>
      <Row label="Preset">
        <Select
          size="sm" ariaLabel="PanCrop preset" value={null} options={PANCROP_PRESET_OPTIONS}
          placeholder="Apply"
          onChange={(id) => { const preset = panCropPreset(id); if (preset) commit(preset.lens) }}
          hint="Ready-made framings. Each sets the whole framing in one undo step; keys stay."
        />
      </Row>
      <div className={lens.actions}>
        <Button
          size="sm" onClick={() => reset()} disabled={lensIsNeutral(value)}
          hint="Put zoom, centre, rotation and flip back to neutral, and let the opacity follow velocity and fades. The fit stays."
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
    </>
  )
}
