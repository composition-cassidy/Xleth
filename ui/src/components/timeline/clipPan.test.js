import { describe, expect, it } from 'vitest'
import { formatClipPan, parseClipPan } from './clipPan.js'

describe('clip pan text', () => {
  it.each([
    [-1, '100% L'], [-0.5, '50% L'], [0, 'C'], [undefined, 'C'], [0.004, 'C'], [0.5, '50% R'], [1, '100% R'],
  ])('%s reads %s', (pan, text) => expect(formatClipPan(pan)).toBe(text))

  it.each([
    ['50% L', -0.5], ['50%R', 0.5], ['30 l', -0.3], ['L 30', -0.3], ['C', 0], ['-25', -0.25], ['250% R', 1], ['loud', null], ['', null],
  ])('"%s" is typed as %s', (text, pan) => expect(parseClipPan(text)).toBe(pan))
})
