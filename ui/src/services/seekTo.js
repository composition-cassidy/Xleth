import { getTransportState } from '../transportStore.js'
import { ticksToBeats } from '../constants/timeline.js'
import { playheadClock } from './PlayheadClock.js'
import { editCursor } from './EditCursor.js'

/** Move the playhead to a timeline tick, as a click on the ruler does. */
export function seekTo(tick) {
  const beats = ticksToBeats(tick)
  const bpm = getTransportState()?.bpm ?? 120
  playheadClock.seekLocally(beats * 60000 / bpm, bpm, playheadClock.isPlaying, beats)
  editCursor.setPosition(beats)
  // Stopped, a seek alone does not redraw the preview: ask for the frame, as the ruler does.
  window.xleth?.video?.requestPreviewFrameAtTimelinePosition?.({ beat: beats })
  window.xleth?.transport?.seek?.(beats)
}
