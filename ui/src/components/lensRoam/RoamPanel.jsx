import { useCallback, useEffect, useMemo, useState } from 'react'
import {
  Button, NumberBox, SegmentedControl, Select, logScale, requestHintRefresh,
} from '../../ui-kit'
import {
  CROP_MAX, OFFSET_RANGE_CELLS, SCALE_MAX, SCALE_MIN, cellGeometry, cellsToDisplay, displayToCells, roamIsIdentity,
} from '../../lensRoam/lensRoamModel.js'
import { playheadTick, useRoamValue, useTrackGeometry, usePlayheadTick } from '../../lensRoam/useLensRoam.js'
import { runMotionPlan } from '../../motion/motionPlan.js'
import { MAX_PARENT_DEPTH, indexTracks, lookupTrack } from '../../motion/parentModel.js'
import { propertyFor } from '../../motion/schema.js'
import ParentPicker, { PARENT_PICKER_HINT, PARENT_PICKER_MODS } from '../motionView/ParentPicker.jsx'
import { FOLLOW_HINTS, linkScalePlan } from '../../motion/providers/roamProvider.js'
import { cellFmt, cropFmt, degFmt, pctFmt, pxFmt } from './roamFormats.js'
import RoamKeys, { RoamAutoKeyToggle } from './RoamKeys.jsx'
import { Field, Fields, TrackSection, trackStyles as t } from '../inspector/TrackSection.jsx'
import { termHint } from '../../glossary.js'

// Track Motion (the engine's Roam, docs/XLETH_LENS_ROAM_SPEC.md): places the
// LAYER on the canvas. What is shown and typed is the result: Position X / Y
// (the layer's centre, from the canvas centre), Width and Height. What is stored
// is an offset and a scale on top of the layer's rest box (the whole canvas for
// a new layer), one channel per field, so each field keys on its own. Units
// only chooses how it is shown. The handles for the same values live on the
// viewer overlay (RoamOverlayCanvas), which previews through the same draft, so
// a drag here moves the outline there.
//
// Parent (docs/XLETH_MOTION_VIEW_DESIGN.md R6, R8, 5.6): the picker at the top of
// the section makes this cell follow another track's Roam. Alt held while choosing
// keeps the cell where it is on screen (the engine adjusts its UNKEYED Roam base at
// the playhead); the line under the picker then says what happened, naming any
// keyed channel that could not be kept.
//
// variant 'trail' (a Trail clone, docs/XLETH_CLONE_SPEC.md): its ADDED Roam, an
// offset on top of the delayed source position. Only Offset X and Y apply (the
// engine ignores the rest), so only they are shown; there is no Parent (a Trail
// cannot have one), no Bounds / Layer, and no pixel units (it has no cell).

const nameOf = (track, id) => track?.name || `Track ${id}`
const TRAIL_CHANNELS = ['offsetX', 'offsetY']

/** 'Offset X, Y and Scale': schema labels, offsets sharing their first word. */
function channelList(channels) {
  const order = ['offsetX', 'offsetY', 'scale', 'scaleY', 'rotationDeg', 'cropLeft', 'cropRight', 'cropTop', 'cropBottom', 'opacity']
  const labels = order.filter((c) => channels.includes(c)).map((c) => propertyFor('roam', c)?.label ?? c)
  const merged = []
  for (const l of labels) {
    const prev = merged[merged.length - 1]
    const [head, ...rest] = l.split(' ')
    if (prev && rest.length && prev.head === head) prev.tails.push(rest.join(' '))
    else merged.push({ head, tails: rest.length ? [rest.join(' ')] : [], label: l })
  }
  const parts = merged.map((m) => (m.tails.length > 1 ? `${m.head} ${m.tails.join(', ')}` : m.label))
  const plural = labels.length > 1
  const text = parts.length > 1 ? `${parts.slice(0, -1).join(', ')} and ${parts[parts.length - 1]}` : parts[0] ?? ''
  return { text, plural }
}

