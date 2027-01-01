'use strict';
//
// The engine's background media reads (engine/src/MediaJobs.h), asked for the way the
// app does (ui/electron-main/media-jobs.js): right answers for good files, and a clean
// refusal, never a crash, a hang or a leftover file, for everything else.
//
//   node test_media_jobs.js [fuzz rounds, default 12]

const assert = require('assert');
const { execFileSync } = require('child_process');
const fs = require('fs');
const net = require('net');
const os = require('os');
const path = require('path');

const FFMPEG = path.resolve(__dirname, '../vendor/ffmpeg/bin/ffmpeg.exe');
if (!fs.existsSync(FFMPEG)) { console.log('SKIP: vendor/ffmpeg/bin/ffmpeg.exe is missing'); process.exit(0); }
process.env.PATH = `${path.resolve(__dirname, 'build/Release')};${process.env.PATH}`;
const addon = require('./build/Release/xleth_native.node');

const worker = require.resolve('../ui/electron-main/worker.js');
require.cache[worker] = { id: worker, filename: worker, loaded: true,
  exports: { callWorker: async (method, args = []) => { if (gone) throw new Error('engine gone'); return addon[method](...args); } } };
let gone = false;
const { mediaJob } = require('../ui/electron-main/media-jobs.js');

const ROUNDS = Number(process.argv[2] || 12);
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'xleth-media-jobs-'));
const file = (name) => path.join(dir, name);
const ffmpeg = (...args) => execFileSync(FFMPEG, ['-hide_banner', '-loglevel', 'error', '-nostdin', '-y', ...args], { maxBuffer: 1 << 28 });
const wavOut = file('out.wav');

// [r, g, b] of one pixel of a base64 JPEG, and its size.
function decode(jpeg) {
  fs.writeFileSync(file('p.jpg'), Buffer.from(jpeg, 'base64'));
  const ppm = ffmpeg('-i', file('p.jpg'), '-f', 'image2pipe', '-c:v', 'ppm', '-');
  const [, w, h] = /^P6\s+(\d+) (\d+)\s+255\s/.exec(ppm.subarray(0, 40).toString('latin1')).map(Number);
  const data = ppm.subarray(ppm.length - w * h * 3);
  return { w, h, at: (x, y) => [...data.subarray((y * w + x) * 3, (y * w + x) * 3 + 3)] };
}
const isColour = (rgb, want) => rgb.every((v, i) => Math.abs(v - want[i]) < 30);
const RED = [255, 0, 0], BLUE = [0, 0, 255], BLACK = [0, 0, 0];

function makeMedia() {
  const halves = 'color=red:size=640x360:rate=25:duration=2[a];color=blue:size=320x360:rate=25:duration=2[b];[a][b]overlay=320,format=yuv420p';
  ffmpeg('-f', 'lavfi', '-i', halves, '-f', 'lavfi', '-i', 'sine=d=2:r=48000', '-c:v', 'libx264', '-c:a', 'aac', file('v.mp4'));
  ffmpeg('-display_rotation', '90', '-i', file('v.mp4'), '-c', 'copy', file('phone.mov'));
  ffmpeg('-i', file('v.mp4'), '-c:v', 'libvpx-vp9', '-deadline', 'realtime', '-c:a', 'libopus', file('v.webm'));
  ffmpeg('-i', file('v.mp4'), '-c', 'copy', file('v.mkv'));
  for (const ext of ['jpg', 'png', 'bmp', 'webp', 'gif']) ffmpeg('-i', file('v.mp4'), '-frames:v', '1', file(`s.${ext}`));
  ffmpeg('-i', file('v.mp4'), '-i', file('s.png'), '-map', '0', '-map', '1', '-c', 'copy', '-disposition:v:1', 'attached_pic', file('cover.mp4'));
  // Every sample says where it is.
  const pcm = Buffer.alloc(30000 * 4);
  for (let i = 0; i < 30000; i++) { pcm.writeInt16LE(i, i * 4); pcm.writeInt16LE(-i, i * 4 + 2); }
  fs.writeFileSync(file('pcm.raw'), pcm);
  ffmpeg('-f', 's16le', '-ar', '44100', '-ac', '2', '-i', file('pcm.raw'), file('a.wav'));
  ffmpeg('-i', file('a.wav'), file('a.mp3'));
}

