import { describe, expect, it, vi } from 'vitest';

vi.mock('electron', () => ({ app: {}, powerMonitor: {}, powerSaveBlocker: {}, screen: {}, shell: {} }));

const { buildReport, sumGpuRow } = await import('./perf.js');

const NAMES = ['audioCallback', 'audioGap', 'tick', 'collect', 'selfHeal', 'resolve', 'decode', 'composite', 'readback',
  'frameInterval', 'avOffset', 'cacheKeys', 'cacheMisses', 'decodeOpen', 'decodeSeek', 'decodeForward', 'decodeExtract',
  'framesPerSeek', 'exportMix', 'exportAudioEncode', 'exportCollect', 'exportDecode', 'exportComposite', 'exportReadback',
  'exportSubmit', 'exportConvert', 'exportEncode', 'exportFinalize'];

const phase = (name, extra = {}) => ({
  name, seconds: 10,
  hists: Object.fromEntries(NAMES.map((k) => [k, { count: 10, over: 0, sum: 20_000, p50: 2000, p95: 2500, p99: 3000, max: 4000 }])),
  audio: { driver: 'WASAPI', deadlineMs: 10, bufferSize: 480, sampleRate: 48000, clipCacheMisses: 0 },
  page: { p50: 16, p99: 20, max: 30, stalls: 0, longTasks: 0, longTaskMs: 0, longestTask: 0, heapMB: 90, previewFrames: 300 },
  preview: { published: 300, repeated: 0, skipped: 0, deferredDecodes: 0, heldCellFrames: 0, scale: 1, evictions: 0, cacheMB: 10, cacheLimitMB: 512 },
  ipc: { bytesPerSec: 2048, methods: [{ method: 'play', calls: 2, ms: 10, max: 8 }] },
  mainStall: { p99: 11, max: 12 },
  cpu: { system: 50, engine: 20, main: 5, page: 10, gpuProcess: 5 },
  ram: { appMB: 1000, engineMB: 600, minFreeMB: 3000 }, vram: null, ...extra,
});
const facts = {
  previewFps: 30, ramMB: 8000, version: '0', gpus: ['iGPU'], playSeconds: 60, startBeat: 0, beats: 64, bpm: 120, cpu: 'x', threads: 4,
  display: 'x', windows: '10', project: 'p', tracks: 1, clips: 1, patternBlocks: 0, sources: 1, grid: '3x3', canvas: 'x', openSeconds: 1,
};

describe('perf report', () => {
  it('puts the worst miss first and works out hit rate and export speed', () => {
    const slow = phase('Playing, live video', { playMs: 5 });
    slow.hists.audioCallback = { ...slow.hists.audioCallback, p99: 28_000 };              // 4x the 7 ms target
    slow.hists.cacheKeys = { ...slow.hists.cacheKeys, sum: 200 };
    slow.hists.cacheMisses = { ...slow.hists.cacheMisses, sum: 50 };
    const text = buildReport({ facts, notes: ['on battery'], phases: [
      slow, phase('Export, 20 s of the project', { export: { outputSeconds: 20, total: 50, prepare: 4, encoder: 'h264_mf', frames: 600 } })] });

    const ranking = text.split('## Against target')[1].split('## Audio')[0];
    expect(ranking.indexOf('worst 1% callback')).toBeLessThan(ranking.indexOf('Export: seconds'));
    expect(ranking).toContain('| 28.0 | 7.0 ms (70% of the deadline) | 4.00 |');
    expect(text).toContain('**2.50 s per second of output**');
    expect(text).toContain('75.0%');
    expect(text).toContain('> **Check:** on battery');
    expect(/undefined|NaN/.exec(text)).toBeNull();
  });

  it('still writes a report when the run stopped before any phase', () => {
    expect(buildReport({ facts: {}, notes: ['stopped'], phases: [] })).toContain('Not measured.');
  });

  it('adds up GPU memory by kind across processes', () => {
    const header = ['time', 'pid_1 Dedicated Usage', 'pid_2 Dedicated Usage', 'pid_1 Shared Usage'];
    expect(sumGpuRow(header, ['12/22', '100', '20', '7'])).toEqual({ dedicated: 120, shared: 7 });
  });
});