/**
 * The line shown (and put in the hint bar) after a Parent choice (R6), or null.
 *   res  setTrackParent's post-state (null when the call failed)
 */
function parentChangeNote(res, { keepOnScreen, parentName, chosen }) {
  if (!res) return 'The parent could not be set: the engine refused the change.'
  switch (res.rejected) {
    case 'self': return 'A track cannot follow itself.'
    case 'cycle': return `Not attached: ${parentName} already follows this track, so that would be a loop.`
    case 'too_deep': return `Not attached: the chain would be deeper than ${MAX_PARENT_DEPTH} parents.`
    case 'unknown_track': return 'Not attached: that track no longer exists.'
    default: break
  }
  if (!res.changed) return null
  const lead = chosen < 0 ? 'Detached.' : `Now follows ${parentName}.`
  if (!keepOnScreen) return `${lead} Its Track Motion values are kept, so it may jump; hold Alt while choosing to keep it in place.`
  if (res.keepOnScreenSkipped) return `${lead} It has no layer at the playhead, so there was no place on screen to keep.`
  const lost = Array.isArray(res.uncompensated) ? res.uncompensated : []
  if (lost.length) {
    const { text, plural } = channelList(lost)
    return `${lead} ${text} ${plural ? 'are' : 'is'} keyed: ${plural ? 'they keep their' : 'it keeps its'} keys and may jump.`
  }
  return `${lead} It keeps its place on screen.`
}

const LINK_OPTIONS = [
  { value: 'Linked', label: 'Locked', hint: 'Width and Height change together: the layer keeps its shape.' },
  { value: 'Free', label: 'Free', hint: 'Width and Height change on their own.' },
]
const FOLLOW_OPTIONS = [{ value: 'Off', label: 'Off' }, { value: 'On', label: 'On' }]
// How far a layer's centre can be typed or dragged from the canvas centre, in canvases.
const POSITION_RANGE = 2
// A track that is not in the video yet: its Track Motion still reads against the whole canvas.
// A layer at rest: on its rest box, whole and solid. Bounds and Layer are not part of it.
const REST = {
  offsetX: 0, offsetY: 0, scale: 1, scaleY: 1, scaleLinked: true, rotationDeg: 0,
  cropLeft: 0, cropRight: 0, cropTop: 0, cropBottom: 0, opacity: 1,
}
const FREE_GEO = { home: { x: 0, y: 0, w: 1, h: 1 }, unit: { w: 1, h: 1 }, canvasW: 1920, canvasH: 1080 }
const CROP_EDGES = [
  { key: 'cropLeft', label: 'Crop left', side: 'left' },
  { key: 'cropRight', label: 'Crop right', side: 'right' },
  { key: 'cropTop', label: 'Crop top', side: 'top' },
  { key: 'cropBottom', label: 'Crop bottom', side: 'bottom' },
]
const UNIT_OPTIONS = [
  { value: 'Cells', label: 'Percent', hint: 'Show position and size in percent of the canvas.' },
  { value: 'Pixels', label: 'Pixels', hint: 'Show position and size in project canvas pixels.' },
]
const BOUNDS_OPTIONS = [
  { value: 'Clip', label: 'Clip', hint: 'Cut the layer off at its rest box.' },
  { value: 'Float', label: 'Float', hint: 'Let the layer go anywhere on the canvas.' },
]
const LAYER_OPTIONS = [
  { value: 'GridOrder', label: 'Layer order', hint: "Keep the layer's place in the layer list." },
  { value: 'AboveNeighbours', label: 'Above neighbours', hint: 'Draw over the layers that have a rest box of their own.' },
  { value: 'Top', label: 'Top', hint: 'Draw over everything.' },
]

