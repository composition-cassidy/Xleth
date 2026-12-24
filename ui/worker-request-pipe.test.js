import { describe, expect, it } from 'vitest'
import { PassThrough } from 'node:stream'
import { createRequire } from 'node:module'

const { writeRequest, readRequests } = createRequire(import.meta.url)('./worker-request-pipe.js')
const settle = () => new Promise((resolve) => setTimeout(resolve, 20))

function roundTrip(messages, rechunk) {
  const out = new PassThrough()
  const written = []
  out.on('data', (c) => written.push(c))
  for (const m of messages) writeRequest(out, m)
  const input = new PassThrough()
  const got = []
  readRequests(input, (m) => got.push(m))
  return settle().then(() => {
    for (const c of rechunk(Buffer.concat(written))) input.write(c)
    return settle()
  }).then(() => got)
}

const messages = [
  { id: 1, method: 'initialize', args: [] },
  { id: 2, method: 'x', args: [1.5, 'é𝄞', null, undefined, new Float32Array([1, 2]), Buffer.from('hey')] },
  { id: 3, method: 'big', args: [new Uint8Array(300000).fill(7)] },
]

describe('worker request pipe', () => {
  it('delivers messages in order however the bytes are split', async () => {
    for (const size of [1 << 20, 65536, 4099]) {
      const got = await roundTrip(messages, (b) => {
        const parts = []
        for (let i = 0; i < b.length; i += size) parts.push(b.subarray(i, i + size))
        return parts
      })
      expect(got).toEqual(messages)
    }
  })

  it('survives a split inside the length header', async () => {
    const got = await roundTrip(messages.slice(0, 1), (b) => [b.subarray(0, 2), b.subarray(2, 5), b.subarray(5)])
    expect(got).toEqual(messages.slice(0, 1))
  })

  it('reads the serialization format of a newer V8', async () => {
    const got = await roundTrip(messages.slice(0, 2), (b) => {
      const newer = Buffer.from(b)
      newer[5] = 16                                  // version byte of the first message
      newer[4 + newer.readUInt32LE(0) + 5] = 16      // and of the second
      return [newer]
    })
    expect(got).toEqual(messages.slice(0, 2))
  })
})
