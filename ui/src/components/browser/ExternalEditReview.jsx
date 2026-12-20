import { useEffect, useSyncExternalStore } from 'react'
import { Button, THIN_SPACE } from '../../ui-kit'
import { midiToNoteName } from '../../constants/labels.js'
import useExternalEditStore from '../../stores/externalEditStore.js'
import { getActivePreviewId, getMediaPort, subscribePreview, togglePreview } from '../samplePreview.js'
import { useToast } from '../Toast.jsx'
import { formatSampleDuration } from './browserFormat.js'
import styles from './ExternalEditReview.module.css'

const plural = (n, one) => `${n} ${one}${n === 1 ? '' : 's'}`
const channelsText = (info) => (info.channels === 1 ? 'Mono' : info.channels === 2 ? 'Stereo' : info.layout)

/** The rows that compare the two files: [name, original, processed, changed]. */
export function compareAudio(original, processed) {
  if (!original || !processed) return []
  const rows = [
    // A millisecond of padding from the editor is not a change worth flagging.
    ['Length', formatSampleDuration(original.duration), formatSampleDuration(processed.duration), Math.abs(original.duration - processed.duration) >= 0.005],
    ['Rate', `${original.sampleRate}${THIN_SPACE}Hz`, `${processed.sampleRate}${THIN_SPACE}Hz`, original.sampleRate !== processed.sampleRate],
    ['Channels', channelsText(original), channelsText(processed), channelsText(original) !== channelsText(processed)],
  ]
  return rows
}

export function usageText(usage) {
  if (!usage) return null
  const parts = [usage.patterns ? plural(usage.patterns, 'pattern') : null, usage.clips ? plural(usage.clips, 'clip') : null].filter(Boolean)
  if (!parts.length) return 'Not used in the song yet.'
  return `Used by ${parts.join(' and ')}: ${usage.patterns + usage.clips === 1 ? 'it plays' : 'all of them play'} the processed audio after Apply.`
}

function AuditionButton({ id, label, play }) {
  const playing = useSyncExternalStore(subscribePreview, getActivePreviewId) === id
  return (
    <Button size="sm" onClick={play} aria-pressed={playing} hint={playing ? 'Stop' : `Listen to the ${label.toLowerCase()} audio`}>
      {playing ? `Stop ${label.toLowerCase()}` : `Play ${label.toLowerCase()}`}
    </Button>
  )
}

function Session({ session, region, sourceFilePath }) {
  const { close, apply, undoApply, acceptRoot } = useExternalEditStore.getState()
  const { regionId, status, processed, usage, busy } = session
  const name = region?.name || session.name
  const audition = async (previewRegion, filePath) =>
    togglePreview({ region: previewRegion, sourceFilePath: filePath, mediaPort: await getMediaPort() })

  if (status === 'starting' || status === 'editing') {
    return (
      <section className={styles.card} aria-label={`Editing ${name}`} data-status={status}>
        <p className={styles.title} title={name}>{status === 'starting' ? `Opening ${name}…` : `Editing ${name}`}</p>
        {status === 'editing' ? (
          <p className={styles.text} data-hint={session.workingPath}>
            Save the file in your editor, or export a WAV beside it. It shows up here to compare before anything changes.
          </p>
        ) : null}
        <div className={styles.actions}>
          <Button size="sm" onClick={() => close(regionId)} hint="Stop waiting for this file. The sample stays as it is.">Stop waiting</Button>
        </div>
      </section>
    )
  }

  if (status === 'applied') {
    const root = region?.rootNote
    const back = session.undo?.revert ? 'Revert to original' : 'Undo'
    return (
      <section className={styles.card} aria-label={`Applied to ${name}`} data-status={status}>
        <p className={styles.title} title={name}>{`Applied to ${name}`}</p>
        <p className={styles.text}>{`The picture, trim and root note${root != null ? ` (${midiToNoteName(root)})` : ''} are unchanged.`}</p>
        <div className={styles.actions}>
          {session.suggestedRoot != null ? (
            <Button size="sm" onClick={() => acceptRoot(regionId)} hint="The processed file names this as its root note. Nothing changes unless you choose it.">
              {`Set root to ${midiToNoteName(session.suggestedRoot)}`}
            </Button>
          ) : null}
          {session.undo ? <Button size="sm" disabled={busy} onClick={() => undoApply(regionId)} hint="Play the audio this sample had before Apply. Ctrl+Z does not cover audio replacement.">{back}</Button> : null}
          <Button size="sm" onClick={() => close(regionId)} hint="Close this card. Revert Audio stays in the sample's menu.">Done</Button>
        </div>
      </section>
    )
  }

  const processedId = `processed-${regionId}`
  return (
    <section className={styles.card} aria-label={`Processed audio for ${name}`} data-status={status}>
      <p className={styles.title} title={name}>{`Processed audio for ${name}`}</p>
      <table className={styles.compare}>
        <thead><tr><th /><th scope="col">Original</th><th scope="col">Processed</th></tr></thead>
        <tbody>
          {compareAudio(session.original, processed.info).map(([label, a, b, changed]) => (
            <tr key={label} data-changed={changed || undefined}>
              <th scope="row">{label}</th><td>{a}</td><td>{changed ? `${b} (changed)` : b}</td>
            </tr>
          ))}
        </tbody>
      </table>
      {usageText(usage) ? <p className={styles.text}>{usageText(usage)}</p> : null}
      <div className={styles.actions}>
        {region ? <AuditionButton id={region.id} label="Original" play={() => audition(region, sourceFilePath)} /> : null}
        <AuditionButton
          id={processedId} label="Processed"
          play={() => audition({ id: processedId, startTime: 0, endTime: processed.info.duration }, processed.filePath)}
        />
      </div>
      <div className={styles.actions}>
        <Button size="sm" variant="primary" disabled={busy} onClick={() => apply(regionId)} hint="Play the processed audio for this sample everywhere it is used. The picture and the root note stay.">Apply</Button>
        <Button size="sm" disabled={busy} onClick={() => close(regionId)} hint="Change nothing. The processed file stays on disk.">Discard</Button>
      </div>
    </section>
  )
}

/** Samples being edited in another program: waiting, ready to compare, or just applied. Above the sample list. */
export default function ExternalEditReview({ regions, sources }) {
  const sessions = useExternalEditStore((s) => s.sessions)
  const list = Object.values(sessions)
  if (!list.length) return null
  return (
    <div className={styles.stack} data-testid="external-edit-review">
      {list.map((session) => {
        const region = regions.find((r) => r.id === session.regionId) ?? null
        return <Session key={session.regionId} session={session} region={region} sourceFilePath={region ? sources[region.sourceId]?.filePath : null} />
      })}
    </div>
  )
}

/** The store's messages as status lines. Mounted at the root, so they show with the Browser closed. */
export function ExternalEditNotices() {
  const notice = useExternalEditStore((s) => s.notice)
  const { showToast } = useToast()
  useEffect(() => {
    if (!notice) return
    showToast(notice.message, notice.level)
    useExternalEditStore.getState().clearNotice()
  }, [notice, showToast])
  return null
}
