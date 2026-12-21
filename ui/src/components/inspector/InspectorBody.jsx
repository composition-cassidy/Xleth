import { useEffect, useState } from 'react'
import useInspectorStore from '../../stores/useInspectorStore.js'
import { Button, IconButton } from '../../ui-kit'
import { iconComponent } from '../../ui-kit/icons'
import useNoteSelectionStore from '../../stores/useNoteSelectionStore.js'
import useLensPanelMode from '../../lensRoam/lensPanelMode.js'
import { useNoteSource } from '../../lensRoam/useLensKeys.js'
import TrackVideoProperties from '../timeline/TrackVideoProperties.jsx'
import ClipInspector from './ClipInspector.jsx'
import PatternSourceInspector from './PatternSourceInspector.jsx'
import MultiClipPanCrop from '../lensRoam/MultiClipPanCrop.jsx'
import styles from './Inspector.module.css'

const IcLock = iconComponent('lock-simple')
const IcLockOpen = iconComponent('lock-simple-open')

function Message({ children, testId = 'xleth-inspector-empty' }) {
  return (
    <div className={styles.empty} data-testid={testId}>
      <p className={styles.emptyText}>{children}</p>
    </div>
  )
}

/**
 * Selection-driven: a track shows its identity and video properties, a clip
 * its clip properties. Anything else says plainly what it can and cannot show.
 * The line at the top says what the Inspector is following, and pins it.
 */
export default function InspectorBody() {
  const pinned = useInspectorStore((s) => s.pinned)
  const live = useInspectorStore((s) => s.selection)
  const togglePin = useInspectorStore((s) => s.togglePin)

  // Advanced Lens editing follows the NOTES the user picked in the Piano Roll or
  // the Reel lane: the Lens panel of that note's source replaces the arrangement
  // selection while the notes were the last thing touched. Simple mode never does
  // this (Advanced only reveals more), and the arrangement selection is untouched.
  // A pinned Inspector stays on its item: notes do not take it over.
  const advanced = useLensPanelMode((s) => s.mode) === 'advanced'
  const noteSelection = useNoteSelectionStore((s) => s.byPattern)
  const [lastTouched, setLastTouched] = useState('arrangement')
  // Order matters: when one click changes both (a Reel ghost selects its track AND
  // its note), the effect declared last wins, and that is the note.
  useEffect(() => { setLastTouched('arrangement') }, [live])
  useEffect(() => { if (Object.keys(noteSelection).length) setLastTouched('notes') }, [noteSelection])
  const followNotes = advanced && !pinned && lastTouched === 'notes'
  const noteSource = useNoteSource(followNotes)
  const fromNotes = followNotes && !!noteSource

  const selection = pinned ?? (fromNotes ? { kind: 'blocks', count: 1, ...noteSource } : live)

  // Simple mode with notes just picked in the Piano Roll: the Inspector stays on the
  // arrangement item, so say so and offer the switch (the follow rule itself is unchanged).
  const setMode = useLensPanelMode((s) => s.setMode)
  const pickedNotes = Object.values(noteSelection).reduce((n, ids) => n + (ids?.size ?? 0), 0)
  const notesCue = !advanced && !pinned && lastTouched === 'notes' && pickedNotes > 0

  return (
    <div className={styles.frame}>
      {selection ? (
        <div className={styles.follow} data-pinned={pinned ? 'true' : undefined} data-testid="xleth-inspector-follow">
          <span className={styles.followText}>
            {pinned ? 'Pinned: stays on this item'
              : fromNotes ? 'Follows the selected notes' : 'Follows the arrangement selection'}
          </span>
          <IconButton
            size="sm"
            label={pinned ? 'Unpin the Inspector' : 'Pin the Inspector to this item'}
            pressed={!!pinned}
            onClick={() => togglePin(selection)}
            hint={pinned
              ? 'Follow the selection again'
              : 'Keep the Inspector on this item while you select other things'}
            data-testid="xleth-inspector-pin"
          >
            {pinned ? <IcLock aria-hidden="true" /> : <IcLockOpen aria-hidden="true" />}
          </IconButton>
        </div>
      ) : null}
      {notesCue ? (
        <div className={styles.notesCue} data-testid="xleth-inspector-notes-cue">
          <span className={styles.followText}>
            {pickedNotes} {pickedNotes === 1 ? 'note' : 'notes'} picked in the Piano Roll
          </span>
          <Button
            size="sm" variant="ghost" onClick={() => setMode('advanced')}
            hint="Switch PanCrop to Advanced: the picked notes then take over the Inspector. Nothing in Simple moves"
          >
            Edit them here
          </Button>
        </div>
      ) : null}
      <div className={styles.frameBody}>
        <InspectorContent selection={selection} />
      </div>
    </div>
  )
}

function InspectorContent({ selection }) {
  const clip = useInspectorStore((s) => s.clip)
  const clipActions = useInspectorStore((s) => s.clipActions)

  if (!selection) return <Message>Select a clip or track to edit its properties</Message>

  if (selection.kind === 'track') return <TrackVideoProperties key={selection.trackId} trackId={selection.trackId} />

  if (selection.kind === 'clip') {
    if (!clip || clip.clip?.id !== selection.clipId || !clipActions) return <Message>Loading clip…</Message>
    return <ClipInspector key={selection.clipId} context={clip} actions={clipActions} />
  }

  if (selection.kind === 'blocks' && selection.count === 1 && selection.trackId != null && selection.regionId != null) {
    return <PatternSourceInspector key={`${selection.trackId}:${selection.regionId}`} selection={selection} />
  }

  if (selection.kind === 'blocks') {
    return (
      <Message testId="xleth-inspector-blocks">
        {selection.count === 1 ? 'Pattern block selected.' : `${selection.count} pattern blocks selected.`}{' '}
        Pattern blocks have no properties here; select the track to edit its video settings.
      </Message>
    )
  }

  if (selection.kind === 'multi' && selection.noun === 'clips' && selection.clipIds?.length) {
    return <MultiClipPanCrop clipIds={selection.clipIds} />
  }

  if (selection.kind === 'multi') {
    return (
      <Message testId="xleth-inspector-multi">
        {selection.count} {selection.noun} selected. The Inspector edits one {selection.noun === 'tracks' ? 'track' : 'clip'} at a time.
      </Message>
    )
  }

  return <Message>Select a clip or track to edit its properties</Message>
}
