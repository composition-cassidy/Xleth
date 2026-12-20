/**
 * @vitest-environment jsdom
 *
 * The Sampler shell and its Sample view, mounted for real against a stubbed
 * bridge. Each control is driven with the kit's keyboard grammar (arrows nudge,
 * Enter types) and the assertion reads the captured IPC payload, so the test
 * proves the exact call the old control made still goes out.
 */
import { act } from 'react'
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'
import { createHarness, makeSlot, stubCanvas } from './samplerHarness.jsx'

const h = createHarness()

beforeEach(() => {
  stubCanvas()
  vi.stubGlobal('requestAnimationFrame', () => 0)
  vi.stubGlobal('cancelAnimationFrame', () => {})
})
afterEach(async () => { await h.unmount(); vi.unstubAllGlobals() })

describe('Sampler header', () => {
  it('has slot tabs, the patch control and sentence-case view tabs', async () => {
    await h.mount([makeSlot(), makeSlot({ name: 'Second' })])
    const slots = h.container.querySelector('[role="tablist"][aria-label="Sample slots"]')
    expect(slots).toBeTruthy()
    expect([...slots.querySelectorAll('[role="tab"]')].map((t) => t.getAttribute('aria-label')))
      .toEqual(['Slot 1: Layer 1', 'Slot 2: Second'])
    const views = h.container.querySelector('[role="tablist"][aria-label="Sampler views"]')
    // No Envelope view: Env 1 is drawn on the waveform and edited in Modulation.
    expect([...views.querySelectorAll('[role="tab"]')].map((t) => t.textContent.trim())).toEqual(['Sample', 'Playback', 'Modulation'])
    expect(h.container.querySelector('[aria-label="Sampler patch"]')).toBeTruthy()
  })

  it('a silent slot says so in its name, not by colour alone', async () => {
    await h.mount([makeSlot(), makeSlot({ name: 'Muted', mute: true })])
    const tab = h.container.querySelector('[role="tab"][aria-label^="Slot 2"]')
    expect(tab.getAttribute('aria-label')).toBe('Slot 2: Muted (silent)')
    expect(tab.getAttribute('data-silent')).toBe('true')
  })

  it('the slot bar (level, pitch, engine, mute, solo, menu) stays in every view', async () => {
    await h.mount()
    for (const view of ['Sample', 'Playback', 'Modulation']) {
      await h.view(view)
      const bar = h.container.querySelector('[role="group"][aria-label^="Slot 1 level and pitch"]')
      expect(bar, view).toBeTruthy()
      expect([...bar.querySelectorAll('[role="slider"]')].map((b) => b.getAttribute('aria-label')), view)
        .toEqual(['Volume', 'Pan', 'Root', 'Tune'])
      expect(bar.querySelector('[data-field="pitchEngine"]'), view).toBeTruthy()
      // Mute and solo are one output pearl (click = on/off, right-click = solo).
      expect(bar.querySelector('[aria-label="Slot 1 output"]'), view).toBeTruthy()
      expect(bar.querySelector('[aria-label="Slot 1 actions"]'), view).toBeTruthy()
    }
  })

  it('selecting a slot rebinds the slot bar and the Sample view to that layer', async () => {
    await h.mount([makeSlot({ semitone: 0 }), makeSlot({ name: 'Two', semitone: -5 })])
    expect(h.slider('Tune').getAttribute('aria-valuenow')).toBe('0')
    const tab = h.container.querySelector('[role="tab"][aria-label^="Slot 2"]')
    await act(async () => { tab.dispatchEvent(new MouseEvent('pointerdown', { bubbles: true })) })
    await h.settle()
    expect(h.slider('Tune').getAttribute('aria-valuenow')).toBe('-5')
  })
})

