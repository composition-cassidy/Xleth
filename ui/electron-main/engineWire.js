'use strict';

// The messages xleth-engine.exe reads and writes (engine-host/src/EnginePipe.h and
// WireFormat.h). Each one is
//
//   u32 jsonBytes | u32 binaryBytes | json | binary
//
// JSON has no undefined, NaN, infinity or bytes, so those travel as objects with a
// "$xlethType" key. Used by nativeEngine.js and by bridge/native_host_shim.js.

const TYPE = '$xlethType';
const HEADER_BYTES = 8;
const PROTOCOL_VERSION = 1;
// As in EnginePipe.h: more than this is not a message.
const MAX_MESSAGE_BYTES = 2 ** 30;

function encode(message) {
  const parts = [];
  let at = 0;
  const bytes = (type, view) => {
    parts.push(view);
    const marker = { [TYPE]: type, at, byteLength: view.byteLength };
    at += view.byteLength;
    return marker;
  };
  // The same types napiToJson() in bridge/src/XlethAddon.cpp accepts.
  const pack = (value) => {
    switch (typeof value) {
      case 'undefined': return { [TYPE]: 'undefined' };
      case 'number': return Number.isFinite(value) ? value : { [TYPE]: 'number', value: String(value) };
      // A lone surrogate (a legal Windows file name) has no UTF-8 form.
      case 'string': return value.toWellFormed();
      case 'boolean': return value;
      case 'object': break;
      default: throw new TypeError(`cannot send a ${typeof value} to the engine`);
    }
    if (value === null) return null;
    if (Array.isArray(value)) return Array.from(value, pack);
    if (value instanceof ArrayBuffer) return bytes('ArrayBuffer', new Uint8Array(value));
    if (ArrayBuffer.isView(value)) {
      const type = Buffer.isBuffer(value) ? 'Buffer' : value instanceof Float32Array ? 'Float32Array' : 'Uint8Array';
      return bytes(type, new Uint8Array(value.buffer, value.byteOffset, value.byteLength));
    }
    const out = {};
    for (const key of Object.keys(value)) if (key !== TYPE) out[key] = pack(value[key]);
    return out;
  };

  const { a, ...rest } = message;
  const json = Buffer.from(JSON.stringify(a === undefined ? rest : { ...rest, a: pack(a) }));
  const header = Buffer.alloc(HEADER_BYTES);
  header.writeUInt32LE(json.length, 0);
  header.writeUInt32LE(at, 4);
  return Buffer.concat([header, json, ...parts]);
}

// Total size of the message a header announces.
function messageBytes(header) {
  const size = header.readUInt32LE(0) + header.readUInt32LE(4);
  if (size > MAX_MESSAGE_BYTES) throw new Error('the engine sent something that is not a message');
  return HEADER_BYTES + size;
}

// `whole` is one complete message, header included.
function decode(whole) {
  const jsonEnd = HEADER_BYTES + whole.readUInt32LE(0);
  const message = JSON.parse(whole.toString('utf8', HEADER_BYTES, jsonEnd));
  if (message.x) {
    delete message.x;
    const value = message.ev ? 'd' : 'r';
    message[value] = unpack(message[value], whole.subarray(jsonEnd));
  }
  return message;
}

function unpack(value, binary) {
  if (value === null || typeof value !== 'object') return value;
  const type = value[TYPE];
  if (type === undefined) {
    for (const key of Object.keys(value)) value[key] = unpack(value[key], binary);
    return value;
  }
  if (type === 'undefined') return undefined;
  if (type === 'number') return Number(value.value);
  // A copy: typed arrays need their own alignment, and `whole` can then be freed.
  const copy = Uint8Array.from(binary.subarray(value.at, value.at + value.byteLength)).buffer;
  if (type === 'Buffer') return Buffer.from(copy);
  if (type === 'ArrayBuffer') return copy;
  if (type === 'Float32Array') return new Float32Array(copy);
  return new Uint8Array(copy);
}

// Puts messages back together from however the pipe happened to split them.
class MessageReader {
  constructor(onMessage) {
    this.onMessage = onMessage;
    this.chunks = [];
    this.have = 0;
    this.need = HEADER_BYTES;
    this.inHeader = true;
  }

  push(chunk) {
    this.chunks.push(chunk);
    this.have += chunk.length;
    while (this.have >= this.need) {
      const all = this.chunks.length === 1 ? this.chunks[0] : Buffer.concat(this.chunks);
      if (this.inHeader) {
        this.chunks = [all];
        this.need = messageBytes(all);
        this.inHeader = false;
        continue;
      }
      const rest = all.subarray(this.need);
      const message = decode(all.subarray(0, this.need));
      this.chunks = rest.length ? [rest] : [];
      this.have = rest.length;
      this.need = HEADER_BYTES;
      this.inHeader = true;
      this.onMessage(message);
    }
  }
}

module.exports = { PROTOCOL_VERSION, HEADER_BYTES, encode, decode, messageBytes, MessageReader };
