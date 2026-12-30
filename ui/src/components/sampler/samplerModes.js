// What each sampler setting does in each mode, as the engine plays it
// (engine/src/audio/Sampler.cpp, processVoice and fireNoteOff). Pure: no React,
// no DOM. The views read it to say which controls do nothing right now and why;
// the tests pin it against the engine's rules.

// Live pitch engine per slot (engine Sampler::setSlotVoiceEngine). 0 is the
// classic resampler; 6..13 are the XLETH engines, played per note.
export const PITCH_ENGINES = [
  { value: 8, label: 'XLETH Mono+', hint: 'Mono, cleaner: grains morph cycle to cycle, breaths pass through', group: 'XLETH V2' },
  { value: 9, label: 'XLETH Speech+', hint: 'Speech, cleaner: smooth blends, attacks kept', group: 'XLETH V2' },
  { value: 12, label: 'XLETH Hybrid+', hint: 'Hybrid, cleaner: sharp attacks on time, no phasiness. Uses the most CPU', group: 'XLETH V2' },
  { value: 13, label: 'XLETH Spectral+', hint: 'Spectral, cleaner: sharp attacks on time, no phasiness', group: 'XLETH V2' },
  { value: 6, label: 'XLETH Mono', hint: 'Keeps speed and formants. For one voice at a time', group: 'XLETH V1' },
  { value: 7, label: 'XLETH Speech', hint: 'Keeps speed; formants move with pitch. Copes with chords and noise', group: 'XLETH V1' },
  { value: 10, label: 'XLETH Hybrid', hint: 'Keeps speed; formants move with pitch. Smooth lows, crisp highs. Any sample', group: 'XLETH V1' },
  { value: 11, label: 'XLETH Spectral', hint: 'Keeps speed; formants move with pitch. Smooth on chords and pads, softens attacks', group: 'XLETH V1' },
  { value: 0, label: 'Resample', hint: 'Classic: higher notes play faster and shorter, formants move', group: 'Classic' },
]

// SampleLoopMode: 0 = Forward, 1 = Ping-pong, 2 = Reverse.
export const LOOP_MODES = [
  { value: 0, label: 'Forward', hint: 'Loop plays start to end, then jumps back' },
  { value: 1, label: 'Ping-pong', hint: 'Loop plays forward, then backward' },
  { value: 2, label: 'Reverse', hint: 'Loop plays end to start' },
]

// ── What a note does past the end of the trim: ONE per-slot answer ────────────
// Stored as two engine fields: loopEnabled, and longNoteMode (1 = stretch to the
// note, XLETH engines only). The engine stretches only when the slot has a voice
// engine, so a slot on Resample reads as Stop or Loop whatever longNoteMode says.
export function noteBehaviour(s) {
  if (s?.longNoteMode === 1 && s?.pitchEngine) return 'stretch'
  return s?.loopEnabled ? 'loop' : 'stop'
}
export function noteBehaviourPatch(mode) {
  if (mode === 'stretch') return { longNoteMode: 1, loopEnabled: false }
  return { longNoteMode: 0, loopEnabled: mode === 'loop' }
}

// ── Does the loop play? ───────────────────────────────────────────────────────
// Engine: useLoop = crossfadeEnabled && loopEnabled && loopEnd > loopStart, and
// never while the slot stretches to the note. `reason` is why it does not.
export function loopState(s, numSamples = 0) {
  if (noteBehaviour(s) !== 'loop') return { plays: false, reason: 'Notes, Past the end is not Loop' }
  if (!s.crossfadeEnabled) return { plays: false, reason: 'Notes, Key up is Ignored, which turns every loop off' }
  const end = s.loopEnd > 0 ? (numSamples > 0 ? Math.min(s.loopEnd, numSamples) : s.loopEnd) : numSamples
  // An unknown length (0) with loopEnd "to the end" cannot be judged: say it plays.
  if ((s.loopEnd > 0 || numSamples > 0) && (s.loopStart || 0) >= end) {
    return { plays: false, reason: 'Loop Start is at or past Loop End' }
  }
  return { plays: true, reason: '' }
}

