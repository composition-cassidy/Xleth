import { SectionHeader } from '../../ui-kit'
import { useFold } from './TrackSection.jsx'
import styles from './Inspector.module.css'

/**
 * A dense Inspector section (clip, pattern source) whose header folds it. The fold is
 * remembered with the track sections' (one set, `id` is the key), so folding Color or
 * PanCrop once keeps it folded while stepping through clips and tracks.
 */
export default function InspectorSection({ id, title, label, actions, hint, testId, children, ...rest }) {
  const [folded, toggle] = useFold(id)
  return (
    <section {...rest} className={styles.section} aria-label={label ?? title} data-testid={testId}>
      <SectionHeader actions={actions} hint={hint} open={!folded} onToggle={toggle}>{title}</SectionHeader>
      {folded ? null : children}
    </section>
  )
}
