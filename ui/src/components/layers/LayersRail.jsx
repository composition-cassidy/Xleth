import { useState, useEffect, useCallback } from 'react'
import { timelineEvents } from '../../timelineEvents.js'
import useTrackIdentityColors from '../inspector/useTrackIdentityColors.js'
import VideoTrackList from '../timeline/VideoTrackList.jsx'
import styles from './LayersRail.module.css'

const EMPTY_LAYOUT = { slots: [], fullscreenLayers: [] }

/**
 * The layer rail beside the picture: every track that is in the video, frontmost
 * at the top (drag to reorder), then the tracks that are not. Click a row to
 * select its layer on the picture; the + on an unplaced row adds it to the video.
 */
export default function LayersRail() {
  const [tracks, setTracks] = useState([])
  const [layout, setLayout] = useState(null)

  const fetchTracks = useCallback(async () => {
    try {
      const t = await window.xleth?.timeline?.getTracks()
      if (Array.isArray(t)) setTracks(t)
    } catch (e) {
      console.error('[LayersRail] getTracks failed:', e)
    }
  }, [])

  const fetchLayout = useCallback(async () => {
    try {
      const l = await window.xleth?.timeline?.getGridLayout()
      if (l) setLayout(l)
    } catch (e) {
      console.error('[LayersRail] getGridLayout failed:', e)
    }
  }, [])

  useEffect(() => {
    fetchTracks()
    fetchLayout()
    const onGrid   = () => fetchLayout()
    const onTracks = () => { fetchTracks(); fetchLayout() }
    timelineEvents.addEventListener('timeline-grid-changed',  onGrid)
    timelineEvents.addEventListener('timeline-tracks-changed', onTracks)
    return () => {
      timelineEvents.removeEventListener('timeline-grid-changed',  onGrid)
      timelineEvents.removeEventListener('timeline-tracks-changed', onTracks)
    }
  }, [fetchTracks, fetchLayout])

  const identity = useTrackIdentityColors(tracks)

  return (
    <aside className={styles.rail} data-testid="layers-rail" aria-label="Layers">
      <div className={styles.layers}>
        <VideoTrackList compact tracks={tracks} layout={layout ?? EMPTY_LAYOUT} identity={identity} />
      </div>
    </aside>
  )
}