// A slot gets a stream only when it is heard (Sampler.cpp: solo wins over mute).
const heard = (sl, slots) => (slots.some((x) => x?.solo) ? !!sl?.solo : !sl?.mute)

/**
 * Controls that do nothing right now: { [data-field]: why }. A field that is
 * absent works. `slots` is the whole slot list (exit-on-release is a per-note
 * rule across layers); `prepBypassed` is "100 % stretch and 0 ct shift".
 */
export function noEffectReasons(s, { slots = [], slotIndex = 0, numSamples = 0, prepBypassed = false } = {}) {
  const out = {}
  const loop = loopState(s, numSamples)
  if (!loop.plays) {
    const why = `No effect now: ${loop.reason}.`
    for (const f of ['crossfadeSamples', 'loopStart', 'loopEnd', 'loopMode', 'exitLoopOnRelease']) out[f] = why
    // The loop points are what is wrong, so they stay lit.
    if (loop.reason.startsWith('Loop Start')) { delete out.loopStart; delete out.loopEnd }
  } else {
    if ((s.loopMode ?? 0) === 1) {
      out.crossfadeSamples = 'No effect now: Ping-pong turns around at the loop ends, so it has no seam to crossfade.'
    }
    if (s.exitLoopOnRelease) {
      // armExitLoopTail: a note leaves its loop only when EVERY looping layer opted in.
      const keeper = slots.findIndex((sl, i) => i !== slotIndex && heard(sl, slots) && sl?.loopEnabled
        && !sl.exitLoopOnRelease && (!(sl.loopEnd > 0) || sl.loopEnd > (sl.loopStart || 0)))
      if (keeper >= 0) {
        out.exitLoopOnRelease = `No effect now: slot ${keeper + 1} keeps looping, and a note only exits its loop when every looping slot is set to Exit loop.`
      }
    }
  }
  if (prepBypassed) out.prepAlgorithm = 'No effect now: nothing is baked at 100 % stretch and 0 ct shift.'

  // Playback view (region level).
  if (!s.monoEnabled) out.legatoEnabled = 'No effect now: legato needs Voicing Mono.'
  if (!s.portamentoEnabled || !(s.portamentoTimeMs > 0)) {
    out.portamentoCurve = out.portamentoMode = 'No effect now: Glide Time is 0 ms, so nothing glides.'
  }
  if (!s.arpEnabled) {
    for (const f of ['arpRange', 'arpDirection', 'arpTempoSync', 'arpDivision', 'arpFreeTimeMs', 'arpGate']) {
      out[f] = 'No effect now: the Arpeggiator is off.'
    }
  }
  return out
}

/** Kit props for a control: its hint, led by the reason when it does nothing, and the dim hook. */
export function effectProps(reasons, field, hint) {
  const why = reasons?.[field]
  return why ? { hint: `${why} ${hint}`, 'data-no-effect': '' } : { hint }
}

// ── Starting configurations ───────────────────────────────────────────────────
// A starting configuration is a handful of existing settings applied in one
// commit (one Ctrl+Z). Nothing remembers which one was picked, and none touches
// the root note, tune, trim or loop points. `fields(settings)` is exactly what
// is written; describeStartFrom() prints it, so the hint cannot drift from it.
const monoEngine = (s) => (s?.pitchEngine === 6 || s?.pitchEngine === 8 ? s.pitchEngine : 6)
const voiceEngine = (s) => s?.pitchEngine || 6
const LOOPING = { loopEnabled: true, longNoteMode: 0, crossfadeEnabled: true }
const STOPPING = { loopEnabled: false, longNoteMode: 0 }