describe('Sample view layout', () => {
  it('puts what is drawn on the waveform first: Trim and Loop, then Notes, Time stretch, Process', async () => {
    await h.mount()
    const order = [...h.container.querySelectorAll('[data-view="main"] [data-section]')].map((e) => e.getAttribute('data-section'))
    expect(order).toEqual(['trim', 'loop', 'notes', 'prep', 'process'])
    const titles = [...h.container.querySelectorAll('[data-view="main"] [data-section] [role="heading"]')]
      .map((e) => e.firstChild.textContent.trim())
    expect(titles).toEqual(['Trim', 'Loop', 'Notes', 'Time stretch', 'Process'])
  })

  it('names the loaded file over the waveform and offers Replace there', async () => {
    await h.mount()
    const head = h.container.querySelector('[data-view="main"] [role="toolbar"][aria-label="Waveform view"]').parentElement
    expect(head.textContent).toContain('x.wav')
    await h.click(h.container.querySelector('[data-field="replaceAudio"]'))
    // The stubbed picker returns no file, so nothing is swapped: the click only has to reach it.
    expect(h.calls.some((c) => c.name === 'swapRegionAudio')).toBe(false)
  })

  it('labels crossfadeEnabled by what releasing a key does, never as a crossfade toggle', async () => {
    await h.mount()
    const labels = await h.options('crossfadeEnabled')
    expect(labels).toEqual(['Stops note', 'Ignored'])
    expect(h.container.querySelector('[data-field="crossfadeEnabled"]').getAttribute('aria-label')).toBe('Key up')
  })

  it('answers "past the end of the sample" with one control: Stop, Loop or Stretch', async () => {
    await h.mount()
    expect(await h.options('noteBehaviour')).toEqual(['Stop', 'Loop', 'Stretch'])
    expect(h.container.querySelector('[data-field="noteBehaviour"]').getAttribute('aria-label')).toBe('Past the end')
    // No second owner: the Loop section has no on/off of its own, the pitch engine no "Long notes".
    expect(h.container.querySelector('[data-field="loopEnabled"]')).toBeNull()
    expect(h.container.querySelector('[data-field="longNoteMode"]')).toBeNull()
  })

  it('shows every value with its unit, and no inline font styling', async () => {
    await h.mount()
    expect(h.slider('Tune').getAttribute('aria-valuetext')).toBe('Tune, 0 st')
    expect(h.slider('Volume').getAttribute('aria-valuetext')).toBe('Volume, 0.0 dB')
    expect(h.slider('Pan').getAttribute('aria-valuetext')).toBe('Pan, C')
    expect(h.slider('Root').getAttribute('aria-valuetext')).toBe('Root, C4')
    expect(h.slider('Declick').getAttribute('aria-valuetext')).toBe('Declick, 1.5 ms')
    expect(h.slider('Length').getAttribute('aria-valuetext')).toBe('Length, Full')
    for (const el of h.container.querySelectorAll('[style]')) {
      expect(el.getAttribute('style')).not.toMatch(/font-size|letter-spacing|text-transform/)
    }
  })

  it('names the sample positions in time, with the sample count in the hint', async () => {
    await h.mount([makeSlot({ smpStart: 4800 })])
    const start = h.slider('Start')
    expect(start.getAttribute('aria-valuetext')).toBe('Start, 100 ms')
    expect(start.getAttribute('data-hint')).toContain('4,800 samples')
  })
})

