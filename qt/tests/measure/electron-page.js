// Runs inside the Electron app's own page and does what measure.cpp does in the Qt window: same place, same length. Nothing in XLETH is changed on disk.
window.M = (() => {
  const PLAY_S = 25
  const sleep = ms => new Promise(r => setTimeout(r, ms))
  const gapsOf = at => at.slice(1).map((t, i) => t - at[i])
  const spread = v => {
    v.sort((a, b) => a - b)
    const at = q => v.length ? Math.round(v[Math.min(v.length - 1, Math.floor(q * v.length))] * 100) / 100 : 0
    return { n: v.length, p50: at(0.5), p99: at(0.99), max: at(1) }
  }
  const canvas = () => [...document.querySelectorAll('canvas')].find(c => c.width === 960 && c.height === 540)
  const lanes = () => document.querySelector('.timeline-canvas-container')
  // Every new frame goes through syncFrame: VideoPreview.jsx calls it once per frame it picks up.
  const shm = window.xleth.video.openFrameShm(), copy = shm.syncFrame
  let recording = false, picked = [], frames = [], startBeat = 0, beats = 0
  shm.syncFrame = half => { copy(half); if (recording) picked.push(performance.now()) }
  const loop = () => { if (recording) frames.push(performance.now()); requestAnimationFrame(loop) }
  requestAnimationFrame(loop)

  const wheel = (fraction, notches, key) => {
    const r = lanes().getBoundingClientRect()
    lanes().dispatchEvent(new WheelEvent('wheel', { bubbles: true, cancelable: true, deltaY: -notches * 120, clientX: r.x + r.width * fraction, clientY: r.y + 40, [key]: true }))
  }
  // Where the 960x540 picture is, in screen pixels: the canvas is letterboxed in its box.
  const rect = () => {
    const r = canvas().getBoundingClientRect(), s = devicePixelRatio, scale = Math.min(r.width / 960, r.height / 540)
    return { x: (screenX + r.x + (r.width - 960 * scale) / 2) * s, y: (screenY + r.y + (r.height - 540 * scale) / 2) * s, w: 960 * scale * s, h: 540 * scale * s }
  }
  const seek = async beat => {
    await window.xleth.video.requestPreviewFrameAtTimelinePosition({ beat })
    await window.xleth.transport.seek(beat)
  }
  // shortcut: XLETH's page cannot see stretch renders (the Qt test can). They are done long before the proxies are.
  const building = async () => {
    const p = await window.xleth.proxy.getStatus(), poster = await window.xleth.posterPrepass.getStatus()
    return !!(p.pending || p.inFlight || p.migration.active || p.rebuild.active || poster.active)
  }
  return {
    rect, seek, pause: () => window.xleth.transport.pause(),
    ready: () => !!(canvas() && lanes() && canvas().getBoundingClientRect().height),
    async prepare(busy) {
      await window.xleth.audio.setMasterVolume(0)
      for (let quiet = 0; quiet < 10 && !busy; quiet++) { if (await building()) quiet = -1; await sleep(500) }
      wheel(0.5, 20)  // the project remembers how far down it was scrolled
      const PPQ = 960, [clips, blocks] = await Promise.all([window.xleth.timeline.getClips(), window.xleth.timeline.getPatternBlocks()])
      beats = Math.max(...[...clips, ...blocks].map(c => c.positionTicks + c.durationTicks)) / PPQ
      const bpm = (await window.xleth.getTransportState()).bpm
      startBeat = Math.max(0, (beats - PLAY_S * bpm / 60) / 2)
      for (let i = 0; i < 60; i++) wheel(0.5, -1, 'ctrlKey')
      await sleep(1000)
      for (let i = 0; i < 8; i++) wheel(startBeat / beats, 1, 'ctrlKey')
      await sleep(1000)
      return { app: 'electron', window: `${innerWidth}x${innerHeight} at ${devicePixelRatio * 100}%`, blocks: clips.length + blocks.length, startBeat, rect: rect() }
    },
    async begin() {
      await seek(startBeat)
      await sleep(2000)
      await window.xleth.transport.play()
      for (let i = 0; !(await window.xleth.getTransportState()).isPlaying; i++) { if (i > 300) throw new Error('play did nothing'); await sleep(10) }
      await sleep(1000)
      return PLAY_S
    },
    async record() {
      picked = []; frames = []; recording = true
      const until = performance.now() + PLAY_S * 1000
      await sleep(Math.max(0, until - performance.now()))
      recording = false
      const buildingAtTheEnd = await building()
      return { buildingAtTheEnd, uiGapMs: spread(gapsOf(frames)), previewGapMs: spread(gapsOf(picked)) }
    },
  }
})()
