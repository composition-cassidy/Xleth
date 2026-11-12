// Usage-based frecency and the "gold" tier (P4, docs/PLUGIN_HOSTING_LOG.md).
//
// On each KEPT use:   score = score * 0.5 ** (Δdays / halfLifeDays) + 1
// Current score:      the same decay applied up to "now".
//
// A kept use is an insert that survives keptAfterMs, or that is still present
// when the project is saved, whichever comes first — once per insert
// (keptUseTracker.js). The write itself happens in Electron main
// (electron-main/pluginLibrary.js applies the same formula; its test pins it to
// these constants).
//
// Tiers (ranked by current score):
//   gold      top goldTopN with score ≥ goldMinScore; ranks 1–3 get goldRank.
//             The threshold keeps a new user's single use from turning gold.
//   frequent  top frequentTopN with score ≥ 1.
//   recent    top recentTopN by lastUsedAt.

export const FRECENCY = Object.freeze({
  halfLifeDays: 14,
  keptAfterMs: 20000,
  goldTopN: 8,
  goldMinScore: 2.5,
  frequentTopN: 12,
  recentTopN: 10,
})

export const DAY_MS = 24 * 60 * 60 * 1000

// Decays `score` from `fromMs` to `toMs`. Never grows a score (toMs < fromMs →
// no decay).
export function decayScore(score, fromMs, toMs, halfLifeDays = FRECENCY.halfLifeDays) {
  const s = Number.isFinite(score) && score > 0 ? score : 0
  if (s === 0) return 0
  const dt = Number(toMs) - Number(fromMs)
  if (!Number.isFinite(dt) || dt <= 0 || !(Number(fromMs) > 0)) return s
  return s * 0.5 ** (dt / DAY_MS / halfLifeDays)
}

// frecency: { score, updatedAt } → the record after one kept use at ts.
export function applyKeptUse(frecency, ts, halfLifeDays = FRECENCY.halfLifeDays) {
  const score = Number(frecency?.score) || 0
  const updatedAt = Number(frecency?.updatedAt) || 0
  const decayed = decayScore(score, updatedAt, ts, halfLifeDays)
  return { score: decayed + 1, updatedAt: Math.max(updatedAt, Number(ts) || 0) }
}

export function currentScore(frecency, now = Date.now(), halfLifeDays = FRECENCY.halfLifeDays) {
  return decayScore(Number(frecency?.score) || 0, Number(frecency?.updatedAt) || 0, now, halfLifeDays)
}

// rows: [{ familyKey, score, lastUsedAt, displayName? }] (score = CURRENT score)
// → { tiers: Map<familyKey, { tier: 'gold', goldRank: 1|2|3|null }>,
//     frequent: familyKey[], recent: familyKey[] }
// Ties on score break by lastUsedAt (newer first), then familyKey, so the
// result is deterministic.
export function rankFrecency(rows, constants = FRECENCY) {
  const list = (rows ?? []).filter((r) => r && typeof r.familyKey === 'string')
  const byScore = list
    .filter((r) => r.score > 0)
    .sort((a, b) => (b.score - a.score)
      || ((b.lastUsedAt || 0) - (a.lastUsedAt || 0))
      || (a.familyKey < b.familyKey ? -1 : a.familyKey > b.familyKey ? 1 : 0))

  const tiers = new Map()
  byScore
    .filter((r) => r.score >= constants.goldMinScore)
    .slice(0, constants.goldTopN)
    .forEach((r, i) => tiers.set(r.familyKey, { tier: 'gold', goldRank: i < 3 ? i + 1 : null }))

  const frequent = byScore
    .filter((r) => r.score >= 1)
    .slice(0, constants.frequentTopN)
    .map((r) => r.familyKey)

  const recent = list
    .filter((r) => (r.lastUsedAt || 0) > 0)
    .sort((a, b) => (b.lastUsedAt - a.lastUsedAt)
      || (a.familyKey < b.familyKey ? -1 : a.familyKey > b.familyKey ? 1 : 0))
    .slice(0, constants.recentTopN)
    .map((r) => r.familyKey)

  return { tiers, frequent, recent }
}