async function goodFiles() {
  const video = await mediaJob('probe', file('v.mp4'), 6000);
  assert(Math.abs(video.duration - 2) < 0.05, JSON.stringify(video));
  assert.deepStrictEqual(video.audio, { sampleRate: 48000, channels: 1, layout: 'mono' });
  assert.strictEqual((await mediaJob('probe', file('a.wav'), 6000)).audio.layout, 'stereo');
  assert.strictEqual((await mediaJob('probe', file('s.png'), 6000)).duration, undefined);

  const frame = decode((await mediaJob('frame', file('v.mp4'), 20000, { seek: 0.2 })).jpeg);
  assert(frame.w === 320 && frame.h === 180 && isColour(frame.at(40, 90), RED) && isColour(frame.at(280, 90), BLUE), 'frame');
  // Shot on its side: a narrow upright picture on black, first half at the bottom.
  const phone = decode((await mediaJob('frame', file('phone.mov'), 20000, { seek: 0.2 })).jpeg);
  assert(phone.w === 320 && phone.h === 180 && isColour(phone.at(20, 90), BLACK), 'phone frame');
  assert(isColour(phone.at(160, 20), BLUE) && isColour(phone.at(160, 160), RED), 'phone frame is the right way up');
  for (const ext of ['jpg', 'bmp', 'webp']) {
    const still = decode((await mediaJob('still', file(`s.${ext}`), 20000)).jpeg);
    assert(still.w === 320 && still.h === 180 && isColour(still.at(40, 90), RED) && isColour(still.at(280, 90), BLUE), ext);
  }
  const { png } = await mediaJob('cover', file('cover.mp4'), 20000);
  assert(Buffer.from(png, 'base64').equals(fs.readFileSync(file('s.png'))), 'PNG cover art comes back untouched');
  assert.strictEqual((await mediaJob('cover', file('v.mp4'), 20000)).ok, false, 'no cover');

  // 0.1 s from 0.2 s on, to the sample, at the source's rate and channels.
  assert((await mediaJob('audio', file('a.wav'), 60000, { start: 0.2, length: 0.1, output: wavOut })).ok);
  const wav = fs.readFileSync(wavOut), data = wav.subarray(wav.indexOf('data') + 8);
  assert.strictEqual(data.length, 4410 * 4);
  for (const i of [0, 1, 4409]) assert.deepStrictEqual([data.readInt16LE(i * 4), data.readInt16LE(i * 4 + 2)], [8820 + i, -8820 - i]);
  assert((await mediaJob('audio', file('a.wav'), 60000, { output: wavOut })).ok);
  assert.strictEqual(Math.round((await mediaJob('probe', wavOut, 6000)).duration * 44100), 30000, 'no range: all of it');
  fs.rmSync(wavOut);
  console.log('  good files: right answers');
}

// Every kind of job on one path. They may find something in it or not.
async function everyKind(target, n) {
  const output = file(`out-${n}.wav`);
  const results = await Promise.all([
    mediaJob('probe', target, 6000), mediaJob('still', target, 20000), mediaJob('cover', target, 20000),
    mediaJob('frame', target, 20000, { seek: 0.5 }), mediaJob('audio', target, 60000, { start: 0.1, length: 0.3, output }),
  ]);
  for (const r of results) assert(r.ok || (r.error && r.error !== 'timed out'), `${target}: ${JSON.stringify(r)}`);
  assert.strictEqual(fs.existsSync(output), results[4].ok, `${target}: a WAV if and only if it worked`);
  fs.rmSync(output, { force: true });
  return results;
}

