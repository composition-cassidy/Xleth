// Cross-format plugin family key (P4, docs/PLUGIN_HOSTING_LOG.md).
//
// The same product shipped as VST3, VST2 and (later) CLAP is one "family":
//
//   familyKey(vendor, name) = norm(vendor) + '::' + norm(name)
//
// norm(), in order:
//   1. NFKD, drop combining marks (the ranges in COMBINING_MARKS), lower-case.
//   2. Split into words on every non-letter/non-digit character.
//   3. Drop trailing format/bitness words while more than one word remains:
//      vst3, vst2, vst, clap, x64, 64bit, and the pair "64" "bit"
//      ("Foo (x64)", "Foo VST3", "Foo 64-bit" -> "foo").
//   4. Vendor only: '.' is removed before the split ("S.A." -> "sa"), then
//      trailing corporate suffixes are dropped the same way.
//   5. Concatenate the remaining words.
//
// THIS MUST STAY IN LOCK-STEP WITH engine/src/audio/PluginIdentity.cpp: the
// engine writes the key into project files, the renderer computes it for the
// library. Both are pinned by the same vectors (familyKey.test.js and
// engine/test/test_plugin_identity.cpp). Change both or neither.
//
// Families are never merged on name alone: two vendors that still differ after
// these rules stay two families (see findVendorNearMisses for the log).

// Explicit ranges (not \p{M}) so the engine can match them exactly.
const COMBINING_MARKS = /[̀-ͯ᪰-᫿᷀-᷿⃐-⃿︠-︯]/g
const NON_ALNUM = /[^\p{L}\p{N}]+/u

const FORMAT_WORDS = new Set(['vst3', 'vst2', 'vst', 'clap', 'x64', '64bit'])
const CORPORATE_WORDS = new Set([
  'llc', 'inc', 'ltd', 'gmbh', 'co', 'corp', 'sa', 'ab', 'oy', 'bv', 'srl', 'pty',
])

function words(value, dropDots) {
  let s = String(value ?? '').normalize('NFKD').replace(COMBINING_MARKS, '')
  if (dropDots) s = s.replace(/\./g, '')
  return s.toLowerCase().split(NON_ALNUM).filter(Boolean)
}

function stripTrailing(w, vendor) {
  for (let changed = true; changed && w.length > 1;) {
    changed = false
    const last = w[w.length - 1]
    if (FORMAT_WORDS.has(last) || (vendor && CORPORATE_WORDS.has(last))) {
      w.pop()
      changed = true
    } else if (w.length > 2 && last === 'bit' && w[w.length - 2] === '64') {
      w.pop()
      w.pop()
      changed = true
    }
  }
  return w
}

export function normaliseName(name) {
  return stripTrailing(words(name, false), false).join('')
}

export function normaliseVendor(vendor) {
  return stripTrailing(words(vendor, true), true).join('')
}

export function familyKey(vendor, name) {
  return `${normaliseVendor(vendor)}::${normaliseName(name)}`
}

// Stock effects are families too, so they can be starred and turn gold.
export const STOCK_FAMILY_PREFIX = 'xleth::'
export function stockFamilyKey(stockId) {
  return `${STOCK_FAMILY_PREFIX}${stockId}`
}
export function isStockFamilyKey(key) {
  return typeof key === 'string' && key.startsWith(STOCK_FAMILY_PREFIX)
}

// Near-misses: the same normalised NAME under different normalised vendors.
// Never auto-merged; reported so a vendor rule can be added deliberately.
// entries: [{ vendor, name }] → [{ name, vendors: [raw vendor strings], keys }]
export function findVendorNearMisses(entries) {
  const byName = new Map()
  for (const e of entries ?? []) {
    const n = normaliseName(e?.name)
    if (!n) continue
    const v = normaliseVendor(e?.vendor)
    let group = byName.get(n)
    if (!group) { group = new Map(); byName.set(n, group) }
    if (!group.has(v)) group.set(v, String(e?.vendor ?? ''))
  }
  const out = []
  for (const [name, vendors] of byName) {
    if (vendors.size < 2) continue
    out.push({
      name,
      vendors: [...vendors.values()],
      keys: [...vendors.keys()].map((v) => `${v}::${name}`),
    })
  }
  return out
}
