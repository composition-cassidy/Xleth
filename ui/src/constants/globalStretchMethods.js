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

// Every stretch menu shows this order: the newest engines first.
export const GLOBAL_STRETCH_METHOD_OPTIONS = [
  ['XLETH V2', [8, 9, 12, 13]],
  ['XLETH V1', [6, 7, 10, 11]],
  ['Open-source', [2, 3, 1, 5, 4]],
].flatMap(([group, values]) => values.map(value => ({
  value,
  label: GLOBAL_STRETCH_METHOD_LABELS[value],
  group,
})))

export function sanitizeGlobalStretchMethod(value) {
  const numericValue = Number(value)
  return Number.isInteger(numericValue) && GLOBAL_STRETCH_METHOD_LABELS[numericValue]
    ? numericValue
    : 1
}

export function getGlobalStretchMethodLabel(value) {
  return GLOBAL_STRETCH_METHOD_LABELS[sanitizeGlobalStretchMethod(value)] || 'TD-PSOLA'
}
