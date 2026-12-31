'use strict';

// ── XLETH_PERF baseline runner ───────────────────────────────────────────────
// main.js requires this file only when XLETH_PERF is set. It waits for a project
// to open, plays it, scrolls it, seeks in it and exports a piece of it, then
// writes ONE report to the Desktop and quits. It never saves the project.
// Engine numbers come from util/PerfProbe.h. How to run it: docs/PERF_BASELINE.md.

const { app, powerMonitor, powerSaveBlocker, screen, shell } = require('electron');
const { spawn } = require('child_process');
const { monitorEventLoopDelay } = require('perf_hooks');
const fs = require('fs');
const os = require('os');
const path = require('path');

const PPQ = 960;
const PLAY_SECONDS = 60;
const EXPORT_SECONDS = 20;
const SEEKS = 24;
const SETTLE_LIMIT_MS = 45 * 60_000;
const MB = 1024 * 1024;

let getWin, log, bridge;
let engine = null;              // the forked worker, seen on its first call
let calls = new Map();          // method → { calls, ms, max }
let gpuRows = [];               // { at, dedicated, shared } in bytes
const phases = [];
const facts = {};
const notes = [];

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
let ownCall = false;             // this runner's calls are not the app's traffic
const call = (method, ...args) => {
  ownCall = true;
  try { return bridge.callWorker(method, args); } finally { ownCall = false; }
};
const enginePerf = (drain) => call('diag_getVisualPreviewDiagnostic', 'perf', drain);
const inPage = (code) => getWin().webContents.executeJavaScript(code);

function init(deps) {
  ({ getWin, log, workerBridge: bridge } = deps);
  const launched = Date.now();
  bridge.observeCalls((method, reply, worker) => {
    engine = worker;
    if (ownCall) return;
    const started = performance.now();
    const done = () => {
      const ms = performance.now() - started;
      const c = calls.get(method) || { calls: 0, ms: 0, max: 0 };
      calls.set(method, { calls: c.calls + 1, ms: c.ms + ms, max: Math.max(c.max, ms) });
    };
    reply.then(done, done);
  });
  app.whenReady().then(() => run(launched)).catch((e) => log(`[Perf] ${e.stack}`));
}

// ── Sampling ─────────────────────────────────────────────────────────────────

