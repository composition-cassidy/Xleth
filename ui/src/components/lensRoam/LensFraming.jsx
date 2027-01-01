import { NumberBox } from '../../ui-kit'
import { ZOOM_SCALE, degFmt, pctFmt, zoomFmt } from '../../lensRoam/lensFormats.js'
import { Field, Fields } from '../inspector/TrackSection.jsx'
import lens from './lensRoam.module.css'
import LensFrameCanvas from './LensFrameCanvas.jsx'

const PCT = { min: 0, max: 1, defaultValue: 0.5, format: pctFmt.format, parse: pctFmt.parse }
const BOXES = [
  {
    channel: 'zoom', label: 'Zoom',
    props: { scale: ZOOM_SCALE, defaultValue: 1, format: zoomFmt.format, parse: zoomFmt.parse },
    hint: 'Zoom into the frame. 1.00 is the chosen fit; above 1 crops in, below 1 pulls out.',
  },
  {
    channel: 'rotationDeg', label: 'Rotate',
    props: { min: -360, max: 360, defaultValue: 0, pxPerRange: 1440, format: degFmt.format, parse: degFmt.parse },
    hint: 'Turn the picture inside the layer. Positive is clockwise.',
  },
  {
    channel: 'centerX', label: 'Center X', props: PCT,
    hint: 'Which point of the source sits at the middle of the layer, across the source. 50 % is centred.',
  },
  {
    channel: 'centerY', label: 'Center Y', props: PCT,
    hint: 'Which point of the source sits at the middle of the layer, down the source. 50 % is centred.',
  },
  {
    channel: 'opacity', label: 'Opacity', props: { ...PCT, defaultValue: 1 },
    hint: 'How solid the picture is. Follows velocity and fades until you set it here; what you set then replaces them, here only. Ctrl+click: follow again.',
  },
]

/** An opacity nobody set reads "Follows"; a drag starts from full. */
export const followProps = (follows, onFollow, format = PCT.format) => ({
  inherited: follows,
  format: (v) => (follows ? 'Follows' : format(v)),
  defaultValue: follows ? 1 : undefined,
  onReset: () => { if (!follows) onFollow() },
})

/**
 * One framing: the source with the box over it, and the same values (and the
 * opacity) as number boxes. What an edit writes (a clip's or source's framing, or a key of the picked
 * notes) is the caller's business.
 *
 * @param {object} props
 * @param {object} props.lens
 * @param {{cellAspect:number, srcAspect:number, frameUrl:string|null}} props.stage
 * @param {(patch: object) => void} props.onPreview
 * @param {(patch: object) => void} props.onCommit   a typed or dragged value
 * @param {() => void} props.onCommitDraft           the end of a drag on the picture
 * @param {() => void} props.onCancel
 * @param {() => void} props.onFollowOpacity         drop the opacity set here (lens.opacity null = it follows)
 */
export default function LensFraming({ lens: value, stage, onPreview, onCommit, onCommitDraft, onCancel, onFollowOpacity }) {
  return (
    <>
      <LensFrameCanvas {...stage} lens={value} onPreview={onPreview} onCommit={onCommitDraft} onCancel={onCancel} />
      <div className={lens.fields}>
        <Fields>
          {BOXES.map(({ channel, label, props, hint }) => (
            <Field key={channel} label={label} stretch>
              <NumberBox
                label={label} hideLabel {...props} value={value[channel] ?? 1}
                {...(channel === 'opacity' ? followProps(value.opacity == null, onFollowOpacity) : null)}
                onChange={(v) => onPreview({ [channel]: v })}
                onCommit={(v) => onCommit({ [channel]: v })}
                onCancel={onCancel}
                hint={hint}
              />
            </Field>
          ))}
        </Fields>
      </div>
    </>
  )
}
