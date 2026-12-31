import { useState, useEffect, useRef, useCallback, memo } from 'react'
import { subscribe, sendTransport, getTransportState } from '../transportStore.js'
import { playheadClock } from '../services/PlayheadClock.js'
import { seekTo } from '../services/seekTo.js'
import { beatsToTicksExact } from '../constants/timeline.js'
import useMixerStore from '../stores/mixerStore.js'
import useAutoScrollStore from '../stores/autoScrollStore.js'
import useMetronomeStore from '../stores/metronomeStore.js'
import { isSamplePickerKeyTarget } from '../stores/samplePickerGate.js'
import { isTextEntryElement } from '../windowing/managers/KeyboardManager.ts'
import { IconButton, MotionDiv, NumberBox, THIN_SPACE, logScale, useAfterMount } from '../ui-kit'
import styles from './TransportBar.module.css'
import MasterClipChip from './MasterClipChip.jsx'
import { iconComponent } from '../ui-kit/icons'

const IcCrosshair = iconComponent('crosshair')
const IcLockSimpleFill = iconComponent('lock-simple', 'fill')
const IcLockSimpleOpenReg = iconComponent('lock-simple-open', 'regular')
const IcMetronome = iconComponent('metronome')
const IcPauseFill = iconComponent('pause', 'fill')
const IcPlay = iconComponent('play')
const IcSkipBack = iconComponent('skip-back')
const IcSkipForward = iconComponent('skip-forward')
const IcStop = iconComponent('stop')

const BPM_SCALE = logScale(20, 999)
const BPM_DEFAULT = 140
const roundBpm = (v) => Math.round(v * 10) / 10
const formatBpm = (v) => `${Number.isInteger(roundBpm(v)) ? roundBpm(v) : roundBpm(v).toFixed(1)}${THIN_SPACE}BPM`
const parseBpm = (text) => {
  const n = parseFloat(String(text).replace(/bpm/i, ''))
  return Number.isFinite(n) ? n : null
}

export function formatTime(ms) {
  const totalMs = Math.max(0, ms)
  const minutes = Math.floor(totalMs / 60000)
  const seconds = Math.floor((totalMs % 60000) / 1000)
  const millis  = Math.floor(totalMs % 1000)
  return `${String(minutes).padStart(2, '0')}:${String(seconds).padStart(2, '0')}.${String(millis).padStart(3, '0')}`
}

/** BAR.BEAT, both 1-based, from a position in beats (4/4, as before). */
export function formatBarBeat(positionBeats) {
  const beats = Math.max(0, Number.isFinite(positionBeats) ? positionBeats : 0)
  const bar = Math.floor(beats / 4) + 1
  const beat = Math.floor(beats % 4) + 1
  return `${bar}.${beat}`
}

// Isolated position readouts: subscribe to 10fps updates without re-rendering
// the rest of the transport (play buttons, BPM editor, etc.).
const PositionDisplay = memo(function PositionDisplay() {
  const [pos, setPos] = useState({ ms: 0, beats: 0 })

  useEffect(() => {
    return playheadClock.onDisplayUpdate((posMs, bpm, positionBeats) => {
      const beats = Number.isFinite(positionBeats) ? positionBeats : posMs * bpm / 60000
      setPos({ ms: posMs, beats })
    })
  }, [])

  const time = formatTime(pos.ms)
  const barBeat = formatBarBeat(pos.beats)
  return (
    <>
      <output
        className={styles.readout}
        aria-label={`Time ${time}`}
        data-hint="Song position: minutes, seconds, milliseconds"
      >
        {time}
      </output>
      <output
        className={styles.readout}
        aria-label={`Bar ${barBeat.split('.')[0]}, beat ${barBeat.split('.')[1]}`}
        data-hint="Song position: bar and beat"
      >
        {barBeat}
      </output>
    </>
  )
})

/**
 * Transport: rewind, stop, play/pause, forward, timecode, BAR.BEAT, BPM with
 * tempo lock, auto-scroll. Rendered as the centred cluster of the top bar.
 * Owns the global transport keys (Space, Home, M), unchanged.
 */
