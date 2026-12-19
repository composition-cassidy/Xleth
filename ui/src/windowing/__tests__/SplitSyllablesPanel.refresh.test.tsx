/**
 * @vitest-environment jsdom
 *
 * Audio swapped while the panel is open, under a path it already showed: the
 * waveform is read again and the markers not saved yet stay.
 */
import React, { act } from 'react';
import { createRoot } from 'react-dom/client';
import { afterEach, beforeEach, expect, it, vi } from 'vitest';
import { timelineEvents } from '../../timelineEvents.js';

const seen: any[] = [];
let mounts = 0;
const opened = { id: 7, sourceId: 1, startTime: 10, endTime: 11, syllables: [] };

vi.mock('../components/PanelFrame', () => ({ PanelFrame: ({ children }: any) => children }));
vi.mock('../registry/usePanelValue', () => ({ usePanelProps: () => ({ region: opened }) }));
vi.mock('../../components/SyllableSplitter/SyllableSplitter.jsx', () => ({
  default: (props: any) => {
    React.useEffect(() => { mounts++; }, []);
    seen.push(props);
    return null;
  },
}));

import SplitSyllablesPanel from '../panels/SplitSyllablesPanel';

let live: any;
beforeEach(() => {
  (globalThis as any).IS_REACT_ACT_ENVIRONMENT = true;
  live = { ...opened, hasSwappedAudio: false, swappedAudioPath: '' };
  (window as any).xleth = {
    timeline: {
      getSources: async () => [{ id: 1, filePath: 'src.mp4' }],
      getRegions: async () => [live],
    },
    waveform: { getRegionPeaks: vi.fn(async () => ({ peaks: [0, 0, 0] })) },
  };
});
afterEach(() => { delete (window as any).xleth; delete (globalThis as any).IS_REACT_ACT_ENVIRONMENT; });

it('follows a swap, and a second swap to the same path, without remounting', async () => {
  const root = createRoot(document.createElement('div'));
  await act(async () => { root.render(<SplitSyllablesPanel />); });
  const last = () => seen[seen.length - 1];
  expect(last().sourceFilePath).toBe('src.mp4');
  const mounted = mounts;

  live = { ...live, hasSwappedAudio: true, swappedAudioPath: 'swap.wav' };
  await act(async () => { timelineEvents.dispatchEvent(new Event('timeline-regions-changed')); });
  expect(last().sourceFilePath).toBe('swap.wav');
  expect(last().region.hasSwappedAudio).toBe(true);

  const rev = last().audioRev;
  await act(async () => {
    timelineEvents.dispatchEvent(new CustomEvent('timeline-waveform-invalidate', { detail: { regionId: 7 } }));
  });
  expect(last().audioRev).toBeGreaterThan(rev);
  expect(last().region.syllables).toBe(opened.syllables);
  expect(mounts).toBe(mounted);
  await act(async () => { root.unmount(); });
});