async function badFiles() {
  let contacted = false;
  const server = net.createServer((s) => { contacted = true; s.destroy(); });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  fs.writeFileSync(file('empty.mp4'), '');
  fs.writeFileSync(file('text.mp4'), 'this is not a video\n'.repeat(500));
  const nothing = [file('empty.mp4'), file('text.mp4'), file('missing.wav'), dir, '', `http://127.0.0.1:${server.address().port}/a.mp4`];
  for (const [n, target] of nothing.entries())
    for (const r of await everyKind(target, n)) assert.strictEqual(r.ok, false, `${target}: ${JSON.stringify(r)}`);
  assert(!contacted, 'a path that is a URL is not opened');
  server.close();

  // Cut short, and with bytes changed. Seeded, so a failure comes back.
  let seed = 1;
  const random = (n) => { seed = Math.imul(seed ^ (seed >>> 15), 0x2c1b3c6d) + 0x9e3779b9 | 0; return (seed >>> 0) % n; };
  const broken = [];
  for (const name of ['v.mp4', 'v.webm', 'v.mkv', 'a.wav', 'a.mp3', 's.jpg', 's.bmp', 's.webp', 's.gif', 'cover.mp4']) {
    const whole = fs.readFileSync(file(name));
    for (const part of [0.02, 0.3, 0.9]) broken.push([`cut-${part}-${name}`, whole.subarray(0, whole.length * part)]);
    for (let i = 0; i < ROUNDS; i++) {
      const bytes = Buffer.from(whole);
      // Half of the rounds stay in the header, where sizes and counts live.
      const reach = i % 2 ? bytes.length : Math.min(bytes.length, 1500);
      for (let k = 0; k < 1 + random(30); k++) bytes[random(reach)] = random(256);
      broken.push([`hit-${i}-${name}`, bytes]);
    }
  }
  let answered = 0;
  for (let at = 0; at < broken.length; at += 8)
    await Promise.all(broken.slice(at, at + 8).map(async ([name, bytes], k) => {
      fs.writeFileSync(file(name), bytes);
      answered += (await everyKind(file(name), k)).filter((r) => r.ok).length;
      fs.rmSync(file(name));
    }));
  assert(answered > 0, 'damaged files still give what they have');
  console.log(`  bad files: ${nothing.length + broken.length} refused or read, none crashed`);
}

// Pipes nobody writes to: a read that never returns, like a drive that stopped answering.
async function stuckReads() {
  const pipes = Array.from({ length: 6 }, (_, i) => `\\\\.\\pipe\\xleth-stuck-${process.pid}-${i}`);
  for (const pipe of pipes) await new Promise((resolve) => net.createServer(() => {}).listen(pipe, resolve));
  for (let round = 0; round < 2; round++) {          // twice: the threads come back
    const started = Date.now();
    const stuck = pipes.map((pipe) => mediaJob('probe', pipe, 300));
    for (const r of await Promise.all(stuck)) assert.deepStrictEqual(r, { ok: false, error: 'timed out' });
    assert(Date.now() - started < 3000, `took ${Date.now() - started} ms`);
  }
  assert((await mediaJob('probe', file('a.wav'), 6000)).ok, 'works after every thread was stuck');

  const last = mediaJob('probe', pipes[0], 60000);
  await new Promise((resolve) => setTimeout(resolve, 200));
  const started = Date.now();
  addon.shutdown();
  assert(Date.now() - started < 3000, `shutdown took ${Date.now() - started} ms with a read stuck`);
  gone = true;
  assert.deepStrictEqual(await last, { ok: false, error: 'engine gone' }, 'nobody waits for an engine that went away');
  console.log('  stuck reads: end at their limit, and do not hold up a shutdown');
}

(async () => {
  makeMedia();
  await goodFiles();
  await badFiles();
  await stuckReads();
  fs.rmSync(dir, { recursive: true, force: true });
  console.log('PASS test_media_jobs');
  process.exit(0);
})().catch((e) => { console.error('FAIL', e); process.exit(1); });
