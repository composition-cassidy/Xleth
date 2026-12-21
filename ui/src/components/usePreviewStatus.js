import { useEffect, useMemo, useState } from 'react'
import { coalesce, timelineEvents } from '../timelineEvents.js'
import { subscribe as subscribeTransport } from '../transportStore.js'
import { beatsToTicks } from '../constants/timeline.js'
import { previewStatus } from './previewStatus.js'

const PROJECT_EVENTS = [
  'timeline-tracks-changed', 'timeline-grid-changed', 'timeline-sources-changed',
  'timeline-regions-changed', 'timeline-clips-changed', 'timeline-patterns-changed',
  'timeline-pattern-blocks-changed', 'timeline-pattern-changed',
]

async function readProject(tl) {
  const [tracks, layout, sources, regions, patterns, blocks, clips] = await Promise.all([
    tl.getTracks?.(), tl.getGridLayout?.(), tl.getSources?.(), tl.getRegions?.(),
    tl.getAllPatterns?.(), tl.getPatternBlocks?.(), tl.getClips?.(),
  ].map((p) => Promise.resolve(p).catch(() => null)))
  const list = (v) => (Array.isArray(v) ? v : [])
  return {
    tracks: list(tracks), layout: layout ?? null, sources: list(sources), regions: list(regions),
    patterns: list(patterns), blocks: list(blocks), clips: list(clips),
  }
}

/** previewStatus() for the open project, kept current. `mode` is VideoPreview's surface mode. */
export default function usePreviewStatus(mode) {
  const [project, setProject] = useState(null)
  const [missing, setMissing] = useState([])
  const [transport, setTransport] = useState({ tick: 0, playing: false })

  useEffect(() => {
    let alive = true
    const tl = window.xleth?.timeline
    if (!tl) return undefined
    const refresh = coalesce(async () => {
      const next = await readProject(tl)
      if (alive) setProject(next)
    })
    // Missing media changes only on load and relink, and the check touches the disk.
    const checkMedia = async () => {
      try {
        const media = await window.xleth?.project?.validateMedia?.()
        if (alive) setMissing(Array.isArray(media) ? media.filter((m) => m && m.found === false) : [])
      } catch { /* keep the last answer */ }
    }
    refresh(); checkMedia()
    for (const type of PROJECT_EVENTS) timelineEvents.addEventListener(type, refresh)
    timelineEvents.addEventListener('timeline-sources-changed', checkMedia)
    const offLoad = window.xleth?.onProjectLoaded?.(() => { refresh(); checkMedia() })
    return () => {
      alive = false
      for (const type of PROJECT_EVENTS) timelineEvents.removeEventListener(type, refresh)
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
