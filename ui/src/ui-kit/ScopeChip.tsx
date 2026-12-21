import type { ReactNode } from 'react';
import { hintAttrs } from './hint';
import styles from './ScopeChip.module.css';

export interface ScopeChipProps {
  /** What an edit in this section reaches: "All notes", "4 notes", "Clip", "Track". */
  children: ReactNode;
  /** 'picked' = only the current selection (selection tint); 'all' = everything it covers. */
  tone?: 'all' | 'picked';
  hint?: string;
}

/**
 * The scope of an editing section, in its header: who an edit here changes. Two sections that
 * look alike but reach different things (a source's PanCrop and its picked notes') carry
 * different words and tints, so they cannot be mistaken for each other.
 */
export function ScopeChip({ children, tone = 'all', hint }: ScopeChipProps) {
  return (
    <span className={styles.chip} data-tone={tone} {...hintAttrs({ hint })}>
      {children}
    </span>
  );
}

export default ScopeChip;
