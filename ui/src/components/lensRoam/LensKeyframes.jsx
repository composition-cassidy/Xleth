import { useCallback, useEffect, useRef, useState } from 'react'
import { Button, NumberBox, SectionHeader, SegmentedControl, logScale } from '../../ui-kit'
import { playheadClock } from '../../services/PlayheadClock.js'
import { seekTo } from '../../services/seekTo.js'
import { applyKeyOp, keysOfChannel, normalizeZones, resolveClipLens } from '../../lensRoam/lensKeyModel.js'
import { noteValueLabel, ticksFmt } from '../../lensRoam/lensFormats.js'
import { useClipKeys, useSweepKeys } from '../../lensRoam/useLensKeys.js'
import { applySweepLayer, sweepLayerAt } from '../../lensRoam/roamKeyModel.js'
import { requestMotionReveal } from '../timeline/motionReveal.js'
import { Field, Fields, useFold } from '../inspector/TrackSection.jsx'
import styles from '../inspector/Inspector.module.css'
import lens from './lensRoam.module.css'
import LensKeyInspector from './LensKeyInspector.jsx'
import LensKeyLanes from './LensKeyLanes.jsx'
import LensLayerStack from './LensLayerStack.jsx'

// The keyframe half of the PanCrop panel (docs/XLETH_LENS_ROAM_SPEC.md, P9): the hit
// curve every note of a source plays, and a Clip Track event's own keys. The picked
// notes' keys are LensNotePanel.jsx, which shares the pieces exported here.

const REFERENCE_SCALE = logScale(60, 15360)

const SHORT_NOTE_OPTIONS = [
  { value: 'Squash', label: 'Squash', hint: 'A note shorter than the head plus the tail plays all of it, squeezed to fit. The default.' },
  { value: 'Cut', label: 'Cut', hint: 'A note shorter than the head plus the tail keeps the tail whole and cuts the head short.' },
]

/** The engine's playhead (information: frame-rate, never through React state). */
export function usePlayhead() {
  const subscribe = useCallback((cb) => playheadClock.onFrame(() => cb()), [])
  const ticks = useCallback(() => playheadClock.positionBeats * 960, [])
  return { subscribe, ticks }
}

/** A function that always calls the latest closure, with one stable identity. */
export function useLatest(fn) {
  const ref = useRef(fn)
  ref.current = fn
  return useCallback((...args) => ref.current(...args), [])
}

/** The track's timeline-absolute Sweep layer, as keys and as its row of the layer stack. */
export function useSweepLayer(trackId) {
  const { keys } = useSweepKeys(trackId)
  return {
    trackId,
    keys: keys ?? [],
    stackRow: { id: 'sweep', label: 'Sweep', layer: true, status: keys?.length ? null : 'none' },
  }
}

/** Shows the track's Sweep rows in Motion view, where its keys are edited (R17). */
function SweepButton({ trackId }) {
  return (
    <div className={lens.actions}>
      <Button
        size="sm" disabled={trackId == null} onClick={() => requestMotionReveal(trackId, ['sweep'])}
        data-testid="lens-sweep-show-in-motion"
        hint="Show this track's Sweep rows in Motion view (`). A Sweep is a move that runs across several notes: zoom multiplies each note's framing, centre and rotation add to it."
      >
        Edit Sweep in Motion view
      </Button>
    </div>
  )
}

/** The keyframe lanes stay folded until asked for (remembered, one choice for clips and samples). */
export const KEYFRAMES_FOLD = 'pancrop.keyframes'

/** The fold's header names how many keys there are, so folded keys are never a secret. */
export function KeyframesHeader({ folded, onToggle, count }) {
  return (
    <SectionHeader open={!folded} onToggle={onToggle} hint="Edit the motion key by key">
      {count ? `Keyframes (${count})` : 'Keyframes'}
    </SectionHeader>
  )
}

/** What the framing is made of at the playhead: for checking a result, so folded until asked for. */
export function LayerValues({ rows, compute, playhead, trackId, label }) {
  const [folded, toggle] = useFold('pancrop.layers', true)
  return (
    <>
      <SectionHeader
        open={!folded} onToggle={toggle}
        hint="Every layer that adds to this framing, with its value at the playhead"
      >
        Layer values
      </SectionHeader>
      {!folded && (
        <>
          <LensLayerStack rows={rows} compute={compute} subscribePlayhead={playhead.subscribe} label={label} />
          <SweepButton trackId={trackId} />
        </>
      )}
    </>
  )
}

