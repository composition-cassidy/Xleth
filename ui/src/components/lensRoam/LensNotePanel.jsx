import { useEffect, useRef, useState } from 'react'
import { SegmentedControl } from '../../ui-kit'
import {
  DEFAULT_ZONES, noteSpan, normalizeZones, poseKeysOp, resolveNoteLens,
} from '../../lensRoam/lensKeyModel.js'
import { noteTimeAtPlayhead } from '../../lensRoam/lensNoteTarget.js'
import { applySweepLayer, sweepLayerAt } from '../../lensRoam/roamKeyModel.js'
import { usePlayheadTick } from '../../lensRoam/useLensRoam.js'
import { seekTo } from '../../services/seekTo.js'
import { termHint } from '../../glossary.js'
import styles from '../inspector/Inspector.module.css'
import LensFraming from './LensFraming.jsx'
import LensKeyInspector from './LensKeyInspector.jsx'
import { LayerValues, useLatest, usePlayhead, useSweepLayer } from './LensKeyframes.jsx'
import LensKeyLanes from './LensKeyLanes.jsx'

// PanCrop of the picked notes, and only them: how they use the hit curve, the framing
// at the playhead, and their keys. The box and its values show the RESULT (what the
// viewer renders); an edit is written as the notes' own keys at that moment.

const MODE_OPTIONS = [
  { value: 'Follow', label: 'Follow', hint: 'Play the hit curve and nothing else. Drops this note\'s own keys; undo brings them back.' },
  { value: 'Nudge', label: 'Nudge', hint: 'Play the hit curve with this note\'s own keys on top.' },
  { value: 'Own', label: 'Own', hint: 'Play only this note\'s own keys. Hit-curve edits never reach it.' },
]

const MODE_LINE = {
  Follow: 'Plays the hit curve, like every other note.',
  Nudge: 'Plays the hit curve, plus its own keys on top.',
  Own: 'Plays only its own keys. The hit curve is off.',
  Mixed: 'These notes differ. Pick one to set them all.',
}

/** The framing box at the playhead. Its own component: the playhead re-renders it, not the lanes. */
function NotePose({ notes, base, stage, frameAt, span }) {
  const tick = usePlayheadTick()
  const [draft, setDraftState] = useState(null)
  const draftRef = useRef(null)          // readable from a pointerup closure
  const setDraft = (d) => { draftRef.current = d; setDraftState(d) }
  const id = `${notes.primary.patternId}:${notes.primary.noteId}`
  useEffect(() => { setDraft(null) }, [id])

  const { t, inside, without, resolved } = frameAt(tick)
  const preview = (patch) => setDraft({ ...draftRef.current, ...patch })
  const commit = async (patch) => {
    const pose = { ...draftRef.current, ...patch }
    setDraft(pose)
    await notes.applyOp(poseKeysOp({ pose, without, span, t }))
    setDraft(null)
  }
  return (
    <>
      <p className={styles.status} data-testid="lens-note-at">
        {inside ? `Framing ${Math.round(t)} ticks into the note` : 'Framing at the start of the note'}
        {notes.count > 1 ? `, first of ${notes.count}` : ''}. A change sets a key here.
      </p>
      <LensFraming
        lens={{ ...base, ...resolved, ...draft }} stage={stage}
        onPreview={preview} onCommit={commit}
        onCommitDraft={() => { if (draftRef.current) commit() }}
        onCancel={() => setDraft(null)}
        onFollowOpacity={() => notes.applyOp({ type: 'clear', channel: 'opacity' })}
      />
    </>
  )
}

/**
 * @param {object} props
 * @param {object} props.notes    useSelectedNotes(), with at least one note
 * @param {object} props.base     the source's framing (every note starts from it)
 * @param {{keys: object[], zones: object}|null} props.curve   the source's hit curve
 * @param {object} props.stage    LensFraming's stage
 */
