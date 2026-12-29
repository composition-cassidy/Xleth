const GLOBAL_STRETCH_METHOD_LABELS = {
  1: 'TD-PSOLA',
  2: 'Rubber Band',
  3: 'WSOLA',
  4: 'Phase Vocoder',
  5: 'WORLD',
  6: 'XLETH Mono',
  7: 'XLETH Speech',
  8: 'XLETH Mono+',
  9: 'XLETH Speech+',
  10: 'XLETH Hybrid',
  11: 'XLETH Spectral',
  12: 'XLETH Hybrid+',
  13: 'XLETH Spectral+',
}

export const GLOBAL_STRETCH_METHOD_OPTIONS = [
  2,
  3,
  1,
  5,
  4,
  6,
  7,
  8,
  9,
  10,
  11,
  12,
  13,
].map(value => ({
  value,
  label: GLOBAL_STRETCH_METHOD_LABELS[value],
}))

export function sanitizeGlobalStretchMethod(value) {
  const numericValue = Number(value)
  return Number.isInteger(numericValue) && GLOBAL_STRETCH_METHOD_LABELS[numericValue]
    ? numericValue
    : 1
}

export function getGlobalStretchMethodLabel(value) {
  return GLOBAL_STRETCH_METHOD_LABELS[sanitizeGlobalStretchMethod(value)] || 'TD-PSOLA'
}
