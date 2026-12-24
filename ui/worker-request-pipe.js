'use strict';

// Requests from Electron to the engine worker, over a pipe of their own (Linux).
//
// Electron's V8 is newer than Node's: from Electron 43 on it stamps the messages of
// child_process' 'advanced' serialization with format 16, which Node up to 26 rejects
// ("invalid or unsupported version"). Windows ships a matching pair of runtimes. The
// two formats only differ for buffers of 4 GB and up (16 writes the full length, the
// bytes below that are the same), so the reader here takes 16 as 15. Node decodes its
// own channel in native code, where nothing can be adjusted. Replies need no detour:
// Electron reads the older format.
//
// Framing: uint32 little endian length, then v8.serialize() output.

const v8 = require('v8');

const REQUEST_FD = 4;   // after stdin, stdout, stderr and the fork IPC channel
const HEADER = 4;
const NODE_FORMAT = v8.serialize(null)[1];

function writeRequest(stream, message) {
  const body = v8.serialize(message);
  const header = Buffer.allocUnsafe(HEADER);
  header.writeUInt32LE(body.length);
  stream.cork();
  stream.write(header);
  stream.write(body);
  stream.uncork();
}

function decode(body) {
  if (body[0] === 0xFF && body[1] === 16 && NODE_FORMAT === 15) body[1] = 15;
  return v8.deserialize(body);
}

function readRequests(stream, onMessage) {
  let chunks = [];
  let size = 0;
  stream.on('data', (chunk) => {
    chunks.push(chunk);
    size += chunk.length;
    if (size < HEADER) return;
    // Join only once a message is complete: a large one arrives in many chunks.
    if (chunks[0].length < HEADER) chunks = [Buffer.concat(chunks)];
    if (size < HEADER + chunks[0].readUInt32LE(0)) return;

    let data = chunks.length === 1 ? chunks[0] : Buffer.concat(chunks);
    const bodies = [];
    while (data.length >= HEADER) {
      const end = HEADER + data.readUInt32LE(0);
      if (data.length < end) break;
      bodies.push(data.subarray(HEADER, end));
      data = data.subarray(end);
    }
    chunks = data.length ? [data] : [];
    size = data.length;
    // One turn of the event loop each, as with process.on('message').
    for (const body of bodies) setImmediate(() => onMessage(decode(body)));
  });
}

module.exports = { REQUEST_FD, writeRequest, readRequests };