describe('Amp envelope (Env 1)', () => {
  it('is edited once, in the Modulation view, and a stage edit commits the modulation config', async () => {
    await h.mount([makeSlot()], {}, {
      envPresent: [true, false, false, false, false, false],
      envs: [{ tempoSync: false, attack: { ms: 10 }, decay: { ms: 100 }, release: { ms: 50 }, sustainPct: 80 }],
    })
    await h.view('Modulation')
    const view = h.container.querySelector('[data-view="modulation"]')
    expect(view.querySelector('[data-editor="env"]')).toBeTruthy()
    expect(h.slider('Sustain').getAttribute('aria-valuetext')).toMatch(/^Sustain, 80\s%$/)
    await h.key(h.slider('Sustain'), 'ArrowDown')
    expect(h.modSets.at(-1).envs[0].sustainPct).toBe(79)
  })

  it('the display is to scale and is the editor: dragging the decay point sets that stage, one commit on release', async () => {
    await h.mount([makeSlot()], {}, {
      envPresent: [true, false, false, false, false, false],
      envs: [{ tempoSync: false, attack: { ms: 10 }, decay: { ms: 100 }, release: { ms: 50 }, sustainPct: 80 }],
    })
    await h.view('Modulation')
    const canvas = h.container.querySelector('[data-env-canvas]')
    expect(canvas.getAttribute('aria-label')).toBe('Env 1 shape, drawn to scale')
    // Span defaults to a fixed 1 s, shared by every envelope and LFO display.
    expect(h.container.querySelector('[data-mod-field="span"]').textContent).toContain('1 s')

    // jsdom has no layout: the canvas is its 460x140 fallback, so the plot is 420px wide from x = 30,
    // 44px of it the sustain break: 376 px per second. The decay point sits at 110 ms, 80 %.
    const pps = 376
    const x = 30 + 0.11 * pps
    const y = 22 + 112 * (1 - 0.8)
    const ev = (type, cx, cy) => {
      const e = new MouseEvent(type, { bubbles: true, cancelable: true, button: 0, clientX: cx, clientY: cy })
      Object.defineProperty(e, 'pointerId', { value: 1 })
      return e
    }
    const before = h.modSets.length
    await act(async () => { canvas.dispatchEvent(ev('pointerdown', x, y)) })
    expect(canvas.getAttribute('data-active')).toBe('decay')
    await act(async () => { canvas.dispatchEvent(ev('pointermove', x + 0.1 * pps, y)) })
    // Previewed, not yet sent.
    expect(h.modSets.length).toBe(before)
    expect(h.slider('Decay').getAttribute('aria-valuenow')).toBe('200')
    await act(async () => { canvas.dispatchEvent(ev('pointerup', x + 0.1 * pps, y)) })
    await h.settle()
    expect(h.modSets.length).toBe(before + 1)
    expect(h.modSets.at(-1).envs[0].decay.ms).toBe(200)
    expect(h.modSets.at(-1).envs[0].sustainPct).toBe(80)
    // The neighbours did not move: a stage is edited alone.
    expect(h.modSets.at(-1).envs[0].attack.ms).toBe(10)
    expect(h.modSets.at(-1).envs[0].release.ms).toBe(50)
  })
})