/** The hit curve's keys, over a reference note. */
export function HitKeyframes({ source, trackId }) {
  const { curve } = source
  const [selected, setSelected] = useState(null)
  const groupRef = useRef(null)
  const [referenceTicks, setReferenceTicks] = useState(960)

  if (!curve) return <p className={lens.note}>Loading hit curve…</p>

  const keys = curve.keys ?? []
  const zones = normalizeZones(curve.zones)
  const onOp = (op) => {
    const next = applyKeyOp(keys, op)
    if (next) source.write(next)
  }
  return (
    <div data-testid="lens-keyframes" data-kind="hit">
      <LensKeyLanes
        kind="note" zones={zones} lengthTicks={referenceTicks}
        ownKeys={keys} inheritedKeys={[]}
        selected={selected} onSelect={setSelected} onOp={onOp} groupRef={groupRef}
        label="Hit curve keys over a reference note"
      />
      <LensKeyInspector
        keyObj={selected} kind="note" zones={zones} lengthTicks={referenceTicks}
        onOp={onOp} onSelect={setSelected} groupRef={groupRef}
      />
      <div className={lens.fields}>
        <Fields>
          <Field label="Head" stretch>
            <NumberBox
              label="Head length" hideLabel min={0} max={960} defaultValue={120} value={zones.headTicks}
              format={ticksFmt.format} parse={ticksFmt.parse}
              onCommit={(headTicks) => source.write(keys, { headTicks: Math.round(headTicks) })}
              hint="How long the Head band is: ticks after the note starts. Default 120 (1/32)."
            />
          </Field>
          <Field label="Tail" stretch>
            <NumberBox
              label="Tail length" hideLabel min={0} max={960} defaultValue={240} value={zones.tailTicks}
              format={ticksFmt.format} parse={ticksFmt.parse}
              onCommit={(tailTicks) => source.write(keys, { tailTicks: Math.round(tailTicks) })}
              hint="How long the Tail band is: ticks before the note ends. Default 240 (1/16)."
            />
          </Field>
          <Field label="Short notes">
            <SegmentedControl
              size="sm" label="Short notes" options={SHORT_NOTE_OPTIONS} value={zones.shortNote}
              onChange={(shortNote) => source.write(keys, { shortNote })}
              hint="What a note shorter than the head plus the tail does with the curve."
            />
          </Field>
          <Field label="Preview note" stretch>
            <NumberBox
              label="Preview note length" hideLabel
              scale={REFERENCE_SCALE} defaultValue={960} value={referenceTicks}
              format={(v) => `${ticksFmt.format(v)}${noteValueLabel(v) ? ` · ${noteValueLabel(v)}` : ''}`}
              parse={ticksFmt.parse}
              onCommit={(v) => setReferenceTicks(Math.round(v))}
              hint="The length of the note the lanes show. It changes the view only, not the curve."
            />
          </Field>
        </Fields>
      </div>
      <SweepButton trackId={trackId} />
    </div>
  )
}

/**
 * A Clip Track event's keys, in ticks from its start.
 * @param {object} props
 * @param {number} props.clipId
 * @param {object} props.base          the event's static lens (what an unkeyed channel holds)
 * @param {{startTick:number, lengthTicks:number}} props.clipTiming
 */
export function ClipKeyframes({ clipId, trackId = null, base, clipTiming }) {
  const { keys, ready, write } = useClipKeys(clipId)
  const sweep = useSweepLayer(trackId)
  const [folded, toggle] = useFold(KEYFRAMES_FOLD, true)
  const [selected, setSelected] = useState(null)
  const groupRef = useRef(null)
  const playhead = usePlayhead()
  useEffect(() => { setSelected(null) }, [clipId])

  const len = Math.max(1, clipTiming?.lengthTicks ?? 1)
  const start = clipTiming?.startTick ?? 0
  const rel = useLatest(() => {
    const t = playhead.ticks() - start
    return { t: Math.min(Math.max(t, 0), len), inside: t >= 0 && t < len, before: t < 0 }
  })

  const compute = useLatest(() => {
    const r = rel()
    const res = resolveClipLens({ base, keys: keys ?? [], t: r.t })
    // Sweep: timeline-absolute, so the event's own tick (start + t) reads it.
    const sweepLayer = sweepLayerAt(sweep.keys, start + r.t)
    const keyed = {}
    for (const ch of ['zoom', 'centerX', 'centerY', 'rotationDeg']) {
      keyed[ch] = keysOfChannel(keys ?? [], ch).length ? res.resolved[ch] : null
    }
    return {
      values: { base: res.base, event: keyed, sweep: sweepLayer, resolved: applySweepLayer(res.resolved, sweepLayer) },
      note: r.inside ? `Playhead ${Math.round(r.t)} ticks into the clip.`
        : `Playhead is ${r.before ? 'before' : 'after'} this clip: showing its ${r.before ? 'first' : 'last'} frame.`,
    }
  })

  if (!ready) return <p className={lens.note}>Loading keys…</p>

  const onOp = (op) => {
    const next = applyKeyOp(keys, op)
    if (next) write(next)
  }
  const rows = [
    { id: 'base', label: 'Base', layer: false },
    { id: 'event', label: 'This clip', layer: false, status: keys.length ? null : 'no keys' },
    sweep.stackRow,
    { id: 'resolved', label: 'Resolved', layer: false },
  ]

  return (
    <>
      {keys.length > 0 && <p className={styles.status}>A value with keyframes follows them, not the value above.</p>}
      <KeyframesHeader folded={folded} onToggle={toggle} count={keys.length} />
      {!folded && (
        <div data-testid="lens-keyframes" data-kind="event">
          <LensKeyLanes
            kind="event" lengthTicks={len} base={base}
            ownKeys={keys} selected={selected} onSelect={setSelected} onOp={onOp} groupRef={groupRef}
            getPlayhead={rel} subscribePlayhead={playhead.subscribe} onSeek={(t) => seekTo(start + Math.round(t))}
            label="PanCrop keys of this clip, in ticks from its start"
          />
          <LensKeyInspector keyObj={selected} kind="event" lengthTicks={len} onOp={onOp} onSelect={setSelected} groupRef={groupRef} />
          <LayerValues
            rows={rows} compute={compute} playhead={playhead} trackId={trackId}
            label="PanCrop layers: base, this clip's keys, sweep, and the resolved value at the playhead"
          />
        </div>
      )}
    </>
  )
}
