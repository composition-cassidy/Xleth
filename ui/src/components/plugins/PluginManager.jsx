import { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import usePluginLibraryStore from '../../stores/pluginLibraryStore.js'
import { usePluginManagerNav } from '../../plugins/pluginManagerNav.js'
import { getPickerPath, openFilePicker } from '../filePicker/filePickerService.js'
import { SettingsSection } from '../settings/settingsKit.jsx'
import { Button, Checkbox, IconButton, Progress, Select } from '../../ui-kit'
import { iconComponent } from '../../ui-kit/icons'
import { formatLabel, vendorLabel } from './pluginBrowserModel.js'
import {
  SCAN_REFUSAL_TEXT,
  baseName,
  canRetry,
  formatChoices,
  groupFailures,
  reasonText,
  scanSummary,
} from './pluginManagerModel.js'
import styles from './PluginManager.module.css'

// Settings > Application > Plugins (P5; replaces the old VST3-only scan panel).
// Six sections: Folders, Scan, Problems, Duplicates, Hidden, Instruments.
// Every list reads pluginLibraryStore; the engine is called only for what the
// user asks (folders, scan, retry, allow again) and for scan progress while
// this page is open.

const LOG = '[PluginUI]'
const IcX = iconComponent('x')
const IcFolderPlus = iconComponent('folder-plus')

// Pre-P1 renderer copy of the VST3 user folders: pushed into the engine once,
// then deleted (moved here from the old scan panel).
const LEGACY_PATHS_KEY = 'xleth.vstSearchPaths'

async function migrateLegacyPaths(audio, all) {
  let legacy = null
  try { legacy = localStorage.getItem(LEGACY_PATHS_KEY) } catch { legacy = null }
  if (legacy === null || !all?.VST3) return all
  let list = []
  try { list = JSON.parse(legacy) } catch { list = [] }
  const vst3 = all.VST3
  const merged = [...vst3.user]
  for (const p of Array.isArray(list) ? list : []) {
    if (typeof p === 'string' && p && !merged.includes(p)) merged.push(p)
  }
  const res = merged.length === vst3.user.length
    ? { ok: true }
    : await audio.setPluginSearchPaths('VST3', merged, vst3.useDefaults)
  if (!res?.ok) {
    console.error(`${LOG} search-path migration failed`, res?.error)
    return all
  }
  try { localStorage.removeItem(LEGACY_PATHS_KEY) } catch { /* private mode */ }
  return { ...all, VST3: { ...vst3, user: merged } }
}

// Polls audio_getScanProgress while this page is open: 300 ms during a scan,
// 2 s idle. The store's watchScan reloads the library when a scan ends.
function useScanProgress() {
  const [p, setP] = useState(null)
  const was = useRef(false)
  useEffect(() => {
    let timer = 0
    let alive = true
    const poll = async () => {
      try {
        const next = await window.xleth?.audio?.getScanProgress?.()
        if (!alive) return
        if (next) {
          setP(next)
          if (was.current && !next.scanning) {
            console.info(`${LOG} scan finished: ${scanSummary(next)}${next.cancelled ? ' (cancelled)' : ''}`)
          }
          if (next.scanning) void usePluginLibraryStore.getState().watchScan()
          was.current = !!next.scanning
        }
      } catch (e) {
        console.warn(`${LOG} getScanProgress failed`, e)
      }
      if (alive) timer = setTimeout(poll, was.current ? 300 : 2000)
    }
    timer = setTimeout(poll, 0)
    return () => { alive = false; clearTimeout(timer) }
  }, [])
  // A scan this page started shows as running before the first poll answers.
  const markStarted = useCallback(() => {
    was.current = true
    void usePluginLibraryStore.getState().watchScan()
    setP((cur) => ({ ...(cur ?? {}), scanning: true, done: 0, total: 0, current: '' }))
  }, [])
  return [p, markStarted]
}

export default function PluginManager() {
  const status = usePluginLibraryStore((s) => s.status)
  const failures = usePluginLibraryStore((s) => s.failures)
  const quarantined = usePluginLibraryStore((s) => s.quarantined)
  // Instruments cannot be hosted yet, so which of their formats is "active" changes nothing.
  const allDuplicates = usePluginLibraryStore((s) => s.duplicates)
  const duplicates = useMemo(() => allDuplicates.filter((f) => !f.isInstrument), [allDuplicates])
  const hiddenFamilies = usePluginLibraryStore((s) => s.hiddenFamilies)
  const instruments = usePluginLibraryStore((s) => s.instruments)
  const entryCount = usePluginLibraryStore((s) => s.entries.length)
  const fxCount = usePluginLibraryStore((s) => s.families.filter((f) => !f.isStock).length)

  const [scan, markScanStarted] = useScanProgress()
  const scanning = !!scan?.scanning
  const [scanError, setScanError] = useState(null)
  const [paths, setPaths] = useState(null) // { [format]: { defaults, user, useDefaults } }
  const [pathError, setPathError] = useState(null)
  const [busyRetry, setBusyRetry] = useState(false)

  const sectionRefs = useRef({})
  const request = usePluginManagerNav((s) => s.request)

  useEffect(() => {
    void usePluginLibraryStore.getState().load()
  }, [])

  // "Manage plugins…" can ask for one section (the browser's failure count asks for Problems).
  // The request is consumed here, so a later visit to this page does not jump again.
  useEffect(() => {
    if (!request) return
    const el = request.section ? sectionRefs.current[request.section] : null
    if (el) el.scrollIntoView({ block: 'start' })
    usePluginManagerNav.setState({ request: null })
  }, [request])

  const loadPaths = useCallback(async () => {
    const audio = window.xleth?.audio
    if (typeof audio?.getPluginSearchPaths !== 'function') return
    try {
      const all = await migrateLegacyPaths(audio, await audio.getPluginSearchPaths())
      setPaths(all ?? {})
    } catch (e) {
      console.error(`${LOG} getPluginSearchPaths failed`, e)
    }
  }, [])
  useEffect(() => { void loadPaths() }, [loadPaths])

  const savePaths = async (format, user, useDefaults) => {
    setPathError(null)
    const res = await window.xleth?.audio?.setPluginSearchPaths?.(format, user, useDefaults)
    if (res?.ok) {
      console.info(`${LOG} ${format} folders: ${user.length} user, defaults ${useDefaults ? 'on' : 'off'}`)
      setPaths((cur) => ({ ...cur, [format]: { ...cur[format], user, useDefaults } }))
    } else {
      console.warn(`${LOG} setPluginSearchPaths(${format}) refused: ${res?.error}`)
      setPathError({ format, error: res?.error ?? 'write-failed' })
    }
  }

  const addFolder = async (format) => {
    const picked = await openFilePicker({
      mode: 'openDirectory',
      title: `Add ${formatLabel(format)} folder`,
      subtitle: `Choose a folder to scan for ${formatLabel(format)} plugins.`,
      actionLabel: 'Add folder',
      // The native folder dialog, where the app's own picker is unavailable.
      legacyPicker: () => window.xleth?.audio?.addVstSearchPath?.(),
    })
    const dir = getPickerPath(picked)
    const cur = paths?.[format]
    if (!dir || !cur || cur.user.includes(dir)) return
    await savePaths(format, [...cur.user, dir], cur.useDefaults)
  }

  const startScan = async (mode) => {
    setScanError(null)
    const res = await window.xleth?.audio?.scanPlugins?.({ mode })
    if (res?.ok) {
      console.info(`${LOG} scan started (${mode})`)
      markScanStarted()
    } else {
      console.warn(`${LOG} scan refused: ${res?.error}`)
      setScanError(res?.error ?? 'bad-mode')
    }
  }

  const cancelScan = async () => {
    const res = await window.xleth?.audio?.cancelPluginScan?.()
    console.info(`${LOG} cancel scan: ${res?.wasScanning ? 'was scanning' : 'nothing to cancel'}`)
  }

  const retry = async (list) => {
    setScanError(null)
    setBusyRetry(true)
    try {
      const res = await window.xleth?.audio?.retryFailedPlugins?.(list)
      if (res?.ok) {
        console.info(`${LOG} retry ${Array.isArray(list) ? list.length : list}: removed ${res.removed}`)
        markScanStarted()
      } else {
        console.warn(`${LOG} retry refused: ${res?.error}`)
        setScanError(res?.error ?? 'bad-args')
      }
    } finally {
      setBusyRetry(false)
    }
  }

  const allowAgain = async (q) => {
    const res = await window.xleth?.audio?.unquarantinePlugin?.(q.format, q.uniqueId, q.deprecatedUid)
    console.info(`${LOG} allow again ${q.name}: ${JSON.stringify(res)}`)
    await usePluginLibraryStore.getState().load()
  }

  const { cantLoad, misbehaved } = useMemo(() => groupFailures(failures), [failures])
  const formats = paths ? Object.keys(paths).sort((a, b) => (a === 'VST3' ? -1 : b === 'VST3' ? 1 : a.localeCompare(b))) : []
  const sectionRef = (id) => (el) => { sectionRefs.current[id] = el }
  const progressValue = scan?.total > 0 ? (scan.done ?? scan.scanned ?? 0) / scan.total : null

  return (
    <div className={styles.root} data-testid="plugin-manager">
      <div ref={sectionRef('folders')}>
        <SettingsSection title="Folders" wide>
          <p className={styles.muted}>XLETH loads 64-bit VST3, VST2 and CLAP plugins. 32-bit plugins are not supported.</p>
          {paths === null ? <p className={styles.muted}>Reading folders…</p> : null}
          {formats.map((format) => {
            const p = paths[format]
            return (
              <div key={format} className={styles.format}>
                <div className={styles.formatHead}>
                  <span className={styles.formatName}>{formatLabel(format)}</span>
                  <Checkbox
                    checked={p.useDefaults !== false}
                    disabled={scanning}
                    onChange={(on) => savePaths(format, p.user, on)}
                  >
                    Use default folders
                  </Checkbox>
                </div>
                <ul className={styles.pathList} aria-label={`${formatLabel(format)} default folders`}>
                  {p.defaults.map((d) => (
                    <li key={d} className={styles.pathRow} data-off={p.useDefaults === false || undefined}>
                      <span className={styles.pathText} title={d}>{d}</span>
                      <span className={styles.tag}>default</span>
                    </li>
                  ))}
                </ul>
                <ul className={styles.pathList} aria-label={`${formatLabel(format)} added folders`}>
                  {p.user.map((d) => (
                    <li key={d} className={styles.pathRow}>
                      <span className={styles.pathText} title={d}>{d}</span>
                      <IconButton
                        size="sm"
                        variant="ghost"
                        label={`Remove ${d}`}
                        disabled={scanning}
                        onClick={() => savePaths(format, p.user.filter((x) => x !== d), p.useDefaults)}
                      >
                        <IcX />
                      </IconButton>
                    </li>
                  ))}
                </ul>
                <Button size="sm" glyph={<IcFolderPlus />} disabled={scanning} onClick={() => addFolder(format)}>
                  Add {formatLabel(format)} folder…
                </Button>
                {pathError?.format === format ? (
                  <p className={styles.refusal} role="alert">{SCAN_REFUSAL_TEXT[pathError.error] ?? pathError.error}</p>
                ) : null}
              </div>
            )
          })}
          {scanning ? <p className={styles.muted}>Folders are locked while a scan runs.</p> : null}
        </SettingsSection>
      </div>

      <div ref={sectionRef('scan')}>
        <SettingsSection title="Scan" wide>
          <div className={styles.actions}>
            <Button variant="primary" disabled={scanning} onClick={() => startScan('incremental')}>Scan for changes</Button>
            <Button disabled={scanning} onClick={() => startScan('full')}>Full rescan</Button>
            {scanning ? <Button onClick={cancelScan}>Cancel</Button> : null}
            <span className={styles.summary}>
              {status === 'ready' ? `${fxCount} effect ${fxCount === 1 ? 'family' : 'families'} from ${entryCount} scanned ${entryCount === 1 ? 'plugin' : 'plugins'}` : null}
            </span>
          </div>
          {scanning ? (
            <div className={styles.progress}>
              <Progress
                label="Plugin scan"
                value={progressValue}
                text={scan?.total > 0 ? `${scan.done ?? scan.scanned ?? 0} / ${scan.total}` : 'Starting…'}
              />
              <div className={styles.current} title={scan?.current || ''}>
                {scan?.current ? baseName(scan.current) : ' '}
              </div>
              <div className={styles.muted}>{scanSummary(scan)}</div>
            </div>
          ) : scan?.mode ? (
            <p className={styles.muted}>
              Last scan ({scan.mode}{scan.cancelled ? ', cancelled' : ''}): {scanSummary(scan) || 'nothing to do'}.
            </p>
          ) : null}
          {scanError ? <p className={styles.refusal} role="alert">{SCAN_REFUSAL_TEXT[scanError] ?? scanError}</p> : null}
        </SettingsSection>
      </div>

      <div ref={sectionRef('problems')}>
        <SettingsSection title={`Problems${failures.length + quarantined.length ? ` (${failures.length + quarantined.length})` : ''}`} wide>
          {failures.length + quarantined.length === 0 ? <p className={styles.muted}>No plugin failed to scan or load.</p> : null}

          {misbehaved.length > 0 ? (
            <div className={styles.group}>
              <div className={styles.groupHead}>
                <span className={styles.groupTitle}>Misbehaved</span>
                <span className={styles.muted}>Loaded, then failed while being scanned. Often fixed by an update or a retry.</span>
                <Button size="sm" disabled={scanning || busyRetry} onClick={() => retry(misbehaved.map((f) => f.path))}>Retry all</Button>
              </div>
              <ul className={styles.items}>
                {misbehaved.map((f) => (
                  <FailureRow key={`${f.format}:${f.path}`} f={f} scanning={scanning || busyRetry} onRetry={() => retry([f.path])} />
                ))}
              </ul>
            </div>
          ) : null}

          {cantLoad.length > 0 ? (
            <div className={styles.group}>
              <div className={styles.groupHead}>
                <span className={styles.groupTitle}>Can’t load</span>
                <span className={styles.muted}>The file itself rules it out; retrying will not help.</span>
              </div>
              <ul className={styles.items}>
                {cantLoad.map((f) => (
                  <FailureRow key={`${f.format}:${f.path}`} f={f} scanning={scanning || busyRetry} onRetry={canRetry(f.reason) ? () => retry([f.path]) : null} />
                ))}
              </ul>
            </div>
          ) : null}

          {quarantined.length > 0 ? (
            <div className={styles.group}>
              <div className={styles.groupHead}>
                <span className={styles.groupTitle}>Quarantined</span>
                <span className={styles.muted}>Stopped XLETH’s engine while loading. Projects keep it as a placeholder until you allow it again.</span>
              </div>
              <ul className={styles.items}>
                {quarantined.map((q) => (
                  <li key={`${q.format}:${q.uniqueId}:${q.deprecatedUid}`} className={styles.item}>
                    <div className={styles.itemMain}>
                      <span className={styles.itemName}>{q.name}</span>
                      <span className={styles.chip}>{formatLabel(q.format)}</span>
                      <span className={styles.muted}>{q.vendor}</span>
                    </div>
                    <div className={styles.itemWhy}>
                      Crashed during {q.phase || 'load'} ({q.context || 'insert'}){q.crashes > 1 ? `, ${q.crashes} times` : ''}.
                    </div>
                    <div className={styles.itemAct}>
                      <Button size="sm" onClick={() => allowAgain(q)}>Allow again</Button>
                    </div>
                  </li>
                ))}
              </ul>
            </div>
          ) : null}
        </SettingsSection>
      </div>

      <div ref={sectionRef('duplicates')}>
        <SettingsSection title="Duplicates" wide>
          {duplicates.length === 0 ? <p className={styles.muted}>No plugin is installed in more than one format.</p> : (
            <ul className={styles.items}>
              {duplicates.map((f) => {
                const choices = formatChoices(f)
                return (
                  <li key={f.familyKey} className={styles.item}>
                    <div className={styles.itemMain}>
                      <span className={styles.itemName}>{f.displayName}</span>
                      <span className={styles.muted}>{vendorLabel(f)}</span>
                      <span className={styles.muted}>{f.variants.map((v) => formatLabel(v.format)).join(' + ')}</span>
                    </div>
                    <div className={styles.itemAct}>
                      <Select
                        size="sm"
                        width={96}
                        ariaLabel={`Format used for ${f.displayName}`}
                        value={f.active?.format ?? choices[0]?.value}
                        options={choices}
                        disabled={choices.length < 2}
                        onChange={(format) => {
                          console.info(`${LOG} use ${format} for ${f.familyKey}`)
                          void usePluginLibraryStore.getState().setPreferredFormat(f.familyKey, format)
                        }}
                      />
                    </div>
                  </li>
                )
              })}
            </ul>
          )}
        </SettingsSection>
      </div>

      <div ref={sectionRef('hidden')}>
        <SettingsSection title="Hidden" wide>
          {hiddenFamilies.length === 0 ? <p className={styles.muted}>Nothing is hidden. Right-click a plugin in the browser → Hide.</p> : (
            <ul className={styles.items}>
              {hiddenFamilies.map((f) => (
                <li key={f.familyKey} className={styles.item}>
                  <div className={styles.itemMain}>
                    <span className={styles.itemName}>{f.displayName}</span>
                    <span className={styles.muted}>{vendorLabel(f)}</span>
                  </div>
                  <div className={styles.itemAct}>
                    <Button
                      size="sm"
                      onClick={() => {
                        console.info(`${LOG} unhide ${f.familyKey}`)
                        void usePluginLibraryStore.getState().setHidden(f.familyKey, false)
                      }}
                    >
                      Unhide
                    </Button>
                  </div>
                </li>
              ))}
            </ul>
          )}
        </SettingsSection>
      </div>

      <div ref={sectionRef('instruments')}>
        <SettingsSection title="Instruments" wide>
          <p className={styles.muted}>
            <span className={styles.count}>{instruments.length}</span>
            {' '}scanned {instruments.length === 1 ? 'instrument' : 'instruments'}. Instrument hosting isn’t supported yet — these are hidden from effect lists.
          </p>
        </SettingsSection>
      </div>
    </div>
  )
}

function FailureRow({ f, scanning, onRetry }) {
  return (
    <li className={styles.item}>
      <div className={styles.itemMain}>
        <span className={styles.itemName} title={f.path}>{baseName(f.path)}</span>
        <span className={styles.chip}>{formatLabel(f.format)}</span>
        <span className={styles.path} title={f.path}>{f.path}</span>
      </div>
      <div className={styles.itemWhy}>{reasonText(f.reason, f.format)}</div>
      <div className={styles.itemAct}>
        {onRetry ? <Button size="sm" disabled={scanning} onClick={onRetry}>Retry</Button> : null}
      </div>
    </li>
  )
}