describe('Sample view wiring (one commit per gesture, same payload as before)', () => {
  it('Tune shows the sum the engine plays and commits it to coarse + fine in one slot-list write', async () => {
    // 1 oct + 2 st + 3 st + 50 ct = 17.5 st
    await h.mount([makeSlot({ octave: 1, semitone: 2, coarse: 3, fine: 50 })])
    expect(h.slider('Tune').getAttribute('aria-valuetext')).toBe('Tune, 17.50 st')
    const before = h.commits.length
    await h.key(h.slider('Tune'), 'ArrowUp')
    expect(h.commits.length).toBe(before + 1)
    const sl = h.lastCommit('slots').payload.slots[0]
    expect({ octave: sl.octave, semitone: sl.semitone }).toEqual({ octave: 0, semitone: 0 })
    expect(sl.coarse + sl.fine / 100).toBeGreaterThan(17.5)
  })

  it('volume reads in dB and still commits linear gain', async () => {
    await h.mount([makeSlot({ volume: 2 })])
    expect(h.slider('Volume').getAttribute('aria-valuetext')).toBe('Volume, +6.0 dB')
    await h.key(h.slider('Volume'), 'ArrowDown')
    expect(h.lastCommit('slots').payload.slots[0].volume).toBeCloseTo(1.99)
  })

  it('Key up commits crossfadeEnabled', async () => {
    await h.mount()
    await h.choose('crossfadeEnabled', 'ignore')
    expect(h.lastCommit('crossfadeEnabled').payload).toMatchObject({ crossfadeEnabled: false, slotIndex: 0 })
  })

  it('with Key up ignored, a Loop slot\'s loop section says Off, and why', async () => {
    await h.mount([makeSlot({ loopEnabled: true })], { crossfadeEnabled: false })
    const status = h.container.querySelector('[data-section="loop"] [role="status"]')
    expect(status.textContent).toBe('Off')
    expect(status.getAttribute('data-hint')).toContain('Key up is Ignored')
  })

  it('trim knobs commit sample indices on the selected slot', async () => {
    await h.mount()
    await h.key(h.slider('Fade in'), 'ArrowUp')
    expect(h.lastCommit('fadeInMs').payload.slotIndex).toBe(0)
    await h.key(h.slider('Declick'), 'ArrowUp')
    expect(h.lastCommit('declickMs').payload.declickMs).toBeCloseTo(1.6)
  })

  it('process toggles commit their flag and stay visibly on', async () => {
    await h.mount()
    const norm = h.container.querySelector('[data-field="normalized"]')
    await h.click(norm)
    expect(h.lastCommit('normalized').payload.normalized).toBe(true)
    expect(h.container.querySelector('[data-field="normalized"]').getAttribute('aria-pressed')).toBe('true')
  })

  it('Loop, direction and exit-on-release commit their fields', async () => {
    await h.mount()
    await h.choose('noteBehaviour', 'loop')
    expect(h.lastCommit('loopEnabled').payload).toMatchObject({ loopEnabled: true, longNoteMode: 0, slotIndex: 0 })
    expect(await h.options('loopMode')).toEqual(['Forward', 'Ping-pong', 'Reverse'])
    await h.choose('loopMode', 1)
    expect(h.lastCommit('loopMode').payload.loopMode).toBe(1)
    await h.choose('exitLoopOnRelease', 'exit')
    expect(h.lastCommit('exitLoopOnRelease').payload.exitLoopOnRelease).toBe(true)
  })

  it('the pitch engine commits per slot from the slot bar; Stretch waits for an engine', async () => {
    await h.mount()
    const stretchDisabled = async () => {
      await act(async () => { h.container.querySelector('[data-field="noteBehaviour"]').click() })
      const opt = document.querySelector('[role="listbox"] [role="option"][data-value="stretch"]')
      const off = opt.disabled
      await act(async () => { h.container.querySelector('[data-field="noteBehaviour"]').click() })
      return off
    }
    expect(await stretchDisabled()).toBe(true)
    expect(await h.options('pitchEngine')).toEqual(['Resample', 'XLETH Mono', 'XLETH Speech', 'XLETH Mono+', 'XLETH Speech+'])
    await h.choose('pitchEngine', 8)
    expect(h.lastCommit('pitchEngine').payload).toMatchObject({ pitchEngine: 8, slotIndex: 0 })
    expect(await stretchDisabled()).toBe(false)
    await h.choose('noteBehaviour', 'stretch')
    // Stretch skips the loop, so it turns the loop off in the same write.
    expect(h.lastCommit('longNoteMode').payload).toMatchObject({ longNoteMode: 1, loopEnabled: false })
  })

  it('reads lengths off the file, not the bake, on a baked slot', async () => {
    // The engine reports the 125 % bake (60000 smp) with the file's 48000 beside it.
    h.nextAudioInfo = { prepared: true, numSamples: 60000, duration: 1.25, rawNumSamples: 48000 }
    await h.mount([makeSlot({ prepStretch: 1.25 })])
    // Each length says what it is: the file's, the bake's, and the part a note plays.
    expect(h.container.querySelector('[data-field="sourceLengths"]').textContent)
      .toBe('48.00\u2009kHz · File 1.00\u2009s · Baked 1.25\u2009s · Trim 1.25\u2009s')
    await h.view('Playback')
    expect(h.container.textContent).toContain('1.00\u2009s → 1.25\u2009s')
  })

  it('says the bake and the pitch engine run in that order', async () => {
    await h.mount([makeSlot({ prepStretch: 1.5, pitchEngine: 8 })])
    const chain = h.container.querySelector('[data-field="prepChain"]')
    expect(chain.textContent).toBe('Bake → XLETH Mono+')
    expect(chain.getAttribute('data-hint')).toContain('Rubber Band bakes the slot once')
  })

  it('shows when the engine is still analysing the selected slot', async () => {
    await h.mount([makeSlot({ pitchEngine: 8 })])
    window.xleth.timeline.getSlotBakeStatus = async () => ({ pending: [], changed: false, analysing: [0] })
    await act(async () => { await new Promise((r) => setTimeout(r, 300)) })
    await h.settle()
    expect(h.container.querySelector('[data-field="analysing"]')?.textContent).toBe('Analysing…')
    window.xleth.timeline.getSlotBakeStatus = async () => ({ pending: [], changed: false, analysing: [] })
    await act(async () => { await new Promise((r) => setTimeout(r, 300)) })
    await h.settle()
    expect(h.container.querySelector('[data-field="analysing"]')).toBeNull()
  })

  it('Auto runs the engine analysis on the selected slot and remembers its result', async () => {
    await h.mount()
    await h.click(h.container.querySelector('[data-field="autoLoop"]'))
    const call = h.calls.find((c) => c.name === 'autoLoopForSelection')
    expect(call.args).toEqual([7, 0, 48000, 0])
    expect(h.calls.some((c) => c.name === 'loopTelemetry.append')).toBe(true)
    expect(h.container.querySelector('[data-field="autoLoop"]').getAttribute('data-hint')).toContain('3 of 12 candidate spans kept')
  })

  it('the root note commits per slot', async () => {
    await h.mount()
    await h.key(h.slider('Root'), 'ArrowUp')
    expect(h.lastCommit('rootNote').payload).toMatchObject({ rootNote: 61, slotIndex: 0 })
  })

  it('prep algorithm and stretch commit the prep fields', async () => {
    await h.mount()
    await h.key(h.slider('Stretch'), 'ArrowUp')
    expect(h.lastCommit('prepStretch').payload.prepStretch).toBeGreaterThan(1)
  })
})

