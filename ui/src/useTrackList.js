import { useEffect, useState } from 'react'
import { readTracks, timelineEvents } from './timelineEvents.js'

/**
 * The timeline's track list, reread on every 'timeline-tracks-changed'. The panels
 * mounted at that moment share one engine read (readTracks). Read-only.
 */
export default function useTrackList() {
  const [tracks, setTracks] = useState([])
  useEffect(() => {
    let alive = true
    const load = async () => {
      try {
        const list = await readTracks()
        if (alive && Array.isArray(list)) setTracks(list)
      } catch (e) {
        console.warn('[Tracks] getTracks failed:', e?.message)
      }
    }
    load()
    timelineEvents.addEventListener('timeline-tracks-changed', load)
    return () => { alive = false; timelineEvents.removeEventListener('timeline-tracks-changed', load) }
  }, [])
  return tracks
}