// Units is a display choice: remembered for the session's next launch, never sent.
const UNITS_KEY = 'xleth.roam.units'
function readUnits() {
  try {
    const v = window.localStorage?.getItem(UNITS_KEY)
    return v === 'Pixels' ? 'Pixels' : 'Cells'
  } catch { return 'Cells' }
}
function writeUnits(v) {
  try { window.localStorage?.setItem(UNITS_KEY, v) } catch { /* storage can be blocked */ }
}

export default function RoamPanel({ trackId, context, variant = 'cell', sourceName = null }) {
  const roamState = useRoamValue(trackId)
  const { roam, ready, preview, commit, cancel, reset, keyed, autoKey, resolveAt } = roamState
  const keyCount = roamState.committedKeys?.length ?? 0
  const { layout, track, tracks } = useTrackGeometry(trackId)
  const geo = useMemo(() => cellGeometry(layout, track), [layout, track])
  const [units, setUnits] = useState(readUnits)
  useEffect(() => { writeUnits(units) }, [units])
  // The playhead, at the display rate, only while some parameter is keyed.
  const tick = usePlayheadTick(roamState.keyed.size > 0)

  // Parent: the picker and what the last choice did (R6). The note belongs to one track.
  const tracksById = useMemo(() => indexTracks(tracks), [tracks])
  const [parentNote, setParentNote] = useState(null)
  useEffect(() => { setParentNote(null) }, [trackId])
  const parentId = ready ? roamState.parentTrackId : undefined
  const adopt = roamState.adopt
  const chooseParent = useCallback(async (pid, { keepOnScreen } = {}) => {
    const write = { kind: 'parent', trackId, parentTrackId: pid }
    // Keep on screen at the playhead: the engine solves the unkeyed base there.
    if (keepOnScreen) write.opts = { keepOnScreen: true, tick: Math.max(0, Math.round(playheadTick())) }
    const run = await runMotionPlan([write], pid < 0 ? 'Detach from parent' : 'Set parent')
    const res = run.results[0] ?? null
    adopt(res)
    const msg = parentChangeNote(res, { keepOnScreen: !!keepOnScreen, parentName: nameOf(lookupTrack(tracksById, pid), pid), chosen: pid })
    setParentNote(msg)
    if (msg) requestHintRefresh({ hint: msg, mods: PARENT_PICKER_MODS })
  }, [trackId, tracksById, adopt])

  if (!ready) {
    return (
      <TrackSection id="roam" title="Track Motion">
        <p className={t.note}>Loading Track Motion…</p>
      </TrackSection>
    )
  }

  // A track that is not in the video has no pixel size to show.
  const pixelsOk = !!geo
  const shown = units === 'Pixels' && pixelsOk ? 'Pixels' : 'Cells'
  const pxX = geo?.cellPx.w ?? 1
  const pxY = geo?.cellPx.h ?? 1
  const offsetRange = (px) => (shown === 'Pixels' ? OFFSET_RANGE_CELLS * px : OFFSET_RANGE_CELLS)
  const fmt = shown === 'Pixels' ? pxFmt : cellFmt

  const set = (patch) => { commit(patch) }
  const linked = roam.scaleLinked !== false
  // Link / unlink Scale X and Y as one undo step (the plan also copies the Scale keys to Scale Y).
  const setLinked = async (next) => {
    const data = { roamByTrack: new Map([[trackId, { roam, keys: roamState.committedKeys ?? [] }]]) }
    const run = await runMotionPlan(linkScalePlan(trackId, data, Math.max(0, Math.round(playheadTick())), next), next ? 'Lock aspect' : 'Unlock aspect')
    for (const res of run.results) adopt(res)
  }
  const identity = variant === 'trail'
    ? roamIsIdentity(roam)
    : Object.keys(REST).every((k) => (k === 'scaleY' && roam.scaleLinked !== false) || (roam[k] ?? REST[k]) === REST[k])
  const floating = roam.bounds === 'Float'
  const parentTrack = parentId >= 0 ? lookupTrack(tracksById, parentId) : null
  const placeSummary = identity ? 'At rest' : 'Placed'
  const summary = parentTrack ? `Follows ${nameOf(parentTrack, parentId)} · ${placeSummary.toLowerCase()}` : placeSummary

  // A KEYED parameter follows its keys, so its box shows the cell's value at the
  // playhead (draft included) and only edits when Auto-key is on (the edit becomes a
  // key at the playhead). With Auto-key off it is read-only: the base would be ignored.
  const shownRoam = keyed.size > 0 ? resolveAt(tick) : roam
  const locked = (ch) => keyed.has(ch) && !autoKey
  const lockedHint = (ch) => (locked(ch)
    ? 'Keyed: this value follows its keys. Edit them in Motion view, or turn on Auto-key to write a key at the playhead.'
    : keyed.has(ch) ? 'Keyed: with Auto-key on, a change writes a key at the playhead.' : null)

  const offsetBox = (axis, px) => {
    const key = axis === 'X' ? 'offsetX' : 'offsetY'
    const range = offsetRange(px)
    return (
      <NumberBox
        key={`${key}-${shown}`}
        label={`Position ${axis}`} hideLabel width={96} min={-range} max={range} bipolar centre={0} defaultValue={0}
        value={cellsToDisplay(shownRoam[key], shown, px)} format={fmt.format} parse={fmt.parse}
        pxPerRange={400} disabled={locked(key)}
        onChange={(v) => preview({ [key]: displayToCells(v, shown, px) })}
        onCommit={(v) => set({ [key]: displayToCells(v, shown, px) })}
        onCancel={cancel}
        hint={lockedHint(key) ?? (variant === 'trail'
          ? `Push the Trail ${axis === 'X' ? 'sideways' : 'up or down'} from where ${sourceName ?? 'its source'} was. Positive is ${axis === 'X' ? 'right' : 'down'}. Stored as a share of the canvas.`
          : `Move the layer ${axis === 'X' ? 'across' : 'down'} the picture. Positive is ${axis === 'X' ? 'right' : 'down'}. Stored as a share of the canvas, so it keeps its proportion if the canvas size changes.`)}
      />
    )
  }

  // The layer's own numbers (main variant): position of its centre from the canvas
  // centre and its size, in percent of the canvas or canvas pixels.
  const g = geo ?? FREE_GEO
  const layerFmt = shown === 'Pixels' ? pxFmt : pctFmt
  const positionBox = (axis) => {
    const x = axis === 'X'
    const key = x ? 'offsetX' : 'offsetY'
    const k = shown === 'Pixels' ? (x ? g.canvasW : g.canvasH) : 100
    const rest = x ? g.home.x + g.home.w / 2 : g.home.y + g.home.h / 2
    const unit = x ? g.unit.w : g.unit.h
    const toOffset = (v) => (v / k + 0.5 - rest) / unit
    return (
      <NumberBox
        key={`${key}-${shown}`}
        label={`Position ${axis}`} hideLabel width={96} min={-POSITION_RANGE * k} max={POSITION_RANGE * k} bipolar centre={0} defaultValue={0}
        value={(rest + shownRoam[key] * unit - 0.5) * k} format={layerFmt.format} parse={layerFmt.parse}
        pxPerRange={1600} disabled={locked(key)}
        onChange={(v) => preview({ [key]: toOffset(v) })}
        onCommit={(v) => set({ [key]: toOffset(v) })}
        onCancel={cancel}
        hint={lockedHint(key) ?? `Where the layer's centre is, ${x ? 'across' : 'down'} the canvas. 0 is the middle; positive is ${x ? 'right' : 'down'}.`}
      />
    )
  }
  const sizeBox = (dim) => {
    const w = dim === 'Width'
    const key = w || linked ? 'scale' : 'scaleY'
    const full = (w ? g.home.w : g.home.h) * (shown === 'Pixels' ? (w ? g.canvasW : g.canvasH) : 100)
    return (
      <NumberBox
        key={`${dim}-${shown}`}
        label={dim} hideLabel width={96} scale={logScale(SCALE_MIN * full, SCALE_MAX * full)} defaultValue={full}
        value={shownRoam[key] * full} format={layerFmt.format} parse={layerFmt.parse} disabled={locked(key)}
        onChange={(v) => preview({ [key]: v / full })}
        onCommit={(v) => set({ [key]: v / full })}
        onCancel={cancel}
        hint={lockedHint(key) ?? (linked
          ? `The layer's ${dim.toLowerCase()}. Aspect is locked, so its ${w ? 'height' : 'width'} follows.`
          : `The layer's ${dim.toLowerCase()}, about its own centre. The picture is re-framed to fit, not squashed.`)}
      />
    )
  }

  if (variant === 'trail') {
    const zero = !(roam.offsetX || roam.offsetY)
    return (
      <>
        <TrackSection
          id="trailRoam" title="Track Motion · added" testId="xleth-roam-panel"
          summary={zero ? 'No added offset' : 'Offset from the source'}
          hint={context ?? `An offset added on top of where ${sourceName ?? 'the source'} was. Only Position X and Y apply`}
        >
          <Fields>
            <Field label="Position X (added)" stretch>{offsetBox('X', pxX)}</Field>
            <Field label="Position Y (added)" stretch>{offsetBox('Y', pxY)}</Field>
          </Fields>
          <div className={t.actions}>
            <Button
              size="sm" onClick={() => set({ offsetX: 0, offsetY: 0 })} disabled={zero}
              hint="Set the added offset back to zero: the Trail sits exactly on the source's delayed path. Keys are kept."
            >
              Reset offset
            </Button>
          </div>
        </TrackSection>
        <TrackSection
          id="trailRoamKeys" title="Track Motion keys"
          summary={keyCount === 0 ? 'No keys' : `${keyCount} key${keyCount === 1 ? '' : 's'}`}
          hint="Keyframes that move the added offset over time"
          actions={<RoamAutoKeyToggle autoKey={autoKey} />}
        >
          <RoamKeys trackId={trackId} roam={roamState} placed channels={TRAIL_CHANNELS} />
        </TrackSection>
      </>
    )
  }

  return (
    <>
      <TrackSection
        id="roam" title="Track Motion" testId="xleth-roam-panel"
        summary={summary}
        hint={context ?? termHint('trackMotion')}
        actions={(
          <SegmentedControl
            size="sm" label="Track Motion units" value={shown}
            options={UNIT_OPTIONS.map((o) => (o.value === 'Pixels' && !pixelsOk ? { ...o, disabled: true } : o))}
            onChange={setUnits}
            hint="How position and size are shown: percent of the canvas, or canvas pixels."
          />
        )}
      >
        <div className={t.actions}>
          <ParentPicker
            trackId={trackId} tracks={tracks} tracksById={tracksById} parentTrackId={parentId}
            onChoose={chooseParent} data-testid="roam-parent-picker"
            hint={parentNote ? `${parentNote} ${PARENT_PICKER_HINT}` : undefined}
          />
        </div>
        {parentNote ? <p className={t.note} role="status" data-testid="roam-parent-note">{parentNote}</p> : null}
        <Fields>
          <Field label="Position X" stretch>{positionBox('X')}</Field>
          <Field label="Position Y" stretch>{positionBox('Y')}</Field>
          <Field label="Width" stretch>{sizeBox('Width')}</Field>
          <Field label="Height" stretch>{sizeBox('Height')}</Field>
          <Field label="Aspect">
            <SegmentedControl
              size="sm" label="Lock aspect" value={linked ? 'Linked' : 'Free'}
              options={LINK_OPTIONS}
              onChange={(v) => setLinked(v === 'Linked')}
              hint="Locked: Width and Height change together. Free: each on its own; the picture is re-framed to the new shape (PanCrop decides how)."
            />
          </Field>
          <Field label="Rotate" stretch>
            <NumberBox
              label="Rotate" hideLabel width={96} min={-360} max={360} bipolar centre={0} defaultValue={0} pxPerRange={1440}
              value={shownRoam.rotationDeg} format={degFmt.format} parse={degFmt.parse} disabled={locked('rotationDeg')}
              onChange={(rotationDeg) => preview({ rotationDeg })}
              onCommit={(rotationDeg) => set({ rotationDeg })}
              onCancel={cancel}
              hint={lockedHint('rotationDeg') ?? 'Turn the layer about its own centre. Positive is clockwise.'}
            />
          </Field>
          <Field label="Opacity" stretch>
            <NumberBox
              label="Opacity" hideLabel width={96} min={0} max={1} defaultValue={1} pxPerRange={400}
              value={shownRoam.opacity ?? 1} format={cropFmt.format} parse={cropFmt.parse} disabled={locked('opacity')}
              onChange={(opacity) => preview({ opacity })}
              onCommit={(opacity) => set({ opacity })}
              onCancel={cancel}
              hint={lockedHint('opacity') ?? 'How solid the layer is. 0 % hides it: key it with Hold to switch a layer on and off.'}
            />
          </Field>
          {(track?.type === 'Pattern' ? ['followVelocity'] : ['followVelocity', 'followFades']).map((key) => (
            <Field key={key} label={propertyFor('roam', key).label}>
              <SegmentedControl
                size="sm" label={propertyFor('roam', key).label} options={FOLLOW_OPTIONS}
                value={roam[key] === false ? 'Off' : 'On'}
                onChange={(v) => set({ [key]: v === 'On' })}
                hint={FOLLOW_HINTS[key]}
              />
            </Field>
          ))}
          {CROP_EDGES.map(({ key, label, side }) => (
            <Field key={key} label={label} stretch>
              <NumberBox
                label={label} hideLabel width={96} min={0} max={CROP_MAX} defaultValue={0} pxPerRange={400}
                value={shownRoam[key]} format={cropFmt.format} parse={cropFmt.parse} disabled={locked(key)}
                onChange={(v) => preview({ [key]: v })}
                onCommit={(v) => set({ [key]: v })}
                onCancel={cancel}
                hint={lockedHint(key) ?? `Trim the ${side} edge of the layer. The picture keeps its shape, the trimmed part just stops showing.`}
              />
            </Field>
          ))}
          <Field label="Bounds">
            <SegmentedControl
              size="sm" label="Track Motion bounds" options={BOUNDS_OPTIONS} value={roam.bounds}
              onChange={(bounds) => set({ bounds })}
              hint="Float lets the layer go anywhere. Clip cuts it off at its rest box."
            />
          </Field>
          <Field label="Layer" stretch>
            <Select
              size="sm" ariaLabel="Track Motion layer" value={roam.layer} options={LAYER_OPTIONS} disabled={!floating}
              onChange={(layer) => set({ layer })}
              hint={floating ? 'Where the layer draws relative to the others.' : 'Layer applies when Bounds is Float.'}
            />
          </Field>
        </Fields>
        <div className={t.actions}>
          <Button
            size="sm" onClick={() => set(Object.fromEntries(Object.entries(REST).filter(([k]) => !keyed.has(k))))} disabled={identity}
            hint="Return the layer to its rest box: centred position, rest size, no crop, no rotation, full opacity. Keys are kept: Clear keys removes them."
          >
            Reset
          </Button>
        </div>
      </TrackSection>
      <TrackSection
        id="roamKeys" title="Track Motion keys"
        summary={keyCount === 0 ? 'No keys' : `${keyCount} key${keyCount === 1 ? '' : 's'}`}
        hint="Keyframes that move the layer over time"
        actions={<RoamAutoKeyToggle autoKey={autoKey} />}
      >
        <RoamKeys trackId={trackId} roam={roamState} placed={!!geo} />
      </TrackSection>
    </>
  )
}