describe('What the slot plays (file row)', () => {
  it('names the sample, then the file, and labels file length apart from trim length', async () => {
    await h.mount([makeSlot({ smpStart: 4800, smpLength: 24000 })], { name: 'Pitch 83' })
    expect(h.container.querySelector('[data-field="sourceName"]').textContent).toBe('Pitch 83')
    expect(h.container.querySelector('[data-field="sourceFile"]').textContent).toBe('x.wav')
    expect(h.container.querySelector('[data-field="sourceLengths"]').textContent)
      .toBe('48.00\u2009kHz · File 1.00\u2009s · Trim 500\u2009ms')
  })

  it('says when the region audio is a replacement, and which file plays', async () => {
    await h.mount([makeSlot()], {
      name: 'Pitch 83', audioFilePath: 'C:/p/cords.mp3', hasSwappedAudio: true, swappedAudioPath: 'C:/p/swapped/r7_cords_tuned.wav',
    })
    const file = h.container.querySelector('[data-field="sourceFile"]')
    expect(file.textContent).toBe('Replaced: cords_tuned.wav')
    expect(file.getAttribute('data-hint')).toContain('cords.mp3')
    expect(file.getAttribute('data-hint')).toContain('Revert Audio')
  })

  it('refetches when the browser swaps or reverts the region audio (it only announces waveform-invalidate)', async () => {
    await h.mount([makeSlot()])
    expect(h.container.querySelector('[data-field="sourceFile"]').textContent).toBe('x.wav')
    const getRegions = window.xleth.timeline.getRegions
    window.xleth.timeline.getRegions = async () => (await getRegions()).map((r) => ({
      ...r, hasSwappedAudio: true, swappedAudioPath: 'C:/p/swapped/r7_new.wav',
    }))
    const { timelineEvents } = await import('../../../timelineEvents.js')
    await act(async () => {
      timelineEvents.dispatchEvent(new CustomEvent('timeline-waveform-invalidate', { detail: { regionId: 7 } }))
    })
    await h.settle()
    expect(h.container.querySelector('[data-field="sourceFile"]').textContent).toBe('Replaced: new.wav')
  })

  it('the root note says it is set by hand, not detected', async () => {
    await h.mount()
    expect(h.slider('Root').getAttribute('data-hint')).toContain('not detected')
  })
})

