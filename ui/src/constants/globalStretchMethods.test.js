import { describe, expect, it } from 'vitest'
import {
  GLOBAL_STRETCH_METHOD_OPTIONS,
  getGlobalStretchMethodLabel,
  sanitizeGlobalStretchMethod,
} from './globalStretchMethods.js'

describe('globalStretchMethods', () => {
  it('exports the canonical stretch method options', () => {
    expect(GLOBAL_STRETCH_METHOD_OPTIONS).toEqual([
      { value: 2, label: 'Rubber Band' },
      { value: 3, label: 'WSOLA' },
      { value: 1, label: 'TD-PSOLA' },
      { value: 5, label: 'WORLD' },
      { value: 4, label: 'Phase Vocoder' },
      { value: 6, label: 'XLETH Mono' },
      { value: 7, label: 'XLETH Speech' },
      { value: 8, label: 'XLETH Mono+' },
      { value: 9, label: 'XLETH Speech+' },
      { value: 10, label: 'XLETH Hybrid' },
      { value: 11, label: 'XLETH Spectral' },
      { value: 12, label: 'XLETH Hybrid+' },
      { value: 13, label: 'XLETH Spectral+' },
    ])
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