export default function LensNotePanel({ notes, base, curve, trackId, stage }) {
  const [selected, setSelected] = useState(null)
  const groupRef = useRef(null)
  const playhead = usePlayhead()
  const sweep = useSweepLayer(trackId)
  const { primary, placements } = notes
  const mode = primary.mode
  useEffect(() => { setSelected(null) }, [primary.patternId, primary.noteId])

  const hitKeys = curve?.keys ?? []
  const zones = mode === 'Own' ? { ...DEFAULT_ZONES } : normalizeZones(curve?.zones)
  const noteLen = placements[0] ? placements[0].end - placements[0].start : primary.lengthTicks

  /** The note at a playhead tick. Off the note (or off the timeline), its start. */
  const frameAt = useLatest((tick) => {
    const r = noteTimeAtPlayhead(placements, tick)
    const inside = !!r?.inside
    const t = inside ? r.t : 0
    const at = { base, hitKeys, zones: curve?.zones, mode, noteLen: inside ? r.len : noteLen, t }
    const full = resolveNoteLens({ ...at, noteKeys: primary.keys })
    // Sweep is timeline-absolute: read it at the note's own tick.
    const sweepLayer = sweepLayerAt(sweep.keys, inside ? tick : placements[0]?.start ?? 0)
    return {
      t, inside, full, sweepLayer,
      resolved: applySweepLayer(full.resolved, sweepLayer),
      without: applySweepLayer(resolveNoteLens({ ...at, noteKeys: [] }).resolved, sweepLayer),
    }
  })
  const getPlayhead = useLatest(() => frameAt(playhead.ticks()))
  const compute = useLatest(() => {
    const f = getPlayhead()
    return {
      values: { base: f.full.base, hit: f.full.hit, note: f.full.note, sweep: f.sweepLayer, resolved: f.resolved },
      note: null,
    }
  })
  const seek = (t) => {
    const now = playhead.ticks()
    const place = placements.find((p) => now >= p.start && now < p.end) ?? placements[0]
    // The end tick belongs to the next note: stop one short of it.
    if (place) seekTo(Math.min(place.start + Math.round(t), place.end - 1))
  }

  const rows = [
    { id: 'base', label: 'Every note', layer: false },
    {
      id: 'hit', label: 'Hit curve', layer: true,
      status: mode === 'Own' ? 'off' : hitKeys.length === 0 ? 'none' : null,
    },
    { id: 'note', label: 'This note', layer: true, status: mode === 'Follow' || !primary.keys.length ? 'no keys' : null },
    sweep.stackRow,
    { id: 'resolved', label: 'Resolved', layer: false },
  ]

  return (
    <div data-testid="lens-note-panel">
      <div className={styles.row}>
        <span className={styles.rowLabel}>Plays</span>
        <div className={styles.rowControl}>
          <SegmentedControl
            size="sm" label="Note PanCrop state" options={MODE_OPTIONS} value={notes.mode}
            onChange={(m) => { setSelected(null); notes.setMode(m) }}
            hint={termHint('followNudgeOwn')}
          />
        </div>
      </div>
      <p className={styles.status} data-testid="lens-mode-line">{MODE_LINE[notes.mode]}</p>

      <NotePose notes={notes} base={base} stage={stage} frameAt={frameAt} span={noteSpan(noteLen, zones)} />

      <LensKeyLanes
        kind="note" zones={zones} lengthTicks={noteLen}
        ownKeys={primary.keys} inheritedKeys={mode === 'Own' ? [] : hitKeys}
        selected={selected} onSelect={setSelected} onOp={notes.applyOp} groupRef={groupRef}
        getPlayhead={getPlayhead} subscribePlayhead={playhead.subscribe}
        onSeek={placements.length ? seek : undefined}
        label={`PanCrop keys of the ${notes.count === 1 ? 'selected note' : 'first of the selected notes'}`}
      />
      {!primary.keys.length && placements.length > 0 && (
        <p className={styles.status}>
          To animate: set the framing, click later in the Head / Body / Tail strip, then set it again.
        </p>
      )}
      <LensKeyInspector
        keyObj={selected} kind="note" zones={zones} lengthTicks={noteLen}
        onOp={notes.applyOp} onSelect={setSelected} groupRef={groupRef}
      />
      <LayerValues
        rows={rows} compute={compute} playhead={playhead} trackId={trackId}
        label="PanCrop layers: the framing every note starts from, the hit curve, this note, sweep, and the resolved value"
      />
    </div>
  )
}
