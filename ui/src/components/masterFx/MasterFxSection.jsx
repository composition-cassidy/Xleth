import { Checkbox, IconButton, NumberBox, SectionHeader, Select, THIN_SPACE } from '../../ui-kit'
import { iconComponent } from '../../ui-kit/icons'
import { playheadTick } from '../../lensRoam/useLensRoam.js'
import { upsertOriginKey } from '../../motion/providers/common.js'
import {
  INTENSITY_CHANNEL, MASTER_FX_TYPES, masterFxIntensityAt, masterFxLabel, masterFxType, newMasterFx,
} from '../../masterFx/masterFxModel.js'
import { useMasterFx, useMasterFxStore } from '../../masterFx/masterFxStore.js'
import styles from './MasterFxSection.module.css'

const IcTrash = iconComponent('trash')
const ADD_OPTIONS = MASTER_FX_TYPES.map((t) => ({ value: t.type, label: t.label, hint: t.hint }))
const clamp01 = (v) => Math.min(1, Math.max(0, v))
// The kit's `unit` knows audio units only; px, degrees and plain numbers are formatted here.
const settingFormat = (s) => (v) => {
  const n = s.step >= 1 ? String(Math.round(v)) : String(+Number(v).toFixed(s.step >= 0.1 ? 1 : 3))
  return s.unit === '°' ? `${n}°` : s.unit ? `${n}${THIN_SPACE}${s.unit}` : n
}
const parseNumber = (text) => {
  const n = parseFloat(String(text))
  return Number.isFinite(n) ? n : null
}

/**
 * The master video channel: effects drawn over the whole picture, after every
 * layer. Each has an Intensity; its keys live in Motion view under "Master
 * video". Every change here is one undo step.
 */
export default function MasterFxSection() {
  const list = useMasterFx()
  const commit = (next) => useMasterFxStore.getState().commit(next)
  const patch = (fx, fields) => useMasterFxStore.getState().patch({ [fx.id]: fields })

  const setIntensity = (fx, percent) => {
    const v = clamp01(percent / 100)
    if (fx.keys.length === 0) return patch(fx, { intensity: v })
    // Keyed: the value goes on a key at the playhead, like a Motion view value edit.
    return patch(fx, { keys: upsertOriginKey(fx.keys, { channel: INTENSITY_CHANNEL, pos: playheadTick(), value: v }, clamp01) })
  }

  return (
    <section className={styles.section} aria-label="Master effects" data-testid="master-fx-section">
      <SectionHeader>Master effects</SectionHeader>
      <div className={styles.body}>
        {list.length === 0 ? (
          <p className={styles.note}>Effects over the whole picture. Key their Intensity in Motion view.</p>
        ) : null}
        {list.map((fx) => {
          const keyed = fx.keys.length > 0
          const label = masterFxLabel(fx)
          return (
            <div key={fx.id} className={styles.fx} data-testid={`master-fx-${fx.id}`}>
              <div className={styles.head}>
                <Checkbox
                  checked={fx.enabled}
                  onChange={(next) => patch(fx, { enabled: next })}
                  hint={`${masterFxType(fx.type)?.hint ?? label}. Untick to bypass it`}
                >
                  {label}
                </Checkbox>
                <IconButton size="sm" label={`Remove ${label}`} onClick={() => commit(list.filter((f) => f.id !== fx.id))}>
                  <IcTrash aria-hidden="true" />
                </IconButton>
              </div>
              <NumberBox
                label={`${label} intensity`} caption="Intensity" className={styles.nb}
                value={Math.round(masterFxIntensityAt(fx, playheadTick()) * 100)}
                min={0} max={100} step={1} defaultValue={100} unit="%"
                onCommit={(v) => setIntensity(fx, v)}
                hint={keyed
                  ? `Keyed (${fx.keys.length} key${fx.keys.length === 1 ? '' : 's'}): a value typed here goes on a key at the playhead. The keys are in Motion view under Master video`
                  : 'How strongly the effect shows. 0 leaves the picture untouched. Key it in Motion view under Master video'}
              />
              {(masterFxType(fx.type)?.settings ?? []).map((s) => (
                <NumberBox
                  key={s.field}
                  label={`${label} ${s.label.toLowerCase()}`} caption={s.label} className={styles.nb}
                  value={fx[s.field]} min={s.min} max={s.max} step={s.step} defaultValue={s.def}
                  format={settingFormat(s)} parse={parseNumber}
                  onCommit={(v) => patch(fx, { [s.field]: v })}
                />
              ))}
            </div>
          )
        })}
        <Select
          size="sm"
          value={null}
          options={ADD_OPTIONS}
          placeholder="Add effect"
          ariaLabel="Add a master effect"
          onChange={(type) => { const fx = newMasterFx(type); if (fx) commit([...list, fx]) }}
          hint="Add an effect over the whole picture, after the ones already here"
        />
      </div>
    </section>
  )
}