export const START_FROM = [
  {
    id: 'oneShot', label: 'One-shot',
    what: 'A key plays the trim once, to its end; pattern notes still stop at their drawn length.',
    fields: () => ({ ...STOPPING, crossfadeEnabled: false }),
  },
  {
    id: 'percussion', label: 'Percussion',
    what: 'Drum hits: classic resampling, no fade-in, a key plays the trim once.',
    fields: () => ({ pitchEngine: 0, ...STOPPING, crossfadeEnabled: false, fadeInMs: 0 }),
  },
  {
    id: 'vocalSustain', label: 'Vocal sustain',
    what: 'A sung vowel held for the length of the note, at the sample\'s own speed and formants. Place the loop with Auto or the loop flags.',
    fields: (s) => ({ pitchEngine: monoEngine(s), ...LOOPING, loopMode: 0, exitLoopOnRelease: false }),
  },
  {
    id: 'instrument', label: 'Pitched instrument',
    what: 'A looped instrument sample, pitched by playing it faster or slower.',
    fields: () => ({ pitchEngine: 0, ...LOOPING, loopMode: 0, exitLoopOnRelease: false }),
  },
  {
    id: 'loopRelease', label: 'Loop until release',
    what: 'Loops while the note is held; on release it finishes the pass and plays on to the end of the trim.',
    fields: () => ({ ...LOOPING, exitLoopOnRelease: true }),
  },
  {
    id: 'stretch', label: 'Stretch to note',
    what: 'A note longer than the sample slows it to fit, with no loop. Keeps the XLETH engine the slot has.',
    fields: (s) => ({ pitchEngine: voiceEngine(s), longNoteMode: 1, loopEnabled: false }),
  },
  {
    id: 'speech', label: 'Speech, formants kept',
    what: 'Words keep their speed and formants at every pitch; a note stops at the end of the trim.',
    fields: (s) => ({ pitchEngine: monoEngine(s), ...STOPPING }),
  },
]

export function startFromFields(id, settings) {
  return START_FROM.find((p) => p.id === id)?.fields(settings) ?? null
}

/** The Select options for the current settings: each hint says what it is for and exactly what it writes. */
export function startFromOptions(settings) {
  return START_FROM.map((p) => ({ value: p.id, label: p.label, hint: `${p.what} ${describeStartFrom(p.fields(settings))}` }))
}

/** The fields a starting configuration writes, in the panel's own words. */
export function describeStartFrom(fields) {
  const f = fields || {}
  const parts = []
  if ('pitchEngine' in f) parts.push(`Engine ${PITCH_ENGINES.find((e) => e.value === f.pitchEngine)?.label ?? f.pitchEngine}`)
  if ('loopEnabled' in f) parts.push(`Past the end ${{ stop: 'Stop', loop: 'Loop', stretch: 'Stretch' }[noteBehaviour({ ...f, pitchEngine: f.pitchEngine ?? 6 })]}`)
  if ('crossfadeEnabled' in f) parts.push(`Key up ${f.crossfadeEnabled ? 'Stops note' : 'Ignored'} (every slot)`)
  if ('loopMode' in f) parts.push(`Direction ${LOOP_MODES.find((m) => m.value === f.loopMode)?.label ?? f.loopMode}`)
  if ('exitLoopOnRelease' in f) parts.push(`On release ${f.exitLoopOnRelease ? 'Exit loop' : 'Keep looping'}`)
  if ('fadeInMs' in f) parts.push(`Fade in ${f.fadeInMs} ms`)
  return `Sets ${parts.join(', ')}. Root, tune, trim and loop points are not touched. One Ctrl+Z undoes it.`
}

// ── What audio a slot plays ───────────────────────────────────────────────────
const baseName = (p) => String(p || '').split(/[\\/]/).pop() || ''

/**
 * Slot 1 plays the region's audio, or its replacement (Replace… / Swap Audio:
 * region.hasSwappedAudio, stored in swapped/ as r<regionId>_<file>). Slots 2..8
 * play their own file. `path` is what getRegionAudioInfo reported.
 */
export function slotSource(region, slotIndex, path) {
  if (slotIndex === 0 && region?.hasSwappedAudio && region.swappedAudioPath) {
    return {
      file: baseName(region.swappedAudioPath).replace(/^r\d+_/, ''),
      path: region.swappedAudioPath,
      replaced: true,
      original: baseName(region.audioFilePath),
    }
  }
  return { file: baseName(path), path: path || '', replaced: false, original: '' }
}
