import { Button } from '../ui-kit'
import { autoArrange } from './timeline/trackPlacement.js'
import { getTransportState } from '../transportStore.js'
import { playheadClock } from '../services/PlayheadClock.js'
import { editCursor } from '../services/EditCursor.js'
import { ticksToBeats } from '../constants/timeline.js'
import styles from './VideoPreview.module.css'

// A square-ish collage for n layers: 1 fills the canvas, 2 sit side by side, 4 is 2x2.
export function collageFor(n) {
  const columns = Math.max(1, Math.ceil(Math.sqrt(n)))
  return { columns, rows: Math.max(1, Math.ceil(n / columns)), gap: 0 }
}

function seekTo(tick) {
  const beats = ticksToBeats(tick)
  const bpm = getTransportState()?.bpm ?? 120
  playheadClock.seekLocally(beats * 60000 / bpm, bpm, false, beats)
  editCursor.setPosition(beats)
  // Stopped, a seek alone does not redraw the preview: ask for the frame, as the ruler does.
  window.xleth?.video?.requestPreviewFrameAtTimelinePosition?.({ beat: beats })
  window.xleth?.transport?.seek?.(beats)
}

/**
 * What the preview says when it has no picture to show, and the one step that fixes it.
 * `status` comes from usePreviewStatus. `onShowLayers` opens the Layers rail.
 */
export default function PreviewStatusOverlay({ status, onShowLayers }) {
  if (!status) return null

  if (status.kind === 'gap') {
    return (
      <div className={styles.gapChip} role="status" data-preview-status data-hint={`${status.title}. ${status.detail}`}>
        <span>{status.title}</span>
        {status.nextTick != null && (
          <Button size="sm" variant="ghost" onClick={() => seekTo(status.nextTick)} hint="Move the playhead to where the next picture starts">
            Next picture
          </Button>
        )}
      </div>
    )
  }

  const addToVideo = async () => {
    const { tracks, layout } = status.project
    const picked = tracks.filter((t) => status.trackIds.includes(t.id))
    await autoArrange(picked, layout, { ...collageFor(picked.length), addUnplaced: true })
  }

  return (
    <div className={styles.status} role="status" data-preview-status data-kind={status.kind}>
      <p className={styles.statusTitle}>{status.title}</p>
      <p className={styles.statusDetail}>{status.detail}</p>
      {status.missing?.length > 0 && (
        <p className={styles.statusDetail}>{status.missing.slice(0, 3).join(', ')}{status.missing.length > 3 ? ` and ${status.missing.length - 3} more` : ''}</p>
      )}
      {(status.kind === 'not-placed' || status.kind === 'hidden') && (
        <div className={styles.statusActions}>
          {status.kind === 'not-placed' && (
            <Button size="sm" variant="primary" onClick={addToVideo}
              hint={`Add ${status.trackIds.length === 1 ? 'the track' : `the ${status.trackIds.length} tracks`} as layers, side by side. One undo step`}>
              {status.trackIds.length === 1 ? 'Add it to the video' : `Add all ${status.trackIds.length} to the video`}
            </Button>
          )}
          {onShowLayers && (
            <Button size="sm" variant="ghost" onClick={onShowLayers} hint="Open the Layers list beside the picture">
              Choose in Layers
            </Button>
          )}
        </div>
      )}
    </div>
  )
}
