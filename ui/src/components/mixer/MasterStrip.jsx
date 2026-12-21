import { useCallback, useEffect, useRef, useState } from 'react'
import { Fader, Meter, NumberBox, dbTaperScale, formatValue } from '../../ui-kit'
import useMixerStore from '../../stores/mixerStore.js'
import useEffectChainStore from '../../stores/effectChainStore.js'
import useFxChainDragStore from '../../stores/fxChainDragStore.js'
import RouteArrow from './RouteArrow.jsx'
import { METER_FLOOR_DB, masterPeakHold, resetMasterPeakHold, subscribeMasterPeakHold } from './mixerMeterBus.js'
import { GAIN_FORMAT, dbToGain, gainToDb } from './mixerMath.js'
import { StripName, useFxDropState, useMeterSubscribe } from './MixerStrip.jsx'
import styles from './MixerStrip.module.css'

const MASTER_FX_KEY = 'master'
const NO_PEAK = '—'

/** "−3.2 dB", or a dash while nothing has been measured. */
export function peakText(db) {
  return Number.isFinite(db) && db > METER_FLOOR_DB ? formatValue(db, 'dB', GAIN_FORMAT) : NO_PEAK
}

/**
 * The highest master level since the last reset, as a number: a hold, not the live level
 * (the meter beside it is live). The hold itself lives in mixerMeterBus, fed by the mixer's
 * one peak poll: no timer here, and "—" until a level has actually arrived. Click or Enter
 * resets it, and so does the loudness dock's reset.
 */
function MasterPeak() {
  const valueRef = useRef(null)

  const paint = useCallback((db) => {
    const el = valueRef.current
    if (!el) return
    const over = db >= 0
    const text = peakText(db)
    if (el.textContent !== text) el.textContent = text
    el.parentElement?.setAttribute('aria-label', `Master max peak since reset: ${text === NO_PEAK ? 'nothing measured' : text}${over ? ', over' : ''}. Activate to reset`)
    if (over) el.parentElement?.setAttribute('data-over', 'true')
    else el.parentElement?.removeAttribute('data-over')
  }, [])

  useEffect(() => {
    paint(masterPeakHold())
    return subscribeMasterPeakHold(paint)
  }, [paint])

  const reset = useCallback((e) => {
    e.stopPropagation()
    resetMasterPeakHold()
  }, [])

  return (
    <button
      type="button"
      className={styles.peak}
      aria-label="Master max peak since reset: nothing measured. Activate to reset"
      data-hint="Highest master output level since the last reset, held until you reset. Measured before the output's 0 dBFS safety clip: above 0 dB the output is clipping, it says Over, and the number is how far over."
      data-hint-mods="Click: reset the max peak and the clip light"
      data-testid="master-peak"
      onClick={reset}
    >
      <span className={styles.peakLabel}>Max peak</span>
      <span ref={valueRef} className={styles.peakValue}>{NO_PEAK}</span>
      <span className={styles.peakOver}>Over</span>
    </button>
  )
}

export default function MasterStrip({ stripW = 72 }) {
  const masterVolume = useMixerStore(s => s.master.volume)
  const setMasterVolume = useMixerStore(s => s.setMasterVolume)
  const selected = useMixerStore(s => s.selectedChainKey === MASTER_FX_KEY)
  const setSelectedChainKey = useMixerStore(s => s.setSelectedChainKey)
  const fetchChain = useEffectChainStore(s => s.fetchChain)
  const openFxChainMenu = useFxChainDragStore(s => s.openMenu)
  const fxDrop = useFxDropState(MASTER_FX_KEY)
  const subscribe = useMeterSubscribe(MASTER_FX_KEY)
  const masterW = stripW

  // Fill the chain cache for this strip (see MixerStrip).
  useEffect(() => {
    fetchChain(MASTER_FX_KEY)
  }, [fetchChain])

  // Live drag frames stay local (never cross the bridge); the store, and the IPC
  // call inside setMasterVolume, is only touched once, on commit.
  const [liveDb, setLiveDb] = useState(null)
  const handleLive = useCallback((db) => setLiveDb(db), [])
  const handleCommit = useCallback((db) => {
    setLiveDb(null)
    setMasterVolume(dbToGain(db))
  }, [setMasterVolume])
  const db = liveDb != null ? liveDb : gainToDb(masterVolume)

  // One clear for the whole strip: resetting the max peak remounts the meter, which drops
  // its clip light, and clearing the clip light resets the max peak.
  const [meterEpoch, setMeterEpoch] = useState(0)
  useEffect(() => subscribeMasterPeakHold((hold) => {
    if (hold <= METER_FLOOR_DB) setMeterEpoch(n => n + 1)
  }), [])
  const handleClipChange = useCallback((clipped) => {
    if (!clipped) resetMasterPeakHold()
  }, [])

  const handleSelect = useCallback(() => setSelectedChainKey(MASTER_FX_KEY), [setSelectedChainKey])
  const handleContextMenu = useCallback((e) => {
    e.preventDefault()
    e.stopPropagation()
    openFxChainMenu(MASTER_FX_KEY, e.clientX, e.clientY)
  }, [openFxChainMenu])

  return (
    <div
      className={`${styles.strip} ${styles.master}`}
      style={{ '--strip-w': `${masterW}px` }}
      data-selected={selected}
      data-fx-drop={fxDrop}
      data-fx-key={MASTER_FX_KEY}
      data-testid="master-strip"
      role="group"
      aria-label="Master"
      aria-selected={selected}
      onClick={handleSelect}
      onContextMenu={handleContextMenu}
    >
      <div className={styles.head}>
        <span className={styles.numRow} aria-hidden="true">
          <span className={styles.num}>M</span>
        </span>
      </div>

      <StripName name="Master" />

      {/* Where a track has M / S / V and pan + width. The master has neither; the same two
          rows hold its peak readout, so its fader and meter line up with every strip's. */}
      <MasterPeak />

      <div className={styles.field}>
        <NumberBox
          className={styles.readout} label="Master volume" hideLabel fill={false} width={masterW - 7} scale={dbTaperScale} unit="dB"
          formatOptions={GAIN_FORMAT} defaultValue={0}
          value={db} onChange={handleLive} onCommit={handleCommit} hint="Master volume"
        />
      </div>

      <div className={styles.faderRow}>
        <Fader
          label="Master volume" scale={dbTaperScale} unit="dB" formatOptions={GAIN_FORMAT} defaultValue={0} width={28}
          value={db} onChange={handleLive} onCommit={handleCommit} hint="Master volume"
        />
        {/* The same tick set, at the same y, as every strip: same rows, same scale. Numerals
            are printed here too (the gutter is at the far left of a long mixer). */}
        <Meter
          key={meterEpoch} label="Master" channels={2} tone="audio" clipLatch="latched" subscribe={subscribe}
          onClipChange={handleClipChange} hint="Master level now, in dB. The max peak above holds the highest it has been."
        />
      </div>
      <div className={styles.cableSpace} aria-hidden="true" />
      <RouteArrow targetTrackId={-1} targetName="Master" />
    </div>
  )
}
