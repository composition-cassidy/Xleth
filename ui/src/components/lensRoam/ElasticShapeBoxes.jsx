import { NumberBox } from '../../ui-kit'
import { ELASTIC_AMPLITUDE, ELASTIC_PERIOD, sanitizeElastic } from '../../lensRoam/lensKeyModel.js'

// An Elastic key's two settings, typed or dragged. Each box changes only its own
// setting, so an edit of several selected keys keeps each key's other one.

export const ELASTIC_INTERP_OPTION = {
  value: 'Elastic',
  label: 'Elastic',
  hint: 'Overshoots the next key, then bounces into it. Amplitude and Period shape the bounce.',
}

const BOXES = [
  { label: 'Amplitude', hint: 'How far it overshoots', step: 0.05, range: ELASTIC_AMPLITUDE },
  { label: 'Period', hint: 'Time between bounces', step: 0.01, range: ELASTIC_PERIOD },
]

const format = (v) => v.toFixed(2)
const quantize = (v) => Math.round(v * 100) / 100

/**
 * @param {object} props
 * @param {number[]} props.elastic   [amplitude, period]
 * @param {(shape: Array<number|null>) => void} props.onChange  one commit; null = leave that setting
 * @param {React.ComponentType<{label: string}>} [props.Row]    the host's labelled row; without one the boxes label themselves
 */
export default function ElasticShapeBoxes({ elastic, onChange, Row = null }) {
  const values = sanitizeElastic(elastic)
  return BOXES.map(({ label, hint, step, range }, i) => {
    const box = (
      <NumberBox
        key={label} label={label} hideLabel={!!Row} width={Row ? 88 : 104} hint={hint}
        value={values[i]} min={range.min} max={range.max} defaultValue={range.default}
        step={step} quantize={quantize} format={format}
        onCommit={(v) => { if (v !== values[i]) onChange(i === 0 ? [v, null] : [null, v]) }}
      />
    )
    return Row ? <Row key={label} label={label} stretch>{box}</Row> : box
  })
}