export default function TransportBar() {
  const [isPlaying, setIsPlaying] = useState(false)
  const [bpm, setBpm] = useState(140)
  const autoScrollEnabled = useAutoScrollStore(s => s.enabled)
  const toggleAutoScroll = useAutoScrollStore(s => s.toggle)
  const metronomeOn = useMetronomeStore(s => s.enabled)
  const toggleMetronome = useMetronomeStore(s => s.toggle)

  // Push the saved click-track preference to the engine once on mount.
  useEffect(() => { useMetronomeStore.getState().hydrate() }, [])

  const [tempoLocked, setTempoLocked] = useState(true)
  const [spacebarMode, setSpacebarMode] = useState('play-pause')
  const playStartBeatsRef = useRef(0)

  // Tempo lock is saved in the project: read it on mount and for every project opened
  useEffect(() => {
    const read = () => { window.xleth?.timeline?.getTempoLocked?.().then(v => setTempoLocked(v)).catch(() => {}) }
    read()
    return window.xleth?.onProjectLoaded?.(read)
  }, [])

  // Load spacebar mode from settings and listen for live changes from SettingsPanel
  useEffect(() => {
    window.xleth?.settings?.get?.('spacebarMode')?.then(v => {
      setSpacebarMode(v === 'play-stop' ? 'play-stop' : 'play-pause')
    })

    const onModeChange = (e) => setSpacebarMode(e.detail.mode)
    window.addEventListener('xleth:spacebarMode-changed', onModeChange)
    return () => window.removeEventListener('xleth:spacebarMode-changed', onModeChange)
  }, [])

  // Transport store for control state (isPlaying, bpm — immediate response)
  useEffect(() => subscribe((s) => {
    setIsPlaying(prev => prev !== s.isPlaying ? s.isPlaying : prev)
    setBpm(prev => prev !== s.bpm ? s.bpm : prev)
  }), [])

  // Global keyboard shortcuts
  useEffect(() => {
    const onKey = (e) => {
      // Typing owns every key (the tempo editor included). A checkbox or slider is not
      // typing: clicking one must not switch the transport keys off. Reached with Tab, a
      // checkbox still toggles on Space.
      const el = e.target
      if (isTextEntryElement(el)) return
      if (e.code === 'Space' && el.tagName === 'INPUT' && el.matches(':focus-visible')) return
      // The Sample Picker sheet owns the spacebar (and other transport keys) while
      // focus is inside it. Out in the arrangement the transport keeps its keys.
      if (isSamplePickerKeyTarget(e)) return

      if (e.code === 'Space') {
        e.preventDefault()
        const playing = getTransportState()?.isPlaying ?? false
        if (e.repeat) return   // a held key is one press, not a flutter of play and stop
        if (spacebarMode === 'play-stop') {
          if (playing) {
            sendTransport('stop')
            seekTo(beatsToTicksExact(playStartBeatsRef.current))
          } else {
            playStartBeatsRef.current = playheadClock.positionBeats
            sendTransport('play')
          }
        } else {
          sendTransport(playing ? 'pause' : 'play')
        }
      } else if (e.code === 'Home') {
        e.preventDefault()
        sendTransport('stop')
        console.log('[UI] Transport: rewind (Home)')
      } else if (e.code === 'KeyM' && !e.ctrlKey && !e.altKey && !e.metaKey && !e.shiftKey) {
        // Bare M only: Ctrl+M, Alt+M, Shift+M… belong to whatever panel has focus.
        e.preventDefault()
        useMixerStore.getState().toggleMixer()
      }
    }
    window.addEventListener('keydown', onKey)
    return () => window.removeEventListener('keydown', onKey)
  }, [spacebarMode])

  // Tempo: dragging and typing are the kit NumberBox's job; only the commit
  // (the undo boundary) reaches the engine, exactly as the old editor did.
  const commitBpm = useCallback((val) => {
    if (!(val >= 20 && val <= 999)) return
    console.log(`[UI] BPM → ${val}`)
    // Use the timeline-aware setBPM if available, else fallback
    if (window.xleth?.timeline?.setBPM) {
      window.xleth.timeline.setBPM(val)
    } else {
      // Legacy direct transport setter (Phase 0 compat)
      window.xleth?.play && fetch('') // no-op placeholder
    }
  }, [])

  const playLabel = isPlaying ? 'Pause' : 'Play'
  const afterMount = useAfterMount()
  const tempoLockLabel = tempoLocked
    ? 'Tempo lock on: clips keep their speed when the BPM changes'
    : 'Tempo lock off: clips keep a fixed stretch ratio'
  const autoScrollLabel = autoScrollEnabled
    ? 'Auto scroll on: the timeline follows the playhead during playback'
    : 'Auto scroll off: the timeline stays put during playback'

  return (
    <div className={styles.cluster} role="group" aria-label="Transport" data-testid="transport-cluster">
      <div className={styles.group}>
        <IconButton
          label="Rewind"
          onClick={() => sendTransport('stop')}
          hint="Rewind to the start"
          hintMods="Home"
        >
          <IcSkipBack aria-hidden="true" />
        </IconButton>
        <IconButton
          label="Stop"
          onClick={() => sendTransport('stop')}
          hint="Stop and go back to the start"
        >
          <IcStop aria-hidden="true" />
        </IconButton>
        <IconButton
          className={styles.play}
          label={playLabel}
          data-playing={isPlaying ? 'true' : 'false'}
          data-mo-live=""
          onClick={() => sendTransport(getTransportState()?.isPlaying ? 'pause' : 'play')}
          hint={playLabel}
          hintMods={spacebarMode === 'play-stop' ? 'Space: play / stop and return' : 'Space: play / pause'}
        >
          {/* key: the glyph is a new element each time it swaps, so the `glyph` recipe replays
              (state channel: lively only). It is a picture of the transport state, not of time. */}
          <MotionDiv as="span" key={isPlaying ? 'pause' : 'play'} recipe="glyph" enter={afterMount} className={styles.playGlyph}>
            {isPlaying ? <IcPauseFill aria-hidden="true" /> : <IcPlay aria-hidden="true" />}
          </MotionDiv>
        </IconButton>
        {/* Forward has never been wired to the engine. It stays visible so the
            transport reads as a set, but it is disabled rather than a button
            that silently does nothing. */}
        <IconButton
          label="Forward (not available yet)"
          disabled
          hint="Forward: not available yet"
        >
          <IcSkipForward aria-hidden="true" />
        </IconButton>
      </div>

      <span className={styles.sep} aria-hidden="true" />
      <PositionDisplay />
      <span className={styles.sep} aria-hidden="true" />

      <div className={styles.group}>
        <NumberBox
          label="Tempo"
          hideLabel
          size="md"
          width={88}
          value={bpm}
          scale={BPM_SCALE}
          step={1}
          pxPerRange={1000}
          quantize={roundBpm}
          defaultValue={BPM_DEFAULT}
          format={formatBpm}
          parse={parseBpm}
          onCommit={commitBpm}
          hint="Tempo in BPM"
          hintMods="Drag or wheel: change · Shift: fine · Double-click: type · Ctrl+click: 140"
        />
        <IconButton
          label="Tempo lock"
          pressed={tempoLocked}
          tone="quiet"
          onClick={() => {
            const next = !tempoLocked
            setTempoLocked(next)
            window.xleth?.timeline?.setTempoLocked?.(next)
          }}
          hint={tempoLockLabel}
        >
          {tempoLocked ? <IcLockSimpleFill aria-hidden="true" /> : <IcLockSimpleOpenReg aria-hidden="true" />}
        </IconButton>
      </div>

      <span className={styles.sep} aria-hidden="true" />

      <IconButton
        label="Metronome"
        pressed={metronomeOn}
        onClick={toggleMetronome}
        hint={metronomeOn
          ? 'Metronome on: a click on every beat, the first beat of each bar pitched up 3 semitones'
          : 'Metronome off'}
        hintMods="Plays during playback only"
      >
        <IcMetronome aria-hidden="true" />
      </IconButton>

      <IconButton
        label="Auto scroll"
        pressed={autoScrollEnabled}
        onClick={toggleAutoScroll}
        hint={autoScrollLabel}
      >
        <IcCrosshair aria-hidden="true" />
      </IconButton>
      <MasterClipChip />
    </div>
  )
}
