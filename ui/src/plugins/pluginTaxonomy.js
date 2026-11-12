// One category taxonomy for stock and third-party effects (P4,
// docs/PLUGIN_HOSTING_LOG.md). The stock catalog (components/mixer/effectCatalog.js)
// takes its category ids and labels from CATEGORIES; third-party plugins are
// sorted into the same ids by categorize().
//
// Category lists are ALWAYS alphabetical inside a category. Usage never
// reorders them (frecency has its own Favorites/Frequent/Recent views).

export const CATEGORIES = Object.freeze([
  { id: 'dynamics', label: 'Dynamics' },
  { id: 'eq-filter', label: 'EQ & Filter' },
  { id: 'distortion', label: 'Distortion' },
  { id: 'modulation', label: 'Modulation' },
  { id: 'delay', label: 'Delay' },
  { id: 'reverb', label: 'Reverb' },
  { id: 'pitch', label: 'Pitch' },
  { id: 'spatial', label: 'Spatial' },
  { id: 'utility', label: 'Utility' },
  { id: 'analysis', label: 'Analysis' },
  { id: 'unsorted', label: 'Unsorted' },
].map(Object.freeze))

export const CATEGORY_IDS = Object.freeze(CATEGORIES.map((c) => c.id))
const LABEL_BY_ID = new Map(CATEGORIES.map((c) => [c.id, c.label]))

export function categoryLabel(id) {
  return LABEL_BY_ID.get(id) ?? LABEL_BY_ID.get('unsorted')
}

export function isCategoryId(id) {
  return LABEL_BY_ID.has(id)
}

// Keyword table, checked in THIS order: the first category with any matching
// token wins, so "Fx|Delay|Distortion" is a delay. Multi-word keywords match
// as whole-word phrases. `verb` is an addition to the spec table: without it
// the required "ValhallaVintageVerb → reverb" name guess cannot match a
// whole word.
export const KEYWORD_TABLE = Object.freeze([
  ['reverb', ['reverb', 'verb']],
  ['delay', ['delay', 'echo']],
  ['pitch', ['pitch', 'pitch shift', 'harmonizer', 'pitch correction', 'tuning']],
  ['distortion', ['distortion', 'saturation', 'overdrive', 'bitcrush', 'lofi', 'amp']],
  ['modulation', ['modulation', 'chorus', 'flanger', 'phaser', 'tremolo', 'vibrato', 'rotary', 'ring']],
  ['dynamics', ['dynamics', 'compressor', 'limiter', 'gate', 'expander', 'transient', 'de-esser']],
  ['eq-filter', ['eq', 'equalizer', 'filter']],
  ['spatial', ['spatial', 'surround', 'panner', 'imager', 'widener', 'stereo-image']],
  ['analysis', ['analyzer', 'meter', 'spectrum', 'analysis']],
  ['utility', ['utility', 'restoration', 'gain', 'tools']],
].map(([id, kws]) => Object.freeze([id, Object.freeze(kws)])))

// Declared-category tokens that say nothing about what a plugin does.
const IGNORED_TOKENS = new Set([
  'fx', 'effect', 'audio-effect', 'instrument', 'stereo', 'mono', 'mastering', 'tools',
])

// Lower-case words joined by single spaces; '-' and every other
// non-alphanumeric separate words, so 'de-esser' and 'De Esser' are equal.
function phrase(s) {
  return String(s ?? '').toLowerCase().split(/[^\p{L}\p{N}]+/u).filter(Boolean).join(' ')
}

const PHRASE_TABLE = KEYWORD_TABLE.map(([id, kws]) => [id, kws.map(phrase)])

function matchPhrases(phrases) {
  if (phrases.length === 0) return null
  const padded = phrases.map((p) => ` ${p} `)
  for (const [id, kws] of PHRASE_TABLE) {
    for (const kw of kws) {
      const needle = ` ${kw} `
      if (padded.some((p) => p.includes(needle))) return id
    }
  }
  return null
}

// rawCategory → token phrases. Splits on | ; , / ; each segment is one
// whitespace-joined phrase ("Pitch Shift"); ignored tokens are dropped.
export function tokeniseCategory(rawCategory) {
  return String(rawCategory ?? '')
    .split(/[|;,/]/)
    .map((seg) => seg.trim().toLowerCase())
    .filter((seg) => seg.length > 0 && !IGNORED_TOKENS.has(seg))
    .map(phrase)
    .filter((p) => p.length > 0)
}

// Plugin name → one phrase, CamelCase split ("ValhallaVintageVerb" →
// "valhalla vintage verb", "EchoBoy" → "echo boy").
export function namePhrase(name) {
  const spaced = String(name ?? '')
    .replace(/(\p{Ll})(\p{Lu})/gu, '$1 $2')
    .replace(/(\p{Lu})(\p{Lu}\p{Ll})/gu, '$1 $2')
  return phrase(spaced)
}

// → { categoryId, source: 'declared' | 'name-guess' | 'none' }
// 'declared': a rawCategory token matched the table. 'name-guess': nothing
// declared matched (typical of VST2, whose JUCE category is "Effect"/"Synth"/…),
// but a whole word of the name did. 'none': unsorted.
// `format` is accepted for the P5 call sites; the rules do not depend on it.
// eslint-disable-next-line no-unused-vars
export function categorize({ rawCategory, name, format } = {}) {
  const declared = matchPhrases(tokeniseCategory(rawCategory))
  if (declared) return { categoryId: declared, source: 'declared' }
  const guessed = matchPhrases([namePhrase(name)].filter(Boolean))
  if (guessed) return { categoryId: guessed, source: 'name-guess' }
  return { categoryId: 'unsorted', source: 'none' }
}
