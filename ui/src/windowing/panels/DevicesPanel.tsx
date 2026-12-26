import React, { useEffect, useLayoutEffect, useRef, useState } from 'react';
import { PanelFrame } from '../components/PanelFrame';
import DeviceChain from '../../components/devices/DeviceChain.jsx';
import VideoDeviceChain from '../../components/devices/video/VideoDeviceChain.jsx';
import useVideoDeviceStore from '../../components/devices/video/videoDeviceStore.js';
import useDeviceUiStore from '../../components/devices/deviceUiStore.js';
import useMixerStore from '../../stores/mixerStore.js';
import styles from './DevicesPanel.module.css';

/**
 * The selected mixer track's chains as devices (ui/DESIGN.md "Device system").
 * Two stacked lanes: Audio (the insert chain) on top, Video (the track's picture,
 * visual effects) under it. Each lane has a rail on its top edge: its folder tab,
 * then what the lane's chain draws there (whose chain it is, what it processes,
 * Fold all, the order strip). The rail is pinned on both axes: at the left while
 * the lanes scroll sideways, at the top while its lane scrolls under it. So the
 * owner and the Audio | Video domain of any device on screen are always printed.
 * No track selected = the master chain (Master has no picture).
 */
export function DevicesLanes() {
  const focus = useVideoDeviceStore((s) => s.view);
  const focusNonce = useVideoDeviceStore((s) => s.viewNonce);
  const chainKey = useMixerStore((s) => s.selectedChainKey) ?? 'master';
  const videoLane = useRef<HTMLElement | null>(null);
  const scroller = useRef<HTMLDivElement | null>(null);
  const scrollLeft = useRef(0);
  const [audioRailSlot, setAudioRailSlot] = useState<HTMLElement | null>(null);
  const [videoRailSlot, setVideoRailSlot] = useState<HTMLElement | null>(null);

  // Each track keeps its own sideways scroll for the session: switching tracks no longer leaves
  // the new chain scrolled to wherever the last one was. The vertical scroll (which lane is in
  // view) is left alone: it is the same choice for every track.
  useLayoutEffect(() => {
    const el = scroller.current;
    const saved = useDeviceUiStore.getState().scrollLeft[chainKey] ?? 0;
    if (el) el.scrollLeft = saved;
    scrollLeft.current = saved;
    return () => useDeviceUiStore.getState().setScrollLeft(chainKey, scrollLeft.current);
  }, [chainKey]);

  // "Video effects" (Inspector) asks for the Video lane: scroll it into view. Audio is the top.
  useEffect(() => {
    if (focusNonce === 0) return;
    if (focus === 'video') {
      const el = scroller.current;
      const lane = videoLane.current;
      if (el && lane) el.scrollTo?.({ top: lane.offsetTop, behavior: 'auto' });
    } else {
      scroller.current?.scrollTo?.({ top: 0, behavior: 'auto' });
    }
  }, [focus, focusNonce]);

  return (
    <div
      className={styles.scroller}
      ref={scroller}
      data-testid="xleth-devices-lanes"
      onScroll={(e) => { scrollLeft.current = e.currentTarget.scrollLeft; }}
    >
      <div className={styles.lanes}>
        <section className={styles.lane} data-lane="audio" aria-label="Audio effects">
          <div className={styles.tabRail} data-window-drag>
            <div className={styles.railPin}>
              <span className={styles.tab} data-testid="xleth-lane-tab-audio">Audio</span>
              <div className={styles.railSlot} ref={setAudioRailSlot} />
            </div>
          </div>
          <div className={styles.laneBody}><DeviceChain orderSlot={audioRailSlot} /></div>
        </section>
        <section className={styles.lane} data-lane="video" aria-label="Video effects" ref={videoLane}>
          <div className={styles.tabRail}>
            <div className={styles.railPin}>
              <span className={styles.tab} data-testid="xleth-lane-tab-video">Video</span>
              <div className={styles.railSlot} ref={setVideoRailSlot} />
            </div>
          </div>
          <div className={styles.laneBody}><VideoDeviceChain orderSlot={videoRailSlot} /></div>
        </section>
      </div>
    </div>
  );
}

export default function DevicesPanel() {
  return (
  <PanelFrame id="devices">
    <DevicesLanes />
  </PanelFrame>
  );
}
