import { useEffect, useMemo, useState } from 'react'
import { coalesce, readClips, readPatterns, readTracks, timelineEvents } from '../timelineEvents.js'
import { subscribe as subscribeTransport } from '../transportStore.js'
import { beatsToTicks } from '../constants/timeline.js'
import { previewStatus } from './previewStatus.js'

const READS = {
  tracks: readTracks,
  layout: () => window.xleth?.timeline?.getGridLayout?.(),
  sources: () => window.xleth?.timeline?.getSources?.(),
  regions: () => window.xleth?.timeline?.getRegions?.(),
  patterns: readPatterns,
  blocks: () => window.xleth?.timeline?.getPatternBlocks?.(),
  clips: readClips,
}

// What each event can change. A list left behind by a cascade (the clips of a removed
// sample or track) is harmless: previewStatus only counts items whose sample and track exist.
const EVENT_READS = {
  'timeline-tracks-changed': ['tracks', 'layout'],
  'timeline-grid-changed': ['tracks', 'layout'],
  'timeline-sources-changed': ['sources', 'regions'],
  'timeline-regions-changed': ['sources', 'regions'],
  'timeline-clips-changed': ['clips'],
  'timeline-patterns-changed': ['patterns'],
  'timeline-pattern-changed': ['patterns'],
  'timeline-pattern-blocks-changed': ['blocks'],
}

async function readProject(keys) {
  const values = await Promise.all(keys.map(async (key) => {
    let v = null
    try { v = await READS[key]() } catch { /* engine not ready: empty */ }
    return key === 'layout' ? v ?? null : Array.isArray(v) ? v : []
  }))
  return Object.fromEntries(keys.map((key, i) => [key, values[i]]))
}

/** previewStatus() for the open project, kept current. `mode` is VideoPreview's surface mode. */
export default function usePreviewStatus(mode) {
  const [project, setProject] = useState(null)
  const [missing, setMissing] = useState([])
  const [transport, setTransport] = useState({ tick: 0, playing: false })

  useEffect(() => {
    let alive = true
    if (!window.xleth?.timeline) return undefined
    const due = new Set()
    const latest = {}   // per list, the newest read: an older reply must not land after it
    let run = 0
    let loaded = false  // until the first full read lands, every event asks for everything
    const flush = coalesce(async () => {
      const keys = [...due]
      due.clear()
      const mine = ++run
      for (const key of keys) latest[key] = mine
      const next = await readProject(keys)
      for (const key of keys) if (latest[key] !== mine) delete next[key]
      if (!alive || Object.keys(next).length === 0) return
      loaded = true
      setProject((prev) => ({ ...prev, ...next }))
    })
    const refresh = (keys) => { keys.forEach((key) => due.add(key)); flush() }
    const refreshAll = () => refresh(Object.keys(READS))
    const onEvent = (e) => { if (loaded) refresh(EVENT_READS[e.type]); else refreshAll() }
    const onClipsList = (e) => {
      if (!loaded) { refreshAll(); return }
      latest.clips = ++run
      setProject((prev) => ({ ...prev, clips: e.detail.clips }))
    }
    // Missing media changes only on load and relink, and the check touches the disk.
    const checkMedia = async () => {
      try {
        const media = await window.xleth?.project?.validateMedia?.()
        if (alive) setMissing(Array.isArray(media) ? media.filter((m) => m && m.found === false) : [])
      } catch { /* keep the last answer */ }
    }
    refreshAll(); checkMedia()
    for (const type of Object.keys(EVENT_READS)) timelineEvents.addEventListener(type, onEvent)
    timelineEvents.addEventListener('timeline-clips-list', onClipsList)
    timelineEvents.addEventListener('timeline-sources-changed', checkMedia)
    const offLoad = window.xleth?.onProjectLoaded?.(() => { refreshAll(); checkMedia() })
    return () => {
      alive = false
      for (const type of Object.keys(EVENT_READS)) timelineEvents.removeEventListener(type, onEvent)
      timelineEvents.removeEventListener('timeline-clips-list', onClipsList)
      timelineEvents.removeEventListener('timeline-sources-changed', checkMedia)
      if (typeof offLoad === 'function') offLoad()
    }
  }, [])

  useEffect(() => subscribeTransport((s) => {
    const beats = s.rawPositionBeats ?? s.positionBeats ?? 0
    const tick = beatsToTicks(beats)
    const playing = !!s.isPlaying
    // Playing: only the flag matters (gaps are not reported), so the 4 Hz poll does not re-render.
    setTransport((prev) => (prev.playing === playing && (playing || prev.tick === tick) ? prev : { tick, playing }))
  }), [])

  return useMemo(() => {
    if (mode === 'no-shm' || mode === 'shm-error') return previewStatus({ mode })
    if (!project) return null
    const s = previewStatus({ mode, ...project, missing, playheadTick: transport.tick, playing: transport.playing })
    return s ? { ...s, project } : null
  }, [mode, project, missing, transport])
}
