import { describe, expect, it, vi } from 'vitest'
import { DAY_MS, FRECENCY, applyKeptUse, currentScore, decayScore, rankFrecency } from './frecency.js'
import { createKeptUseTracker } from './keptUseTracker.js'

describe('FRECENCY constants', () => {
  it('are the spec values, in one object', () => {
    expect(FRECENCY).toEqual({
      halfLifeDays: 14, keptAfterMs: 20000, goldTopN: 8, goldMinScore: 2.5, frequentTopN: 12, recentTopN: 10,
    })
    expect(Object.isFrozen(FRECENCY)).toBe(true)
  })
})

describe('decay math', () => {
  const t0 = Date.UTC(2026, 10, 1)
  it('first use gives 1', () => {
    expect(applyKeptUse({ score: 0, updatedAt: 0 }, t0)).toEqual({ score: 1, updatedAt: t0 })
  })
  it('halves after one half-life', () => {
    expect(decayScore(4, t0, t0 + 14 * DAY_MS)).toBeCloseTo(2, 12)
    expect(decayScore(4, t0, t0 + 28 * DAY_MS)).toBeCloseTo(1, 12)
  })
  it('score = score * 0.5 ** (Δdays / 14) + 1', () => {
    const r = applyKeptUse({ score: 3, updatedAt: t0 }, t0 + 7 * DAY_MS)
    expect(r.score).toBeCloseTo(3 * 0.5 ** 0.5 + 1, 12)
    expect(r.updatedAt).toBe(t0 + 7 * DAY_MS)
  })
  it('two uses on the same instant sum', () => {
    const a = applyKeptUse({ score: 0, updatedAt: 0 }, t0)
    expect(applyKeptUse(a, t0).score).toBe(2)
  })
  it('reading applies the decay up to now; an out-of-order use never inflates', () => {
    expect(currentScore({ score: 2, updatedAt: t0 }, t0 + 14 * DAY_MS)).toBeCloseTo(1, 12)
    expect(currentScore({ score: 2, updatedAt: t0 }, t0 - DAY_MS)).toBe(2)
    expect(applyKeptUse({ score: 2, updatedAt: t0 }, t0 - DAY_MS)).toEqual({ score: 3, updatedAt: t0 })
  })
})

describe('gold / frequent / recent', () => {
  it('a brand-new user’s single use never turns gold (threshold 2.5)', () => {
    const { tiers, frequent, recent } = rankFrecency([{ familyKey: 'a::b', score: 1, lastUsedAt: 5 }])
    expect(tiers.size).toBe(0)
    expect(frequent).toEqual(['a::b'])
    expect(recent).toEqual(['a::b'])
  })
  it('top 8 with score ≥ 2.5 are gold; ranks 1-3 get goldRank', () => {
    const rows = Array.from({ length: 12 }, (_, i) => ({ familyKey: `v::p${i}`, score: 20 - i, lastUsedAt: i + 1 }))
    rows.push({ familyKey: 'v::low', score: 2.4, lastUsedAt: 100 })
    const { tiers, frequent, recent } = rankFrecency(rows)
    expect([...tiers.keys()]).toEqual(['v::p0', 'v::p1', 'v::p2', 'v::p3', 'v::p4', 'v::p5', 'v::p6', 'v::p7'])
    expect(tiers.get('v::p0')).toEqual({ tier: 'gold', goldRank: 1 })
    expect(tiers.get('v::p2')).toEqual({ tier: 'gold', goldRank: 3 })
    expect(tiers.get('v::p3')).toEqual({ tier: 'gold', goldRank: null })
    expect(tiers.has('v::low')).toBe(false)
    expect(frequent).toHaveLength(12)
    expect(recent[0]).toBe('v::low')
    expect(recent).toHaveLength(10)
  })
  it('scores below 1 are not frequent', () => {
    expect(rankFrecency([{ familyKey: 'a::b', score: 0.9, lastUsedAt: 1 }]).frequent).toEqual([])
  })
})

describe('kept-use tracker', () => {
  function setup() {
    vi.useFakeTimers()
    const records = []
    let present = true
    const tracker = createKeptUseTracker({
      keptAfterMs: FRECENCY.keptAfterMs,
      now: () => 1000,
      record: async (familyKey, t) => { records.push([familyKey, t]) },
    })
    return { tracker, records, setPresent: (v) => { present = v }, exists: () => present }
  }

  it('an insert that survives 20 s is recorded once', async () => {
    const { tracker, records, exists } = setup()
    tracker.track({ familyKey: 'kilohearts::carveeq', nodeKey: 'chain:0:3', exists })
    await vi.advanceTimersByTimeAsync(19999)
    expect(records).toEqual([])
    await vi.advanceTimersByTimeAsync(1)
    expect(records).toEqual([['kilohearts::carveeq', 1000]])
    await vi.advanceTimersByTimeAsync(60000)
    expect(await tracker.flushForSave()).toBe(0)
    expect(records).toHaveLength(1)
    vi.useRealTimers()
  })

  it('audition: insert then remove within 20 s gives no use', async () => {
    const { tracker, records, exists, setPresent } = setup()
    tracker.track({ familyKey: 'kilohearts::carveeq', nodeKey: 'chain:0:3', exists })
    await vi.advanceTimersByTimeAsync(5000)
    setPresent(false)
    await vi.advanceTimersByTimeAsync(20000)
    expect(records).toEqual([])
    expect(tracker.pendingKeys()).toEqual([])
    vi.useRealTimers()
  })

  it('a save before 20 s records it now, and the timer does not record it again', async () => {
    const { tracker, records, exists } = setup()
    tracker.track({ familyKey: 'xleth::compressor', nodeKey: 'chain:master:1', exists })
    await vi.advanceTimersByTimeAsync(3000)
    expect(await tracker.flushForSave()).toBe(1)
    await vi.advanceTimersByTimeAsync(30000)
    expect(records).toEqual([['xleth::compressor', 1000]])
    vi.useRealTimers()
  })

  it('a save drops pendings whose node is already gone', async () => {
    const { tracker, records, exists, setPresent } = setup()
    tracker.track({ familyKey: 'a::b', nodeKey: 'graph:1:fx-1', exists })
    setPresent(false)
    expect(await tracker.flushForSave()).toBe(0)
    expect(records).toEqual([])
    vi.useRealTimers()
  })

  it('project load cancels pendings; the same nodeKey is tracked once', async () => {
    const { tracker, records, exists } = setup()
    expect(tracker.track({ familyKey: 'a::b', nodeKey: 'chain:0:1', exists })).toBe(true)
    expect(tracker.track({ familyKey: 'a::b', nodeKey: 'chain:0:1', exists })).toBe(false)
    expect(tracker.cancelAll('project-load')).toBe(1)
    await vi.advanceTimersByTimeAsync(30000)
    expect(records).toEqual([])
    vi.useRealTimers()
  })

  it('resolves a lazy family key when the insert is kept', async () => {
    const { tracker, records, exists } = setup()
    tracker.track({ familyKey: async () => 'fabfilter::proq4', nodeKey: 'chain:2:7', exists })
    await vi.advanceTimersByTimeAsync(20000)
    expect(records).toEqual([['fabfilter::proq4', 1000]])
    vi.useRealTimers()
  })
})
