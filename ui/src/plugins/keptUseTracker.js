// Kept-use detection for frecency (P4, docs/PLUGIN_HOSTING_LOG.md).
//
// An insert counts as a use only if it is KEPT: it survives keptAfterMs, or it
// is still present when the project is saved — whichever comes first, recorded
// once per insert. Auditioning a plugin (insert, listen, delete within 20 s)
// therefore never counts.
//
// Fed ONLY from the two user-insert choke points in effectChainStore:
// addEffect (chain mode) and addGraphEffectNodeForTrack (graph mode). Project
// load, FX-chain-library load, preset application and undo/redo never call
// track(), so they never count. A project load also cancels every pending
// insert: those nodes belong to the project that was just replaced.
//
// Pure: timers, clock, existence checks and the recorder are injected.

export function createKeptUseTracker({
  keptAfterMs,
  now = () => Date.now(),
  setTimer = (fn, ms) => setTimeout(fn, ms),
  clearTimer = (id) => clearTimeout(id),
  record,
  log = () => {},
}) {
  // nodeKey → { familyKey, nodeKey, t, exists, timer }
  const pending = new Map()

  async function settle(nodeKey, reason) {
    const p = pending.get(nodeKey)
    if (!p) return false
    pending.delete(nodeKey) // once per insert, even if the check below throws
    clearTimer(p.timer)
    let present = false
    try {
      present = (await p.exists()) === true
    } catch (e) {
      log(`[PluginLib] kept-use check failed for ${nodeKey}: ${e?.message ?? e}`)
      present = false
    }
    if (!present) {
      log(`[PluginLib] insert ${nodeKey} (${p.label}) not kept (${reason})`)
      return false
    }
    let familyKey = p.familyKey
    if (typeof familyKey === 'function') {
      try { familyKey = await familyKey() } catch { familyKey = null }
    }
    if (typeof familyKey !== 'string' || familyKey.length === 0) {
      log(`[PluginLib] insert ${nodeKey} kept but its family is unknown - not recorded`)
      return false
    }
    await record(familyKey, p.t, { nodeKey, reason })
    return true
  }

  return {
    // familyKey: string, or () => string | Promise<string> (resolved when kept).
    // exists: () => boolean | Promise<boolean>. label: what to log (pluginId).
    track({ familyKey, nodeKey, exists, label }) {
      if (typeof nodeKey !== 'string' || nodeKey.length === 0) return false
      if (typeof exists !== 'function') return false
      if (pending.has(nodeKey)) return false
      const t = now()
      const shown = label ?? (typeof familyKey === 'string' ? familyKey : '?')
      const entry = { familyKey, nodeKey, t, exists, label: shown, timer: null }
      entry.timer = setTimer(() => { void settle(nodeKey, 'timer') }, keptAfterMs)
      pending.set(nodeKey, entry)
      return true
    },

    // Project save: every pending insert still present is kept now.
    async flushForSave() {
      const keys = [...pending.keys()]
      let recorded = 0
      for (const k of keys) if (await settle(k, 'save')) recorded++
      return recorded
    },

    cancelAll(reason = 'cancelled') {
      const n = pending.size
      for (const p of pending.values()) clearTimer(p.timer)
      pending.clear()
      if (n > 0) log(`[PluginLib] ${n} pending insert(s) dropped (${reason})`)
      return n
    },

    pendingKeys() {
      return [...pending.keys()]
    },
  }
}
