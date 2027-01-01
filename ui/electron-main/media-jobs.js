'use strict';

// Asks the engine to read a media file on one of its background threads
// (engine/src/MediaJobs.h lists the kinds) and waits for the answer.

const { callWorker } = require('./worker');

const POLL_MS = 15;
const waiting = new Map(); // id -> resolve
let lastId = 0;
let polling = false;

async function poll() {
  if (polling) return;
  polling = true;
  try {
    while (waiting.size) {
      await new Promise((resolve) => setTimeout(resolve, POLL_MS));
      for (const { id, ...result } of await callWorker('media_takeFinished')) {
        waiting.get(id)?.(result);
        waiting.delete(id);
      }
    }
  } catch (e) { // the engine is gone, and its jobs with it
    for (const resolve of waiting.values()) resolve({ ok: false, error: e.message });
    waiting.clear();
  } finally {
    polling = false;
  }
}

/** { ok: true, ...result } or { ok: false, error }. Never rejects. The limit does not count time spent queued. */
function mediaJob(kind, path, timeoutMs, options = {}) {
  const id = ++lastId;
  return new Promise((resolve) => {
    waiting.set(id, resolve);
    callWorker('media_start', [{ id, kind, path, timeoutMs, ...options }]).then(poll, (e) => {
      waiting.delete(id);
      resolve({ ok: false, error: e.message });
    });
  });
}

module.exports = { mediaJob };