// Per-process GPU memory, engine and Chromium alike, from Windows' own counters.
// shortcut: typeperf wants English counter names; elsewhere the report says n/a.
function watchGpuMemory() {
  const pids = [engine.pid, ...app.getAppMetrics().filter((m) => m.type === 'GPU').map((m) => m.pid)];
  const counters = pids.flatMap((pid) => ['Dedicated', 'Shared']
    .map((kind) => `\\GPU Process Memory(pid_${pid}_*)\\${kind} Usage`));
  const child = spawn('typeperf', [...counters, '-si', '1', '-sc', '7200'], { windowsHide: true });
  let header = null, rest = '';
  child.on('error', () => {});
  child.stdout.on('data', (chunk) => {
    const lines = (rest + chunk).split(/\r?\n/);
    rest = lines.pop();
    for (const line of lines) {
      const cells = line.split('","').map((c) => c.replace(/"/g, ''));
      if (cells.length < 2) continue;
      if (!header) { header = cells; continue; }
      gpuRows.push({ at: Date.now(), ...sumGpuRow(header, cells) });
    }
  });
  return () => child.kill();
}

function sumGpuRow(header, cells) {
  const sum = (kind) => cells.reduce((n, c, i) => (header[i].includes(kind) ? n + (Number(c) || 0) : n), 0);
  return { dedicated: sum('Dedicated Usage'), shared: sum('Shared Usage') };
}

// Runs in the page: frame gaps, long tasks, the frames the preview picked up, and
// how long the page was hidden or unfocused, which is when VideoPreview.jsx pauses.
const PAGE_PROBE = `(() => {
  if (window.__xlethPerf) return;
  let gaps = [], tasks = [], last = 0;
  const frames = () => window.__xlethVisualPreviewDiag?.shm?.framesReceived ?? 0;
  let framesBefore = frames();
  requestAnimationFrame(function tick(t) {
    if (last) gaps.push(t - last);
    last = t;
    requestAnimationFrame(tick);
  });
  new PerformanceObserver((l) => { for (const e of l.getEntries()) tasks.push(e.duration); })
    .observe({ type: 'longtask' });
  let awayMs = 0, awaySince = null;
  const watch = () => {
    const now = performance.now();
    if (awaySince !== null) awayMs += now - awaySince;
    awaySince = document.hidden || !document.hasFocus() ? now : null;
  };
  document.addEventListener('visibilitychange', watch);
  addEventListener('focus', watch);
  addEventListener('blur', watch);
  window.__xlethPerf = () => {
    const g = gaps.sort((a, b) => a - b), at = (q) => g[Math.min(g.length - 1, Math.floor(g.length * q))] ?? 0;
    const now = frames();
    watch();
    const out = {
      frames: g.length, p50: at(0.5), p99: at(0.99), max: g.at(-1) ?? 0,
      stalls: g.filter((x) => x > 50).length,
      longTasks: tasks.length, longTaskMs: tasks.reduce((a, b) => a + b, 0), longestTask: Math.max(0, ...tasks),
      heapMB: performance.memory.usedJSHeapSize / 1048576, previewFrames: now - framesBefore, awayMs,
    };
    gaps = []; tasks = []; framesBefore = now; awayMs = 0;
    return out;
  };
})()`;

function pipeBytes() {
  const handle = engine.pipe ?? engine[Object.getOwnPropertySymbols(engine).find((s) => String(s).includes('kChannelHandle'))];
  return { read: handle?.bytesRead ?? 0, written: handle?.bytesWritten ?? 0 };
}

function cpuTicks() {
  let busy = 0, total = 0;
  for (const { times } of os.cpus()) {
    const all = Object.values(times).reduce((a, b) => a + b, 0);
    total += all;
    busy += all - times.idle;
  }
  return { busy, total };
}

const chromium = () => app.getAppMetrics().map((m) => ({
  type: m.type, cpu: m.cpu.cumulativeCPUUsage ?? 0, bytes: (m.memory.privateBytes ?? m.memory.workingSetSize) * 1024,
}));
const cpuOf = (procs, type) => procs.filter((p) => p.type === type).reduce((n, p) => n + p.cpu, 0);

// Runs `body` between two readings of every counter and files the difference.
async function phase(name, body) {
  log(`[Perf] ${name}…`);
  const win = getWin();
  win.show();
  win.focus();
  const cores = os.cpus().length;
  const loop = monitorEventLoopDelay({ resolution: 10 });
  await inPage('void window.__xlethPerf()');
  const before = { engine: await enginePerf(true), chromium: chromium(), cpu: cpuTicks(), bytes: pipeBytes() };
  calls = new Map();
  loop.enable();

  const peak = { app: 0, engine: 0, minFree: Infinity };
  const sample = async () => {
    const e = await enginePerf(false).catch(() => null);
    if (!e) return;
    peak.engine = Math.max(peak.engine, e.privateBytes);
    peak.app = Math.max(peak.app, e.privateBytes + chromium().reduce((n, p) => n + p.bytes, 0));
    peak.minFree = Math.min(peak.minFree, os.freemem());
  };
  await sample();
  const timer = setInterval(sample, 1000);
  const started = Date.now();
  let atStop, extra;
  try { ({ atStop, ...extra } = await body() ?? {}); } finally { clearInterval(timer); loop.disable(); }
  const seconds = (Date.now() - started) / 1000;

  await sample();
  const e = atStop ?? await enginePerf(true);
  const page = await inPage('window.__xlethPerf()');
  const c = chromium(), cpu = cpuTicks(), bytes = pipeBytes();
  const share = (s) => (100 * s) / seconds / cores;             // % of the whole machine
  const gpu = gpuRows.filter((r) => r.at >= started);
  const diff = (key) => e[key] - before.engine[key];
  phases.push({
    name, seconds, hists: e.hists, page, ...extra,
    audio: { ...e.audio, clipCacheMisses: e.audio.clipCacheMisses - before.engine.audio.clipCacheMisses },
    preview: {
      published: diff('published'), repeated: diff('repeated'), skipped: diff('skipped'),
      deferredDecodes: diff('deferredDecodes'), heldCellFrames: diff('heldCellFrames'), scale: e.previewScale,
      evictions: diff('previewCacheEvictions'), cacheMB: e.previewCacheBytes / MB, cacheLimitMB: e.previewCacheLimit / MB,
    },
    ipc: {
      bytesPerSec: (bytes.read + bytes.written - before.bytes.read - before.bytes.written) / seconds,
      methods: [...calls].map(([method, v]) => ({ method, ...v })).sort((a, b) => b.ms - a.ms),
    },
    mainStall: { p99: loop.percentile(99) / 1e6, max: loop.max / 1e6 },
    cpu: {
      system: (100 * (cpu.busy - before.cpu.busy)) / Math.max(1, cpu.total - before.cpu.total),
      engine: share((e.cpuMs - before.engine.cpuMs) / 1000),
      main: share(cpuOf(c, 'Browser') - cpuOf(before.chromium, 'Browser')),
      page: share(cpuOf(c, 'Tab') - cpuOf(before.chromium, 'Tab')),
      gpuProcess: share(cpuOf(c, 'GPU') - cpuOf(before.chromium, 'GPU')),
    },
    ram: { appMB: peak.app / MB, engineMB: peak.engine / MB, minFreeMB: peak.minFree / MB },
    vram: gpu.length ? {
      dedicatedMB: Math.max(...gpu.map((r) => r.dedicated)) / MB, sharedMB: Math.max(...gpu.map((r) => r.shared)) / MB,
    } : null,
  });
  if (page.awayMs > 500) notes.push(`"${name}": XLETH was covered, minimised or not the focused window for ${n(page.awayMs / 1000)} s. The preview pauses then, so repeat the run.`);
}

// ── The run ──────────────────────────────────────────────────────────────────

async function run(launched) {
  for (;;) {
    const win = getWin();
    if (win && !win.isDestroyed() && win.isVisible() && bridge.isWorkerReady()
        && (await call('project_getInfo').catch(() => null))?.projectDir) break;
    await sleep(250);
  }
  const awake = powerSaveBlocker.start('prevent-display-sleep');
  const stopGpu = watchGpuMemory();
  try {
    facts.openSeconds = (Date.now() - launched) / 1000;
    await inPage(PAGE_PROBE);
    await measure();
  } catch (e) {
    log(`[Perf] ${e.stack}`);
    notes.push(`The run stopped early: ${e.message}`);
  }
  stopGpu();
  powerSaveBlocker.stop(awake);
  const stamp = new Date().toISOString().slice(0, 19).replace(/[:T]/g, '-');
  const file = path.join(app.getPath('desktop'), `xleth-perf-${stamp}.md`);
  fs.writeFileSync(file, buildReport({ facts, notes, phases }));
  log(`[Perf] report: ${file}`);
  shell.showItemInFolder(file);
  app.quit();
}

async function measure() {
  await phase('Opening: background work', settle);

  const info = await call('project_getInfo');
  const [clips, blocks, tracks, sources, bpm, posters, diag] = await Promise.all([
    call('timeline_getClips'), call('timeline_getPatternBlocks'), call('timeline_getTracks'),
    call('timeline_getSources'), call('timeline_getBPM'), call('timeline_getPreviewPosterMode'),
    call('diag_getVisualPreviewDiagnostic'),
  ]);
  const beats = Math.max(0, ...[...clips, ...blocks].map((c) => c.positionTicks + c.durationTicks)) / PPQ;
  if (!beats) throw new Error('the project has no clips or patterns to play');
  // The middle of the project: past the intro, and the same place on every run.
  const perSecond = bpm / 60;
  const playSeconds = Math.min(PLAY_SECONDS, beats / perSecond);
  const start = Math.max(0, (beats - playSeconds * perSecond) / 2);
  const display = screen.getDisplayMatching(getWin().getBounds());
  Object.assign(facts, {
    project: path.basename(info.projectDir), canvas: `${info.videoWidth}x${info.videoHeight} at ${info.videoFps} fps`,
    beats, bpm, startBeat: start, playSeconds, tracks: tracks.length, clips: clips.length,
    patternBlocks: blocks.length, sources: sources.length, grid: `${diag.gridLayout.columns}x${diag.gridLayout.rows}`,
    previewFps: diag.gridLayout.previewFps, posterMode: posters, autoPreviewScale: diag.previewResolutionAutoMode,
    version: app.getVersion(), packaged: app.isPackaged, windows: os.release(), cpu: os.cpus()[0].model.trim(),
    threads: os.cpus().length, ramMB: os.totalmem() / MB, onBattery: powerMonitor.isOnBatteryPower(),
    gpus: diag.adapters.map((a) => `${a.name} (${a.vramMB} MB)${a.index === diag.activeAdapterIndex ? ' in use' : ''}`),
    display: `${display.size.width}x${display.size.height} at ${display.displayFrequency} Hz, ${display.scaleFactor * 100}%`,
  });
  if (facts.onBattery) notes.push('The laptop was on battery. Windows slows the CPU and GPU then, so plug it in and repeat.');

  const play = async (seconds, during = () => sleep(seconds * 1000)) => {
    const pressed = performance.now();
    await call('play');
    const playMs = performance.now() - pressed;
    let atStop;
    // Read before Stop: a frame landing after it is timed against a clock already back at zero.
    try { await during(); atStop = await enginePerf(true); } finally { await call('stop'); }
    return { playMs, atStop };
  };
  const cue = async (posterMode) => {
    await call('timeline_setPreviewPosterMode', posterMode);
    await call('transport_seek', start);
    await sleep(3000);
  };

  await cue(posters);
  await phase('Idle, stopped', () => sleep(15_000));
  try {
    await cue(true);
    await phase('Playing, still images', () => play(playSeconds));
    await cue(false);
    await phase('Seeking while stopped, live video', () => seekAround(beats));   // before playback fills the cache
    await cue(false);
    await phase('Playing, live video', () => play(playSeconds));
  } finally {
    await call('timeline_setPreviewPosterMode', posters);
  }
  await cue(posters);
  await phase('Scrolling and zooming while playing', () => play(20, scrollAndZoom));
  await cue(posters);
  await phase('Playing, per-effect audio timing', () => play(15, () => audioDetail(tracks)));
  await phase(`Export, ${EXPORT_SECONDS} s of the project`, () => exportPiece(start, Math.min(EXPORT_SECONDS, playSeconds), perSecond, info));
}

// Proxies, thumbnails and stretch renders built on open. Done = nothing queued for 10 s.
async function settle() {
  const started = Date.now();
  let quietSince = Date.now(), built = 0;
  while (Date.now() - quietSince < 10_000) {
    if (Date.now() - started > SETTLE_LIMIT_MS) {
      notes.push('Background work was still running after 45 minutes; everything below was measured on top of it.');
      break;
    }
    const [proxy, poster, stretch] = await Promise.all([
      call('proxy_getStatus'), call('posterPrepass_getStatus'), call('cache_getWorldActiveJobs')]);
    built = Math.max(built, proxy.total);
    if (proxy.pending || proxy.inFlight || proxy.migration.active || proxy.rebuild.active || poster.active || stretch.length)
      quietSince = Date.now();
    await sleep(500);
  }
  return { settle: { seconds: (quietSince - started) / 1000, proxyJobs: built } };
}

// Jump all over the project; time from the request to the new picture.
async function seekAround(beats) {
  const ms = [];
  let missed = 0;
  for (let i = 1; i <= SEEKS; i++) {
    const beat = ((i * 0.618034) % 1) * beats;                   // even spread, never near the last one
    await call('transport_seek', beat);
    const asked = performance.now();
    const { seq } = await call('video_requestPreviewFrameAtTimelinePosition', { beat });
    let shown = false;
    while (!shown && performance.now() - asked < 3000)
      shown = (await enginePerf(false)).seekPublishedSeq >= seq;
    if (shown) ms.push(performance.now() - asked); else missed += 1;
    await sleep(250);
  }
  ms.sort((a, b) => a - b);
  return { seek: { count: ms.length, missed, p50: ms[Math.floor(ms.length / 2)], max: ms.at(-1) } };
}

async function scrollAndZoom() {
  const win = getWin();
  const at = await inPage(`(() => {
    const r = document.querySelector('.timeline-canvas-container')?.getBoundingClientRect();
    return r && { x: r.left + Math.min(r.width, innerWidth - r.left) / 2, y: Math.min(r.top + 40, innerHeight - 20) };
  })()`);
  if (!at) { notes.push('The Timeline was not on screen, so nothing was scrolled.'); return; }
  const zoom = win.webContents.getZoomFactor();
  const wheel = (deltaY, modifier) => win.webContents.sendInputEvent({
    type: 'mouseWheel', x: Math.round(at.x * zoom), y: Math.round(at.y * zoom), deltaX: 0, deltaY,
    modifiers: [modifier], canScroll: true,
  });
  for (let i = 0; i < 400; i++) {                                // 20 s; every move is undone by a later one
    wheel(i % 20 < 10 ? 120 : -120, i % 80 < 40 ? 'shift' : 'control');
    await sleep(50);
  }
}

// The engine's own per-effect timing, normally off; it is slower than the probes.
async function audioDetail(tracks) {
  const { enabled } = await call('audio_getAudioPerformanceTelemetry');
  await call('audio_setRealtimeDiagnosticsEnabled', true);
  let worst;
  for (let i = 0; i < 15; i++) {
    await sleep(1000);
    worst = await call('audio_getAudioPerformanceTelemetry');    // also empties its ring buffer
  }
  await call('audio_setRealtimeDiagnosticsEnabled', enabled);
  const row = async (w) => {
    const master = w.trackId < 0;
    const chain = JSON.parse(await (master ? call('audio_getMasterEffectChain') : call('audio_getEffectChain', w.trackId)));
    return {
      name: chain.find((e) => e.nodeId === w.slotOrNodeId)?.pluginId ?? 'whole chain',
      track: master ? 'Master' : tracks.find((t) => t.id === w.trackId)?.name ?? w.trackId,
      avgUs: w.timing.averageUs, p99Us: w.p99Us, maxUs: w.maxUs,
    };
  };
  facts.audioDetail = await Promise.all([...worst.worstEffectsByP99, ...worst.worstChainsByP99].map(row));
}

async function exportPiece(start, seconds, perSecond, info) {
  const outputPath = path.join(os.tmpdir(), `xleth-perf-${process.pid}.mp4`);
  const fps = Math.round(info.videoFps) || 30;
  // What the Render dialog asks for, at the project's own size.
  const cfg = {
    outputPath, videoCodec: 'h264', hwEncoder: '', videoMode: 'auto',
    width: info.videoWidth, height: info.videoHeight, fpsNum: fps, fpsDen: 1, fitMode: 'crop',
    rateControl: 'bitrate', videoBitrate: 12_000_000, audioCodec: 'aac', sampleRate: 48000, audioBitrate: 384,
    useSourceMedia: true, startBeat: start, endBeat: start + seconds * perSecond,
  };
  const begun = performance.now();
  let rendering = 0, p;
  try {
    if (!(await inPage(`window.xleth.videoExport.exportStart(${JSON.stringify(cfg)})`))) throw new Error('the export did not start');
    do {
      await sleep(200);
      p = await call('video_exportGetProgress');
      if (!rendering && p.currentFrame > 0) rendering = performance.now();
    } while (p.running);
    if (!p.complete) throw new Error(`the export failed: ${p.error}`);
  } finally {
    fs.rmSync(outputPath, { force: true });
  }
  const total = (performance.now() - begun) / 1000;
  return { export: { outputSeconds: seconds, total, prepare: (rendering - begun) / 1000, encoder: p.videoEncoderName, frames: p.totalFrames } };
}

// ── The report ───────────────────────────────────────────────────────────────

const n = (v, digits = 1) => (Number.isFinite(v) ? v.toFixed(digits) : 'n/a');
const ms = (us) => n(us / 1000);
const table = (head, rows) => [`| ${head.join(' | ')} |`, `|${head.map(() => '---').join('|')}|`,
  ...rows.map((r) => `| ${r.join(' | ')} |`)].join('\n');
const avg = (h) => (h.count ? h.sum / h.count : NaN);
const p99 = (h) => (h.count ? h.p99 : NaN);

function buildReport({ facts: f, notes: warnings, phases: list }) {
  const find = (start) => list.find((p) => p.name.startsWith(start));
  const playing = list.filter((p) => p.name.startsWith('Playing') && !p.name.includes('per-effect'));
  const live = find('Playing, live'), scroll = find('Scrolling'), exp = find('Export'), seek = find('Seeking');
  const framePeriod = 1000 / f.previewFps;

  // Targets are this report's own choice; the ratio is what puts them in one order.
  const against = [
    live && ['Audio: worst 1% callback', live.hists.audioCallback.p99 / 1000, live.audio.deadlineMs * 0.7, 'ms (70% of the deadline)'],
    live && ['Live preview: worst 1% frame gap', live.hists.frameInterval.p99 / 1000, framePeriod * 1.5, 'ms (1.5 frames)'],
    seek && ['Seek: median time to picture', seek.seek.p50, 100, 'ms'],
    scroll && ['UI while scrolling: worst 1% frame gap', scroll.page.p99, 50, 'ms'],
    exp && ['Export: seconds per second of output', exp.export.total / exp.export.outputSeconds, 1, 's'],
    list.length && ['Peak RAM, whole app', Math.max(...list.map((p) => p.ram.appMB)), f.ramMB / 2, 'MB (half the machine)'],
  ].filter(Boolean).map((r) => [...r, r[1] / r[2]]).sort((a, b) => b[4] - a[4]);

  const stages = [['collect', 'Collect'], ['selfHeal', 'Proxy checks'], ['resolve', 'Cache lookup'], ['decode', 'Decode'],
    ['composite', 'Composite (CPU side)'], ['readback', 'Readback (waits for the GPU)'], ['tick', 'Whole frame']];
  const exportStages = [['exportMix', 'Audio mix'], ['exportAudioEncode', 'Audio encode'], ['exportCollect', 'Collect'],
    ['exportDecode', 'Decode'], ['exportComposite', 'Composite (CPU side)'], ['exportReadback', 'Readback (waits for the GPU)'],
    ['exportSubmit', 'Waiting for the encoder'], ['exportFinalize', 'Finish file'],
    ['exportConvert', 'Encoder thread: colour conversion'], ['exportEncode', 'Encoder thread: encode and write']];

  return [
    '# XLETH performance baseline',
    ...warnings.map((w) => `> **Check:** ${w}`),
    '## Machine and project',
    table(['', ''], [
      ['XLETH', `${f.version}, ${f.packaged ? 'packaged' : 'from source'}`],
      ['CPU', `${f.cpu}, ${f.threads} threads`], ['RAM', `${n(f.ramMB, 0)} MB`], ['GPU', (f.gpus || []).join('; ')],
      ['Display', f.display], ['Windows', f.windows], ['Power', f.onBattery ? 'battery' : 'plugged in'],
      ['Project', `${f.project}: ${f.tracks} tracks, ${f.clips} clips, ${f.patternBlocks} pattern blocks, ${f.sources} sources, grid ${f.grid}, ${f.canvas}`],
      ['Measured', `${n(f.playSeconds, 0)} s from beat ${n(f.startBeat, 0)} of ${n(f.beats, 0)} at ${f.bpm} BPM`],
      ['Audio device', live ? `${live.audio.driver}, ${live.audio.bufferSize} samples at ${live.audio.sampleRate} Hz, deadline ${n(live.audio.deadlineMs, 2)} ms` : 'n/a'],
      ['Launch to window', `${n(f.openSeconds)} s, then ${n(list[0]?.settle?.seconds)} s of background work (${list[0]?.settle?.proxyJobs ?? 0} proxy jobs)`],
    ]),
    '## Against target, worst first',
    'Above 1.0 misses the target. The targets are this report\'s own choice.',
    table(['What', 'Measured', 'Target', 'Ratio'], against.map(([what, value, target, unit, ratio]) => [what, n(value), `${n(target)} ${unit}`, n(ratio, 2)])),
    '## Audio',
    table(['Phase', 'Callback avg ms', 'Worst 1% ms', 'Max ms', 'Over deadline', 'Late callbacks', 'Callbacks', 'Unrendered clip blocks', 'Play pressed, ms'],
      list.filter((p) => !p.export).map(({ name, hists: h, audio, playMs }) => [name, ms(avg(h.audioCallback)), ms(p99(h.audioCallback)),
        ms(h.audioCallback.max), h.audioCallback.over, h.audioGap.over, h.audioCallback.count, audio.clipCacheMisses, n(playMs, 0)])),
    'Late = more than two periods since the previous callback. Windows reports no output dropouts to XLETH, so "over deadline" plus "late" stand in for them.',
    ...(f.audioDetail ? ['Slowest effects, then slowest track chains (measured with XLETH\'s own slower per-effect timing on):',
      table(['Effect or chain', 'Track', 'Avg µs', 'Worst 1% µs', 'Max µs'], f.audioDetail
        .map((r) => [r.name, r.track, n(r.avgUs, 0), n(r.p99Us, 0), n(r.maxUs, 0)]))] : []),
    '## Preview',
    table(['Phase', 'Frame gap avg ms', 'Worst 1% ms', 'Max ms', 'Published', 'Skipped', 'Repeated', 'Reached the UI', 'Picture late by, avg ms', 'Off by, worst 1% ms', 'Cache hits', 'Evictions', 'Cache MB', 'Scale at end'],
      [...playing, scroll].filter(Boolean).map(({ name, hists: h, preview: v, page }) => [name, ms(avg(h.frameInterval)), ms(p99(h.frameInterval)),
        ms(h.frameInterval.max), v.published, v.skipped, v.repeated, page.previewFrames, ms(avg(h.avOffset)), ms(p99(h.avOffset)),
        h.cacheKeys.sum ? `${n(100 * (1 - h.cacheMisses.sum / h.cacheKeys.sum))}%` : 'n/a', v.evictions,
        `${n(v.cacheMB, 0)} of ${n(v.cacheLimitMB, 0)}`, `${n(v.scale * 100, 0)}%`])),
    `A frame lasts ${n(framePeriod)} ms at ${f.previewFps} fps. A/V drift is measured when the engine publishes a frame; the screen adds up to one refresh.`,
    'Milliseconds per frame, average / worst 1%:',
    table(['Stage', ...playing.map((p) => p.name)], stages.map(([key, label]) => [label, ...playing.map((p) => `${ms(avg(p.hists[key]))} / ${ms(p99(p.hists[key]))}`)])),
    '## Video decode',
    table(['Phase', 'Seeks', 'Seek avg ms', 'Seek worst 1% ms', 'Frames walked per seek', 'Next-frame decodes', 'Next-frame avg ms', 'Copy or upload avg ms', 'Files opened', 'Open avg ms', 'Decodes put off', 'Cells holding an old frame'],
      list.map(({ name, hists: h, preview: v }) => [name, h.decodeSeek.count, ms(avg(h.decodeSeek)), ms(p99(h.decodeSeek)), n(avg(h.framesPerSeek)),
        h.decodeForward.count, ms(avg(h.decodeForward)), ms(avg(h.decodeExtract)), h.decodeOpen.count, ms(avg(h.decodeOpen)), v.deferredDecodes, v.heldCellFrames])),
    seek ? `Seeking while stopped, request to picture: median ${n(seek.seek.p50, 0)} ms, slowest ${n(seek.seek.max, 0)} ms, ${seek.seek.missed} of ${SEEKS} never arrived within 3 s.` : '',
    '## Export',
    ...(exp ? [
      `**${n(exp.export.total / exp.export.outputSeconds, 2)} s per second of output**: ${n(exp.export.outputSeconds)} s of video took ${n(exp.export.total)} s, ${n(exp.export.prepare)} s of it before the first frame. Encoder: ${exp.export.encoder}, ${exp.export.frames} frames.`,
      table(['Stage', 'Total s', 's per s of output', 'Avg ms', 'Worst 1% ms'], exportStages.map(([key, label]) => {
        const h = exp.hists[key];
        return [label, n(h.sum / 1e6, 2), n(h.sum / 1e6 / exp.export.outputSeconds, 3), ms(avg(h)), ms(h.p99)];
      })),
      'The two encoder-thread rows run alongside the others, so the column does not add up to the total.',
    ] : ['Not measured.']),
    '## UI and IPC',
    table(['Phase', 'UI frame gap median ms', 'Worst 1% ms', 'Max ms', 'Gaps over 50 ms', 'Long tasks', 'Longest ms', 'UI heap MB', 'Main process stall max ms', 'Engine calls/s', 'Engine IPC KB/s'],
      list.map(({ name, seconds, page, mainStall, ipc }) => [name, n(page.p50), n(page.p99), n(page.max, 0), page.stalls, page.longTasks, n(page.longestTask, 0),
        n(page.heapMB, 0), n(mainStall.max, 0), n(ipc.methods.reduce((a, m) => a + m.calls, 0) / seconds), n(ipc.bytesPerSec / 1024)])),
    'IPC is the pipe between the main process and the engine, both ways. Most replies then cross to the UI as well; the seek row includes this test\'s own polling. Main-process stalls under about 30 ms are timer noise.',
    'Costliest engine calls:',
    table(['Phase', 'Call', 'Count', 'Avg ms', 'Max ms'], list.flatMap((p) => p.ipc.methods.slice(0, 5).map((m) => [p.name, m.method, m.calls, n(m.ms / m.calls), n(m.max, 0)]))),
    '## CPU and memory',
    'CPU is a share of the whole machine. RAM and VRAM are peaks, sampled once a second.',
    table(['Phase', 'System CPU', 'Engine', 'UI', 'Main', 'GPU process', 'RAM MB', 'Engine RAM MB', 'Least free RAM MB', 'Dedicated VRAM MB', 'Shared VRAM MB'],
      list.map(({ name, cpu, ram, vram }) => [name, ...[cpu.system, cpu.engine, cpu.page, cpu.main, cpu.gpuProcess].map((v) => `${n(v)}%`),
        n(ram.appMB, 0), n(ram.engineMB, 0), n(ram.minFreeMB, 0), n(vram?.dedicatedMB, 0), n(vram?.sharedMB, 0)])),
    'Shared VRAM is ordinary RAM lent to the GPU. On integrated graphics it is where nearly all of it shows up.',
    '## Raw numbers',
    `\`\`\`json\n${JSON.stringify({ facts: f, notes: warnings, phases: list })}\n\`\`\``,
  ].join('\n\n') + '\n';
}

module.exports = { init, buildReport, sumGpuRow };
