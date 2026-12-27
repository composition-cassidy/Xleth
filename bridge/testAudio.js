'use strict';
//
// bridge/testAudio.js - audio the contract tests generate for themselves, in
// plain JS so it needs neither FFmpeg nor a file from someone's PC.
//

const fs = require('fs');
const os = require('os');
const path = require('path');

// A folder of its own per process, removed when the test exits.
let dir = null;
function tempFile(name) {
  if (!dir) {
    dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth_test_audio_'));
    process.on('exit', () => {
      try { fs.rmSync(dir, { recursive: true, force: true }); } catch (_) { /* still open */ }
    });
  }
  return path.join(dir, name);
}

/** 16-bit PCM WAV from one array of -1..1 samples per channel. Returns its path. */
function writeWav(name, sampleRate, channels) {
  const frames = channels[0].length;
  const align = channels.length * 2;
  const buf = Buffer.alloc(44 + frames * align);
  buf.write('RIFF', 0); buf.writeUInt32LE(36 + frames * align, 4); buf.write('WAVE', 8);
  buf.write('fmt ', 12); buf.writeUInt32LE(16, 16); buf.writeUInt16LE(1, 20);
  buf.writeUInt16LE(channels.length, 22); buf.writeUInt32LE(sampleRate, 24);
  buf.writeUInt32LE(sampleRate * align, 28); buf.writeUInt16LE(align, 32); buf.writeUInt16LE(16, 34);
  buf.write('data', 36); buf.writeUInt32LE(frames * align, 40);
  for (let i = 0; i < frames; i += 1) {
    channels.forEach((ch, c) => {
      buf.writeInt16LE(Math.round(Math.max(-1, Math.min(1, ch[i])) * 32767), 44 + i * align + c * 2);
    });
  }
  const file = tempFile(name);
  fs.writeFileSync(file, buf);
  return file;
}

/**
 * A 4 s stereo C major chord: held for 1.75 s, then ringing out. It is tuned
 * 4:5:6:8, every partial a multiple of 33 Hz, so the held part repeats every
 * 30 ms and a polled peak meter reads the same level whenever it looks.
 * The channels differ in phase, so there is side signal to measure.
 */
function writeChordWav(name = 'chord.wav') {
  const sr = 44100;
  const left = new Float64Array(sr * 4);
  const right = new Float64Array(sr * 4);
  [132, 165, 198, 264].forEach((f0, note) => {
    for (let k = 1; k <= 12; k += 1) {
      const w = (2 * Math.PI * f0 * k) / sr;
      const shift = 0.7 * (note + 1) + 0.4 * k;
      for (let i = 0; i < left.length; i += 1) {
        left[i] += Math.sin(w * i) / k;
        right[i] += Math.sin(w * i + shift) / k;
      }
    }
  });
  const gain = 0.7 / Math.max(...[left, right].map((ch) => ch.reduce((m, v) => Math.max(m, Math.abs(v)), 0)));
  for (let i = 0; i < left.length; i += 1) {
    const t = i / sr;
    const env = gain * Math.min(1, t / 0.005) * (t < 1.75 ? 1 : Math.exp(-(t - 1.75) / 0.4));
    left[i] *= env;
    right[i] *= env;
  }
  return writeWav(name, sr, [left, right]);
}

module.exports = { writeWav, writeChordWav };
