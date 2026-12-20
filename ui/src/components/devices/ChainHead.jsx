import React from 'react'
import { Button } from '../../ui-kit'
import useDeviceUiStore from './deviceUiStore.js'
import styles from './ChainHead.module.css'

/**
 * The start of a device chain: which track it is (its name, vertical, on the track's identity
 * colour edge). The same head and the same identity colour in the Audio and the Video lane:
 * the sound and the picture of one track read as one instrument. Pinned to the left of the
 * Devices scroller, so it stays on screen while the chain scrolls sideways.
 *
 * Props: name, identityColor (CSS colour or undefined for Master).
 */
export default function ChainHead({ name, identityColor }) {
  return (
    <div
      className={styles.head}
      style={identityColor ? { '--chain-id': identityColor } : undefined}
      data-testid="xleth-device-chain-head"
    >
      <span className={styles.name} title={name}>{name}</span>
    </div>
  )
}

/**
 * A lane's rail, beside its Audio / Video tab: whose chain this is (swatch and track name, read
 * left to right), what the lane processes (`scope`, Video only), Fold all, then the order strip
 * (`children`). The Devices panel pins the rail on both axes, so the owner of whatever device is
 * on screen is always printed. Fold state is session-only (deviceUiStore), keyed per device.
 *
 * Props: name, identityColor, scope + scopeHint (optional), foldKeys (deviceUiStore keys of the
 * lane's devices; Fold all shows for two or more).
 */
export function ChainRail({ name, identityColor, scope, scopeHint, foldKeys = [], children }) {
  const allFolded = useDeviceUiStore((s) => foldKeys.length > 0 && foldKeys.every((k) => s.folded[k]))
  const setFoldedMany = useDeviceUiStore((s) => s.setFoldedMany)
  return (
    <div className={styles.rail} data-testid="xleth-chain-rail">
      <span
        className={styles.owner}
        style={identityColor ? { '--chain-id': identityColor } : undefined}
        title={name}
        data-testid="xleth-chain-owner"
      >
        <span className={styles.swatch} aria-hidden="true" />
        <span className={styles.ownerName}>{name}</span>
      </span>
      {scope ? <span className={styles.scope} data-hint={scopeHint} data-testid="xleth-chain-scope">{scope}</span> : null}
      {foldKeys.length > 1 ? (
        <Button
          size="sm"
          variant="ghost"
          hint={allFolded ? 'Open every device in this chain again' : 'Fold every device in this chain to its title strip. Each keeps its on/off switch.'}
          onClick={() => setFoldedMany(foldKeys, !allFolded)}
        >
          {allFolded ? 'Unfold all' : 'Fold all'}
        </Button>
      ) : null}
      {children}
    </div>
  )
}
