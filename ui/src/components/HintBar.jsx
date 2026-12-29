import { useEffect, useRef, useState } from 'react'
import { HINT_REFRESH_EVENT, requestHintRefresh, resolveHint } from '../ui-kit/hint'
import { resolveKeyTargetPanel } from '../windowing/managers/KeyboardManager'
import { selectionSummary } from '../windowing/managers/EditorCommandRegistry'
import { PANEL_CATALOG } from '../windowing/registry/panelCatalog'
import { useToast } from './Toast.jsx'
import styles from './HintBar.module.css'

// Where a key pressed now goes (KeyboardManager's pointer-first rule, made visible) and
// what it would act on: "Keys: Piano Roll · 4 notes selected".
export function keyTargetText() {
  const panel = resolveKeyTargetPanel()
  if (!panel) return ''
  const summary = selectionSummary(panel)
  return `Keys: ${PANEL_CATALOG[panel]?.title ?? panel}${summary ? ` · ${summary}` : ''}`
}

const EMPTY = { text: '', mods: '' }

// Reading hints is part of the kit's hint plumbing (ui-kit/hint.ts): controls
// write data-hint / data-hint-mods, this bar reads them with the same resolver.
export { resolveHint, requestHintRefresh, HINT_REFRESH_EVENT }

/**
 * The 22px bar along the bottom of the window. It never shows a value that is
 * not in a store: engine status (rate, buffer, CPU) appears here only once a
 * store carries it. Today none does, so the bar is hints plus the app version.
 *
 * It reads the hovered element's hint on `pointerover`. A canvas whose hint
 * depends on the row under the pointer (no new pointerover fires inside one
 * element) dispatches window 'xleth-hint-refresh': detail { hint, mods } shows
 * that text until the pointer enters another element; detail null re-reads the
 * hovered element (after the canvas rewrote its own data-hint).
 */
export default function HintBar() {
  const [hint, setHint] = useState(EMPTY)
  const [keys, setKeys] = useState('')
  const hoveredRef = useRef(null)
  const [version, setVersion] = useState('')
  const { showToast } = useToast()

  useEffect(() => {
    // null means unpackaged: package.json's number is only right once build-portable.bat sets it.
    window.xleth?.shell?.getVersion?.()
      .then((v) => setVersion(v ? `v${v}` : 'dev build'))
      .catch(() => {})
  }, [])

  const copyVersion = () => navigator.clipboard.writeText(version).then(
    () => showToast(`Copied ${version}`, 'success'),
    () => showToast('Could not copy the version.', 'error'),
  )

  useEffect(() => {
    const show = (next) => setHint((prev) => (prev.text === next.text && prev.mods === next.mods ? prev : next))
    // Read after the pointer moves into another element or a key has acted (the selection
    // may have changed): cheap reads of refs, never per pointermove.
    const readKeys = () => setKeys(keyTargetText())
    const onOver = (event) => {
      hoveredRef.current = event.target
      show(resolveHint(event.target))
      readKeys()
    }
    const onKeyUp = () => requestAnimationFrame(readKeys)
    const onPointerUp = () => requestAnimationFrame(readKeys)
    // Leaving the window clears the hint rather than leaving a stale one up.
    const onLeave = (event) => {
      if (event.relatedTarget === null) {
        hoveredRef.current = null
        setHint(EMPTY)
      }
    }
    const onRefresh = (event) => {
      const d = event.detail
      if (d && typeof d === 'object' && typeof d.hint === 'string') {
        show({ text: d.hint.trim(), mods: typeof d.mods === 'string' ? d.mods.trim() : '' })
      } else {
        show(hoveredRef.current ? resolveHint(hoveredRef.current) : EMPTY)
      }
    }
    document.addEventListener('pointerover', onOver)
    document.addEventListener('pointerout', onLeave)
    window.addEventListener(HINT_REFRESH_EVENT, onRefresh)
    window.addEventListener('keyup', onKeyUp)
    window.addEventListener('pointerup', onPointerUp)
    return () => {
      document.removeEventListener('pointerover', onOver)
      document.removeEventListener('pointerout', onLeave)
      window.removeEventListener(HINT_REFRESH_EVENT, onRefresh)
      window.removeEventListener('keyup', onKeyUp)
      window.removeEventListener('pointerup', onPointerUp)
    }
  }, [])

  return (
    <footer className={styles.bar} data-testid="hint-bar">
      <span className={styles.hint}>{hint.text}</span>
      {hint.mods ? <span className={styles.mods}>{hint.mods}</span> : null}
      {keys ? <span className={styles.keys} data-testid="hint-bar-keys">{keys}</span> : null}
      {version ? (
        <button
          type="button"
          className={styles.version}
          data-testid="hint-bar-version"
          data-hint="XLETH version: click to copy it for a bug report"
          onClick={copyVersion}
        >
          {version}
        </button>
      ) : null}
    </footer>
  )
}