describe('Controls that do nothing in the current mode', () => {
  const field = (name) => h.container.querySelector(`[data-field="${name}"]`)

  it('dims the loop controls and leads their hint with the reason while the loop is off', async () => {
    await h.mount()
    for (const f of ['crossfadeSamples', 'loopStart', 'loopEnd', 'loopMode', 'exitLoopOnRelease']) {
      expect(field(f).hasAttribute('data-no-effect'), f).toBe(true)
      expect(field(f).getAttribute('data-hint'), f).toMatch(/^No effect now: Notes, Past the end is not Loop\./)
      // Dimmed, never disabled: it can still be set before the loop is switched on.
      expect(field(f).getAttribute('aria-disabled'), f).toBeNull()
      expect(field(f).disabled, f).not.toBe(true)
    }
    // Trim, fades and declick always act.
    for (const f of ['smpStart', 'smpLength', 'fadeInMs', 'fadeOutMs', 'declickMs']) {
      expect(field(f).hasAttribute('data-no-effect'), f).toBe(false)
    }
  })

  it('lights them when the loop plays; Ping-pong leaves only the crossfade without effect', async () => {
    await h.mount([makeSlot({ loopEnabled: true })])
    for (const f of ['crossfadeSamples', 'loopStart', 'loopEnd', 'loopMode', 'exitLoopOnRelease']) {
      expect(field(f).hasAttribute('data-no-effect'), f).toBe(false)
    }
    await h.choose('loopMode', 1)
    expect(field('crossfadeSamples').getAttribute('data-hint')).toMatch(/^No effect now: Ping-pong/)
    expect(field('loopStart').hasAttribute('data-no-effect')).toBe(false)
  })

  it('the stretch algorithm has no effect until something is baked', async () => {
    await h.mount()
    expect(field('prepAlgorithm').getAttribute('data-hint')).toMatch(/^No effect now: nothing is baked/)
    await h.key(h.slider('Stretch'), 'ArrowUp')
    expect(field('prepAlgorithm').hasAttribute('data-no-effect')).toBe(false)
  })

  it('Playback: legato needs Mono, glide shape needs a glide time, arp settings need the arp', async () => {
    await h.mount()
    await h.view('Playback')
    expect(field('legatoEnabled').getAttribute('data-hint')).toMatch(/^No effect now: legato needs Voicing Mono/)
    expect(field('portamentoCurve').hasAttribute('data-no-effect')).toBe(true)
    expect(field('arpGate').getAttribute('data-hint')).toMatch(/^No effect now: the Arpeggiator is off/)
    // The engine's stored 100 ms is not a glide while portamento is off: the knob reads what plays.
    expect(h.slider('Time').getAttribute('aria-valuenow')).toBe('0')
    await h.choose('monoEnabled', 'mono')
    expect(field('legatoEnabled').hasAttribute('data-no-effect')).toBe(false)
  })
})

describe('Start from', () => {
  it('writes its fields in ONE commit on the selected slot and leaves root, trim and loop points alone', async () => {
    await h.mount([makeSlot({ rootNote: 62, smpStart: 100, smpLength: 2000, loopStart: 300, loopEnd: 900 })])
    const before = h.commits.length
    await h.choose('startFrom', 'vocalSustain')
    expect(h.commits.length).toBe(before + 1)
    expect(h.commits.at(-1).payload).toEqual({
      pitchEngine: 6, loopEnabled: true, longNoteMode: 0, crossfadeEnabled: true, loopMode: 0, exitLoopOnRelease: false,
      slotIndex: 0,
    })
    // Nothing is selected afterwards: it is not a mode.
    expect(h.container.querySelector('[data-field="startFrom"]').textContent).toBe('Start from')
    expect(h.container.querySelector('[data-field="noteBehaviour"]').textContent).toBe('Loop')
    expect(h.slider('Root').getAttribute('aria-valuetext')).toBe('Root, D4')
  })

  it('each choice lists exactly what it sets in its hint', async () => {
    await h.mount()
    await act(async () => { h.container.querySelector('[data-field="startFrom"]').click() })
    const opt = document.querySelector('[role="listbox"] [role="option"][data-value="oneShot"]')
    expect(opt.getAttribute('data-hint')).toContain('Sets Past the end Stop, Key up Ignored (every slot).')
    await act(async () => { h.container.querySelector('[data-field="startFrom"]').click() })
  })
})

