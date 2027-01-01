import { useEffect, useState } from 'react'
import useInspectorStore from '../../stores/useInspectorStore.js'
import { IconButton } from '../../ui-kit'
import { iconComponent } from '../../ui-kit/icons'
import useNoteSelectionStore, { sameIdSet } from '../../stores/useNoteSelectionStore.js'
import { useNoteSource } from '../../lensRoam/useLensKeys.js'
import TrackVideoProperties from '../timeline/TrackVideoProperties.jsx'
import ClipInspector from './ClipInspector.jsx'
import PatternSourceInspector from './PatternSourceInspector.jsx'
import MultiClipPanCrop from '../lensRoam/MultiClipPanCrop.jsx'
import styles from './Inspector.module.css'

const IcLock = iconComponent('lock-simple')
const IcLockOpen = iconComponent('lock-simple-open')
const NO_CLIPS = []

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

  // Notes picked in the Piano Roll or the Reel lane are a selection like any other: while
  // they were the last thing touched, the Inspector shows the PanCrop of their source. The
  // arrangement selection is untouched, and a pinned Inspector stays on its item.
  const noteSelection = useNoteSelectionStore((s) => s.byPattern)
  const [lastTouched, setLastTouched] = useState('arrangement')
  // Order matters: when one click changes both (a Reel ghost selects its track AND
  // its note), the effect declared last wins, and that is the note.
  useEffect(() => { setLastTouched('arrangement') }, [live])
  useEffect(() => { if (Object.keys(noteSelection).length) setLastTouched('notes') }, [noteSelection])
  // With nothing selected in the arrangement, notes that are still picked show too.
  const followNotes = !pinned && (lastTouched === 'notes' || !live)
  const noteSource = useNoteSource(followNotes)
  const fromNotes = followNotes && !!noteSource

  // Clips and notes picked together in Motion view, while those are still the selected clips.
  const withClips = useNoteSelectionStore((s) => s.withClips)
  const liveClips = live?.clipIds ?? (live?.kind === 'clip' ? [live.clipId] : [])
  const together = !pinned && withClips.length > 0 && sameIdSet(new Set(liveClips), new Set(withClips))

  const selection = pinned
    ?? (together || (fromNotes && noteSource.many)
      ? { kind: 'mixed', clipIds: together ? liveClips : NO_CLIPS, byPattern: noteSelection }
      : fromNotes ? { kind: 'blocks', count: 1, ...noteSource } : live)

  return (
    <div className={styles.frame}>
      {selection ? (
        <div className={styles.follow} data-pinned={pinned ? 'true' : undefined} data-testid="xleth-inspector-follow">
          <span className={styles.followText}>
            {pinned ? 'Pinned: stays on this item'
              : together ? 'Follows the selected clips and notes'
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

  if (selection.kind === 'mixed') return <MultiClipPanCrop clipIds={selection.clipIds} byPattern={selection.byPattern} />

  if (selection.kind === 'multi') {
    return (
      <Message testId="xleth-inspector-multi">
        {selection.count} {selection.noun} selected. The Inspector edits one {selection.noun === 'tracks' ? 'track' : 'clip'} at a time.
      </Message>
    )
  }

  return <Message>Select a clip or track to edit its properties</Message>
}
