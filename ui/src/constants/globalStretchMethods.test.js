import { describe, expect, it } from 'vitest'
import {
  GLOBAL_STRETCH_METHOD_OPTIONS,
  getGlobalStretchMethodLabel,
  sanitizeGlobalStretchMethod,
} from './globalStretchMethods.js'

describe('globalStretchMethods', () => {
  it('exports the canonical stretch method options', () => {
    expect(GLOBAL_STRETCH_METHOD_OPTIONS.map(o => `${o.group}: ${o.label}`)).toEqual([
      'XLETH V2: XLETH Mono+', 'XLETH V2: XLETH Speech+', 'XLETH V2: XLETH Hybrid+', 'XLETH V2: XLETH Spectral+',
      'XLETH V1: XLETH Mono', 'XLETH V1: XLETH Speech', 'XLETH V1: XLETH Hybrid', 'XLETH V1: XLETH Spectral',
      'Open-source: Rubber Band', 'Open-source: WSOLA', 'Open-source: TD-PSOLA', 'Open-source: WORLD', 'Open-source: Phase Vocoder',
    ])
    expect(GLOBAL_STRETCH_METHOD_OPTIONS.map(o => o.value)).toEqual([8, 9, 12, 13, 6, 7, 10, 11, 2, 3, 1, 5, 4])
  })

  it('returns the expected label for each method value', () => {
    expect(getGlobalStretchMethodLabel(1)).toBe('TD-PSOLA')
    expect(getGlobalStretchMethodLabel(2)).toBe('Rubber Band')
    expect(getGlobalStretchMethodLabel(3)).toBe('WSOLA')
    expect(getGlobalStretchMethodLabel(4)).toBe('Phase Vocoder')
    expect(getGlobalStretchMethodLabel(5)).toBe('WORLD')
    expect(getGlobalStretchMethodLabel(6)).toBe('XLETH Mono')
    expect(getGlobalStretchMethodLabel(7)).toBe('XLETH Speech')
    expect(getGlobalStretchMethodLabel(8)).toBe('XLETH Mono+')
    expect(getGlobalStretchMethodLabel(9)).toBe('XLETH Speech+')
    expect(getGlobalStretchMethodLabel(10)).toBe('XLETH Hybrid')
    expect(getGlobalStretchMethodLabel(11)).toBe('XLETH Spectral')
    expect(getGlobalStretchMethodLabel(12)).toBe('XLETH Hybrid+')
    expect(getGlobalStretchMethodLabel(13)).toBe('XLETH Spectral+')
  })

  it('sanitizes invalid values back to TD-PSOLA', () => {
    expect(sanitizeGlobalStretchMethod(0)).toBe(1)
    expect(sanitizeGlobalStretchMethod(13)).toBe(13)
    expect(sanitizeGlobalStretchMethod(14)).toBe(1)
    expect(sanitizeGlobalStretchMethod('bad')).toBe(1)
    expect(sanitizeGlobalStretchMethod(null)).toBe(1)
    expect(sanitizeGlobalStretchMethod(undefined)).toBe(1)
    expect(getGlobalStretchMethodLabel(999)).toBe('TD-PSOLA')
  })
})