describe('Time stretch and the trim', () => {
  it('scales trim and loop points with the stretch, in the same commit', async () => {
    h.nextAudioInfo = { rawNumSamples: 48000 }
    await h.mount([makeSlot({ smpStart: 4800, smpLength: 9600, loopStart: 4800, loopEnd: 9600, crossfadeSamples: 100 })])
    const before = h.commits.length
    // Type 200 %: the playing copy doubles, so every position doubles with it.
    await h.key(h.slider('Stretch'), 'Enter')
    const input = h.container.querySelector('[data-field="prepStretch"] input')
    await act(async () => {
      const set = Object.getOwnPropertyDescriptor(HTMLInputElement.prototype, 'value').set
      set.call(input, '200')
      input.dispatchEvent(new Event('input', { bubbles: true }))
    })
    await h.key(input, 'Enter')
    expect(h.commits.length).toBe(before + 1)
    expect(h.lastCommit('prepStretch').payload).toMatchObject({
      prepStretch: 2, smpStart: 9600, smpLength: 19200, loopStart: 9600, loopEnd: 19200, crossfadeSamples: 200,
    })
  })

  it('leaves an untrimmed slot at "to the end"', async () => {
    h.nextAudioInfo = { rawNumSamples: 48000 }
    await h.mount()
    await h.key(h.slider('Stretch'), 'ArrowUp')
    expect(h.lastCommit('prepStretch').payload).toMatchObject({ smpStart: 0, smpLength: 0, loopStart: 0, loopEnd: 0 })
  })
})

describe('Waveform handles', () => {
  const canvas = () => h.container.querySelector('[data-view="main"] canvas')
  const mouse = (type, x, y, init = {}) => new MouseEvent(type, { bubbles: true, cancelable: true, clientX: x, clientY: y, ...init })
  // jsdom has no layout, and the canvas sizes itself from its host: give the host
  // 800 x 160 at (0, 0), so 48000 samples are 60 per px and the waveform area is
  // 130 px tall under the overview and the ruler (30 px).
  let sized
  beforeEach(() => {
    sized = [
      vi.spyOn(Element.prototype, 'clientWidth', 'get').mockReturnValue(800),
      vi.spyOn(Element.prototype, 'clientHeight', 'get').mockReturnValue(160),
    ]
  })
  afterEach(() => { for (const s of sized) s.mockRestore() })

  it('a drag keeps the grab offset, Shift moves a tenth as far and skips the snap, one commit on release', async () => {
    await h.mount([makeSlot({ smpStart: 4800 })])
    const before = h.commits.length
    await act(async () => { canvas().dispatchEvent(mouse('mousedown', 82, 100)) })
    await act(async () => { window.dispatchEvent(mouse('mousemove', 162, 100)) })
    // Shift goes down at a standstill (the kit's drag law rebases on the move that first sees it).
    await act(async () => { window.dispatchEvent(mouse('mousemove', 162, 100, { shiftKey: true })) })
    await act(async () => { window.dispatchEvent(mouse('mousemove', 262, 100, { shiftKey: true })) })
    await act(async () => { window.dispatchEvent(mouse('mouseup', 262, 100, { shiftKey: true })) })
    await h.settle()
    expect(h.commits.length).toBe(before + 1)
    // 80 px at 60 samples per px, then 100 px at a tenth of that.
    expect(h.lastCommit('smpStart').payload).toMatchObject({ smpStart: 4800 + 4800 + 600, smpLength: 48000 - 10200 })
  })

  it('a click that moves nothing commits nothing', async () => {
    await h.mount([makeSlot({ smpStart: 4800 })])
    const before = h.commits.length
    await act(async () => { canvas().dispatchEvent(mouse('mousedown', 80, 100)) })
    await act(async () => { window.dispatchEvent(mouse('mouseup', 80, 100)) })
    await h.settle()
    expect(h.commits.length).toBe(before)
  })

  it('Ctrl+click and double-click reset one handle; the other end stays', async () => {
    await h.mount([makeSlot({ smpStart: 4800, smpLength: 24000 })])
    await act(async () => { canvas().dispatchEvent(mouse('mousedown', 80, 100, { ctrlKey: true })) })
    await h.settle()
    expect(h.lastCommit('smpStart').payload).toMatchObject({ smpStart: 0, smpLength: 28800 })
    // Trim end now sits at 28800 samples = 480 px.
    await act(async () => { canvas().dispatchEvent(mouse('dblclick', 480, 100)) })
    await h.settle()
    expect(h.lastCommit('smpStart').payload).toMatchObject({ smpStart: 0, smpLength: 0 })
  })

  it('where trim and loop meet, the lower half takes the loop only while the loop plays', async () => {
    // Loop off: the loop end (at the sample end, like the trim end) cannot steal the trim.
    await h.mount([makeSlot()])
    await act(async () => { canvas().dispatchEvent(mouse('mousedown', 800, 150)) })
    await act(async () => { window.dispatchEvent(mouse('mousemove', 700, 150)) })
    await act(async () => { window.dispatchEvent(mouse('mouseup', 700, 150)) })
    await h.settle()
    expect(h.lastCommit('smpLength').payload).toMatchObject({ smpStart: 0, smpLength: 42000 })
    expect(h.lastCommit('loopEnd')).toBeUndefined()
    await h.unmount()

    await h.mount([makeSlot({ loopEnabled: true })])
    await act(async () => { canvas().dispatchEvent(mouse('mousedown', 800, 150)) })
    await act(async () => { window.dispatchEvent(mouse('mousemove', 700, 150)) })
    await act(async () => { window.dispatchEvent(mouse('mouseup', 700, 150)) })
    await h.settle()
    expect(h.lastCommit('loopEnd').payload).toMatchObject({ loopStart: 0, loopEnd: 42000 })
  })
})

describe('Audition bar', () => {
  it('shows the key range in tabular numerals and shifts it by octave', async () => {
    await h.mount()
    const bar = h.container.querySelector('[role="group"][aria-label="Audition"]')
    expect(bar.textContent).toContain('C4–E6')
    await h.key(h.slider('Key octave'), 'ArrowUp')
    expect(bar.textContent).toContain('C5–E7')
    expect(h.slider('Key octave').getAttribute('aria-valuetext')).toBe('Key octave, +1')
  })

  it('auditions from the computer keys at the bar velocity, and plays the root once', async () => {
    await h.mount()
    await h.key(h.slider('Velocity'), 'ArrowDown')
    await act(async () => { window.dispatchEvent(new KeyboardEvent('keydown', { code: 'KeyZ', key: 'z', bubbles: true })) })
    const on = h.calls.find((c) => c.name === 'previewNote')
    expect(on.args[1]).toBe(60)
    expect(on.args[2]).toBeCloseTo(101 / 127)
    // A key has no drawn length: it stands in the Piano Roll's (1/16 until set) at 140 BPM.
    expect(on.args[3]).toBeCloseTo((240 / 960) * 60 / 140)
    await act(async () => { window.dispatchEvent(new KeyboardEvent('keyup', { code: 'KeyZ', key: 'z', bubbles: true })) })
    expect(h.calls.some((c) => c.name === 'previewNoteOff')).toBe(true)
    await h.click(h.container.querySelector('[data-field="playRoot"]'))
    expect(h.calls.filter((c) => c.name === 'previewNote').at(-1).args[1]).toBe(60)
  })

  it('says how long a key plays when a slot stretches to the note, and only then', async () => {
    await h.mount()
    const bar = () => h.container.querySelector('[role="group"][aria-label="Audition"]')
    expect(bar().querySelector('[data-field="stretchKeys"]')).toBeNull()
    await h.unmount()
    await h.mount([makeSlot({ pitchEngine: 8, longNoteMode: 1 })])
    expect(bar().querySelector('[data-field="stretchKeys"]').textContent).toBe('Keys stretch as 1/16')
  })
})
