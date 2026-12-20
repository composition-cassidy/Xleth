import { pearlPlan } from '../ui-kit/pearlRules'
import { create } from 'zustand'
import { flatTrackLayout, normalizeTrackLayout } from '../components/timeline/trackFolderLayout.js'
import { timelineEvents } from '../timelineEvents.js'
import { createPeakEntry, prunePeakSnapshotTracks } from '../components/mixer/meterTelemetry.js'
import { resetMasterPeakHold } from '../components/mixer/mixerMeterBus.js'
import { onTrackFocusRequest } from './timelineFocusStore.js'
import { withSharedUndoGroup } from '../components/timeline/undoGroup.js'
import {
  MAX_SENDS, SEND_GAIN_MAX, findTrackSidechain, routeOnly, toggleDestination,
} from '../components/mixer/routeSets.js'
import { isClone } from '../clones/cloneModel.js'

export const MASTER_OUTPUT_TARGET_ID = -1

/**
 * The timeline's tracks and folder layout minus every Clone. A Clone is a
 * video-only cell (docs/XLETH_CLONE_SPEC.md): no audio, so the mixer gives it no
 * strip, no output route and no send target. Its id is dropped from the layout
 * too, so normalizeTrackLayout still sees a layout that covers exactly the list.
 */
export function withoutCloneTracks(list, layout) {
  if (!Array.isArray(list) || !list.some(isClone)) return { list, layout }
  const cloneIds = new Set(list.filter(isClone).map((t) => t.id))
  const audio = list.filter((t) => !cloneIds.has(t.id))
  if (!layout || !Array.isArray(layout.rootOrder) || !Array.isArray(layout.folders)) return { list: audio, layout }
  return {
    list: audio,
    layout: {
      ...layout,
      rootOrder: layout.rootOrder.filter((item) => !(item?.kind === 'track' && cloneIds.has(item.id))),
      folders: layout.folders.map((f) => (Array.isArray(f?.trackIds)
        ? { ...f, trackIds: f.trackIds.filter((id) => !cloneIds.has(id)) }
        : f)),
    },
  }
}
export const COMPRESSOR_EXTERNAL_SIDECHAIN_PARAM_ID = 'sc_external'

function dispatchTimelineTrackPatch(trackId, patch) {
  timelineEvents.dispatchEvent(new CustomEvent('timeline-tracks-changed', {
    detail: { trackId, patch },
  }))
}

export function normalizeOutputTargetId(value) {
  const n = Number(value)
  return Number.isInteger(n) ? n : MASTER_OUTPUT_TARGET_ID
}

export function normalizeMixerChainKey(value) {
  if (value === 'master') return 'master'
  if (value == null || value === '') return null
  const n = Number(value)
  if (!Number.isInteger(n) || n === MASTER_OUTPUT_TARGET_ID) return null
  return String(n)
}

export function resolveSelectedMixerChainKey(value, trackOrder = []) {
  const key = normalizeMixerChainKey(value)
  if (key === 'master') return key
  if (key != null && trackOrder.includes(Number(key))) return key
  return trackOrder.length > 0 ? String(trackOrder[0]) : null
}

export function normalizeOutputRoutesFromTracks(list) {
  const outputRoutes = {}
  if (!Array.isArray(list)) return outputRoutes
  for (const t of list) {
    const id = normalizeOutputTargetId(t?.id)
    if (id === MASTER_OUTPUT_TARGET_ID) continue
    outputRoutes[id] = normalizeOutputTargetId(t?.outputRoute?.targetTrackId)
  }
  return outputRoutes
}

/** [{ targetTrackId, gain }] from an engine `sends` array; junk entries dropped. */
export function normalizeSends(raw) {
  if (!Array.isArray(raw)) return []
  const out = []
  for (const s of raw) {
    const targetTrackId = Number(s?.targetTrackId)
    if (!Number.isInteger(targetTrackId) || targetTrackId < 0) continue
    if (out.some(o => o.targetTrackId === targetTrackId)) continue
    const g = Number(s?.gain)
    out.push({ targetTrackId, gain: Number.isFinite(g) ? Math.min(SEND_GAIN_MAX, Math.max(0, g)) : 1 })
    if (out.length >= MAX_SENDS) break
  }
  return out
}

/** { [trackId]: sends } from a getTracks list or a getRouting snapshot (`id` or `trackId`). */
export function normalizeSendsByTrack(list) {
  const sends = {}
  if (!Array.isArray(list)) return sends
  for (const entry of list) {
    const id = normalizeOutputTargetId(entry?.id ?? entry?.trackId)
    if (id === MASTER_OUTPUT_TARGET_ID) continue
    if (!Object.prototype.hasOwnProperty.call(entry ?? {}, 'sends')) continue
    sends[id] = normalizeSends(entry.sends)
  }
  return sends
}

export function normalizeOutputRoutesFromRoutingSnapshot(snapshot) {
  const outputRoutes = {}
  if (!Array.isArray(snapshot)) return outputRoutes
  for (const entry of snapshot) {
    const id = normalizeOutputTargetId(entry?.trackId)
    if (id === MASTER_OUTPUT_TARGET_ID) continue
    outputRoutes[id] = normalizeOutputTargetId(entry?.outputRoute?.targetTrackId)
  }
  return outputRoutes
}

export function normalizeSidechainRoutesFromRoutingSnapshot(snapshot) {
  const routes = []
  if (!Array.isArray(snapshot)) return routes

  for (const entry of snapshot) {
    const sourceTrackId = normalizeOutputTargetId(entry?.trackId)
    if (sourceTrackId === MASTER_OUTPUT_TARGET_ID) continue
    const rawRoutes = Array.isArray(entry?.sidechainRoutes) ? entry.sidechainRoutes : []
    for (const route of rawRoutes) {
      const routeId = typeof route?.routeId === 'string' ? route.routeId : ''
      // '' = a track-level route (FL "Sidechain to this track"): the key goes to
      // the target track and any sidechain-capable effect there can listen.
      const targetEffectInstanceId =
        typeof route?.targetEffectInstanceId === 'string' ? route.targetEffectInstanceId : ''
      if (!routeId) continue
      routes.push({
        routeId,
        sourceTrackId: normalizeOutputTargetId(route?.sourceTrackId ?? sourceTrackId),
        targetTrackId: normalizeOutputTargetId(route?.targetTrackId),
        targetEffectInstanceId,
        gain: Number.isFinite(route?.gain) ? route.gain : 1,
        preFader: route?.preFader === true,
        enabled: route?.enabled !== false,
        status: typeof route?.status === 'string' && route.status.length > 0
          ? route.status
          : 'ok',
      })
    }
  }
  return routes
}

/**
 * True if routing source → target would close a loop. Follows every existing
 * edge out of the target: primary outputs, sends and (when given) sidechain
 * routes, matching the engine's validator.
 */
export function wouldCreateOutputRouteCycle(routesByTrackId, sourceTrackId, targetTrackId, sendsByTrackId = null, sidechainRoutes = null) {
  const sourceId = normalizeOutputTargetId(sourceTrackId)
  const targetId = normalizeOutputTargetId(targetTrackId)
  if (targetId === MASTER_OUTPUT_TARGET_ID) return false
  if (targetId === sourceId) return true

  const adjacency = buildRoutingAdjacency(routesByTrackId, sidechainRoutes, null, sendsByTrackId)
  const visited = new Set()
  const stack = [targetId]
  while (stack.length > 0) {
    const current = stack.pop()
    if (current === sourceId) return true
    if (visited.has(current)) continue
    visited.add(current)
    for (const next of adjacency.get(current) ?? []) {
      if (!visited.has(next)) stack.push(next)
    }
  }
  return false
}

function buildRoutingAdjacency(outputRoutes, sidechainRoutes, candidateRoute = null, sendsByTrackId = null) {
  const adjacency = new Map()
  const addEdge = (source, target) => {
    const sourceId = normalizeOutputTargetId(source)
    const targetId = normalizeOutputTargetId(target)
    if (sourceId === MASTER_OUTPUT_TARGET_ID || targetId === MASTER_OUTPUT_TARGET_ID) return
    if (!adjacency.has(sourceId)) adjacency.set(sourceId, new Set())
    adjacency.get(sourceId).add(targetId)
  }

  for (const [sourceTrackId, targetTrackId] of Object.entries(outputRoutes ?? {})) {
    addEdge(sourceTrackId, targetTrackId)
  }
  for (const [sourceTrackId, sends] of Object.entries(sendsByTrackId ?? {})) {
    for (const send of sends ?? []) addEdge(sourceTrackId, send?.targetTrackId)
  }

  const routes = Array.isArray(sidechainRoutes) ? sidechainRoutes : []
  for (const route of routes) {
    if (!route || route.enabled === false) continue
    addEdge(route.sourceTrackId, route.targetTrackId)
  }

  if (candidateRoute) {
    addEdge(candidateRoute.sourceTrackId, candidateRoute.targetTrackId)
  }

  return adjacency
}

export function wouldCreateSidechainRouteCycle(
  outputRoutes,
  sidechainRoutes,
  sourceTrackId,
  targetTrackId,
  sendsByTrackId = null,
) {
  const sourceId = normalizeOutputTargetId(sourceTrackId)
  const targetId = normalizeOutputTargetId(targetTrackId)
  if (sourceId === MASTER_OUTPUT_TARGET_ID || targetId === MASTER_OUTPUT_TARGET_ID) return false
  if (sourceId === targetId) return true

  const adjacency = buildRoutingAdjacency(outputRoutes, sidechainRoutes, {
    sourceTrackId: sourceId,
    targetTrackId: targetId,
  }, sendsByTrackId)
  const visited = new Set()
  const stack = [targetId]

  while (stack.length > 0) {
    const current = stack.pop()
    if (current === sourceId) return true
    if (visited.has(current)) continue
    visited.add(current)
    const nextTargets = adjacency.get(current)
    if (!nextTargets) continue
    for (const next of nextTargets) {
      if (!visited.has(next)) stack.push(next)
    }
  }
  return false
}

export function mapOutputRouteError(reason) {
  switch (reason) {
    case 'cycle':
      return 'Would create feedback loop'
    case 'self_route':
      return 'Cannot route a track to itself'
    case 'unknown_track':
      return 'Target track no longer exists'
    case 'invalid_target':
      return 'Invalid output target'
    case 'master_as_source':
      return 'Master has no output route'
    case 'duplicate_target':
      return 'Already routed there'
    case 'too_many_sends':
      return `A track can route to at most ${MAX_SENDS + 1} places`
    case 'last_route':
      return 'A track always keeps one output'
    default:
      return 'Route rejected'
  }
}

export function mapSidechainRouteError(reason) {
  switch (reason) {
    case 'cycle':
      return 'Would create feedback loop'
    case 'self_sidechain':
      return 'Cannot sidechain a track into itself'
    case 'unknown_source_track':
      return 'Source track no longer exists'
    case 'unknown_target_track':
      return 'Target track no longer exists'
    case 'empty_effect_instance':
      return 'Effect is missing a stable instance ID'
    case 'unknown_effect_instance':
      return 'Target effect no longer exists'
    case 'master_as_source':
    case 'master_as_target':
      return 'Master sidechain is not supported yet'
    case 'invalid_gain':
      return 'Invalid sidechain gain'
    case 'duplicate_route':
      return 'Sidechain route already exists'
    case 'sidechain_unsupported':
      return 'This plugin does not expose a sidechain input'
    default:
      return 'Route rejected'
  }
}

export function mapSidechainRouteStatus(status) {
  switch (status) {
    case 'unsupported':
      return 'This plugin does not expose a sidechain input'
    case 'stale_target_track':
    case 'stale_effect_instance':
    case 'invalid':
      return 'Route stale'
    default:
      return null
  }
}

function mapCompressorSidechainModeError() {
  return 'Could not update compressor sidechain mode'
}

function mapSidechainRouteRemoveError() {
  return 'Could not remove sidechain route'
}

function sidechainEffectKey(targetTrackId, effectInstanceId) {
  return `${normalizeOutputTargetId(targetTrackId)}::${effectInstanceId ?? ''}`
}

export function findSidechainRouteForEffect(sidechainRoutes, targetTrackId, effectInstanceId) {
  if (typeof effectInstanceId !== 'string' || effectInstanceId.length === 0) return null
  const targetId = normalizeOutputTargetId(targetTrackId)
  const routes = Array.isArray(sidechainRoutes) ? sidechainRoutes : []
  const matches = routes.filter((route) =>
    normalizeOutputTargetId(route?.targetTrackId) === targetId &&
    route?.targetEffectInstanceId === effectInstanceId)
  return matches.find((route) => route.enabled !== false) ?? matches[0] ?? null
}

function isAudioMixerTarget(track) {
  return Boolean(track) && !track.visualOnly && track.id !== MASTER_OUTPUT_TARGET_ID
}

async function setCompressorExternalSidechainParam({
  targetTrackId,
  targetNodeId,
  enabled,
  options = {},
}) {
  const audio = options.audio ?? globalThis.window?.xleth?.audio
  const setEffectParameter = options.setEffectParameter ?? audio?.setEffectParameter
  if (typeof setEffectParameter !== 'function') {
    return { ok: false, reason: 'engine_unavailable', error: mapCompressorSidechainModeError() }
  }
  if (!Number.isInteger(targetNodeId) || targetNodeId < 0) {
    return { ok: false, reason: 'unknown_effect_instance', error: mapCompressorSidechainModeError() }
  }

  try {
    const result = await setEffectParameter(
      normalizeOutputTargetId(targetTrackId),
      targetNodeId,
      COMPRESSOR_EXTERNAL_SIDECHAIN_PARAM_ID,
      enabled ? 1 : 0,
    )
    // audio_setEffectParameter resolves to a plain boolean (Napi::Boolean):
    // false means the engine could not set the parameter (unknown track/node/
    // param — e.g. an out-of-date native addon without `sc_external`). Treat it
    // as a real failure; masking it leaves the toggle ON with no engine effect.
    if (result === false || (result && typeof result === 'object' && result.ok === false)) {
      const reason = (result && typeof result === 'object' && result.reason) || 'engine_error'
      return { ok: false, reason, error: mapCompressorSidechainModeError() }
    }
    return { ok: true }
  } catch (e) {
    ;(options.warn ?? console.warn)?.('[mixerStore] compressor sidechain parameter set failed:', e?.message ?? e)
    return { ok: false, reason: 'ipc_error', error: mapCompressorSidechainModeError() }
  }
}

// ── Peak snapshot (non-reactive, mutated in-place) ──────────────────────────
// PeakMeter reads this in rAF; polling loop writes it. Never triggers renders.
export const peaksSnapshot = {
  tracks: {},  // { [trackId]: { peakL, peakR, holdL, holdR, holdTimeL, holdTimeR, hasTelemetry, lastTelemetryMs } }
  master: createPeakEntry(),
}

// ── Store ───────────────────────────────────────────────────────────────────
const useMixerStore = create((set, get) => ({
  tracks: {},       // { [trackId]: { id, name, volume, pan, spread, muted, solo, visualOnly, type } }
  trackOrder: [],   // [id, ...]
  trackLayout: flatTrackLayout([]),
  outputRoutes: {}, // { [sourceTrackId]: targetTrackId }, -1 = Master (the primary output)
  sends: {}, // { [sourceTrackId]: [{ targetTrackId, gain }] } extra audible routes (FL multi-wiring)
  sidechainRoutes: [], // [{ routeId, sourceTrackId, targetTrackId, targetEffectInstanceId ('' = track-level), ... }]
  routingError: null,
  sidechainRoutingErrors: {}, // { [`${targetTrackId}::${effectInstanceId}`]: message }
  master: { volume: 1.0 },
  visible: false,
  selectedChainKey: null, // null | "master" | String(trackId)

  toggleMixer: () => set(s => ({ visible: !s.visible })),
  setVisible: (v) => set({ visible: v }),
  setSelectedChainKey: (key) => {
    const nextKey = normalizeMixerChainKey(key)
    set((state) => (
      state.selectedChainKey === nextKey ? state : { selectedChainKey: nextKey }
    ))
  },

  // `adoptEngine` (a project load) drops what the mixer "already has" for a track id: a loaded
  // project reuses ids, so those faders belong to the project that was just closed.
  init: async ({ adoptEngine = false } = {}) => {
    try {
      const [allTracks, rawAllLayout, engineMasterVolume] = await Promise.all([
        window.xleth?.timeline?.getTracks(),
        window.xleth?.timeline?.getTrackLayout?.(),
        // Master volume is engine-side state restored by project load, so the
        // fader has to be read back rather than kept at its renderer default —
        // otherwise it shows 0 dB for a project saved at any other level.
        window.xleth?.audio?.getMasterVolume?.(),
      ])
      if (!Array.isArray(allTracks)) return
      // Clones have no audio (docs/XLETH_CLONE_SPEC.md): no strip, no route, no send.
      const { list, layout: rawLayout } = withoutCloneTracks(allTracks, rawAllLayout)
      const trackLayout = normalizeTrackLayout(rawLayout, list)
      const prev = adoptEngine ? {} : get().tracks
      const tracks = {}
      const trackOrder = []
      const outputRoutes = normalizeOutputRoutesFromTracks(list)
      const sends = normalizeSendsByTrack(list)
      for (const t of list) {
        trackOrder.push(t.id)
        // Preserve mixer-owned params if already set, otherwise use engine values
        const existing = prev[t.id]
        tracks[t.id] = {
          id: t.id,
          name: t.name,
          volume: existing != null ? existing.volume : (t.volume ?? 1.0),
          pan: existing != null ? existing.pan : (t.pan ?? 0.0),
          spread: existing != null ? existing.spread : (t.stereoSpread ?? 1.0),
          muted: t.muted,
          solo: t.solo,
          visualOnly: t.visualOnly ?? false,
          type: t.type,
        }
        // Ensure peak entry exists
        if (!peaksSnapshot.tracks[t.id]) {
          peaksSnapshot.tracks[t.id] = createPeakEntry()
        }
      }
      prunePeakSnapshotTracks(peaksSnapshot, trackOrder)
      set(s => ({
        tracks,
        trackOrder,
        trackLayout,
        outputRoutes,
        sends,
        routingError: null,
        selectedChainKey: resolveSelectedMixerChainKey(s.selectedChainKey, trackOrder),
        master: Number.isFinite(engineMasterVolume)
          ? { volume: engineMasterVolume }
          : s.master,
      }))
      // The track list carries no sidechain routes, so always read the routing
      // snapshot once (it also covers builds whose track list lacks outputRoute).
      await get().refreshRouting()
    } catch (e) {
      console.warn('[mixerStore] init failed:', e.message)
    }
  },

  setVolume: (trackId, linearGain) => {
    set(s => {
      const t = s.tracks[trackId]
      if (!t) return s
      return { tracks: { ...s.tracks, [trackId]: { ...t, volume: linearGain } } }
    })
    window.xleth?.audio?.setTrackVolume(trackId, linearGain)
  },

  setMasterVolume: (linearGain) => {
    set({ master: { volume: linearGain } })
    window.xleth?.audio?.setMasterVolume(linearGain)
  },

  // Pull the master fader up from the engine. Project load restores master
  // volume engine-side, and the mixer's own init() only runs when the panel
  // becomes visible — without this, a mixer that was already open keeps
  // displaying (and on next save, re-persisting) the old project's level.
  refreshMasterVolume: async () => {
    try {
      const volume = await window.xleth?.audio?.getMasterVolume?.()
      if (Number.isFinite(volume)) set({ master: { volume } })
    } catch (e) {
      console.warn('[mixerStore] refreshMasterVolume failed:', e.message)
    }
  },

  setPan: (trackId, pan) => {
    set(s => {
      const t = s.tracks[trackId]
      if (!t) return s
      return { tracks: { ...s.tracks, [trackId]: { ...t, pan } } }
    })
    window.xleth?.audio?.setTrackPan(trackId, pan)
  },

  setSpread: (trackId, spread) => {
    set(s => {
      const t = s.tracks[trackId]
      if (!t) return s
      return { tracks: { ...s.tracks, [trackId]: { ...t, spread } } }
    })
    window.xleth?.audio?.setTrackSpread(trackId, spread)
  },

  toggleMute: (trackId) => {
    const t = get().tracks[trackId]
    if (!t) return
    const next = !t.muted
    set(s => ({ tracks: { ...s.tracks, [trackId]: { ...s.tracks[trackId], muted: next } } }))
    window.xleth?.timeline?.setTrackMuted(trackId, next)
    dispatchTimelineTrackPatch(trackId, { muted: next })
  },

  toggleSolo: (trackId) => {
    const t = get().tracks[trackId]
    if (!t) return
    const next = !t.solo
    set(s => ({ tracks: { ...s.tracks, [trackId]: { ...s.tracks[trackId], solo: next } } }))
    window.xleth?.timeline?.setTrackSolo(trackId, next)
    dispatchTimelineTrackPatch(trackId, { solo: next })
  },

  // Output pearl (ui-kit/pearlRules.ts): 'toggle' = on/off, 'solo' = this one only, or everything
  // back on when it is already the only one heard. Works on mute flags; clears legacy solo flags.
  pearl: (trackId, action) => {
    const all = Object.values(get().tracks).filter(Boolean)
    const changes = pearlPlan(all.map(t => ({ id: t.id, muted: !!t.muted, soloed: !!t.solo })), trackId, action)
    if (changes.length === 0) return
    set(s => {
      const tracks = { ...s.tracks }
      for (const c of changes) {
        const t = tracks[c.id]
        if (!t) continue
        tracks[c.id] = { ...t, muted: c.muted ?? t.muted, solo: c.clearSolo ? false : t.solo }
      }
      return { tracks }
    })
    for (const c of changes) {
      if (c.clearSolo) {
        window.xleth?.timeline?.setTrackSolo(c.id, false)
        dispatchTimelineTrackPatch(c.id, { solo: false })
      }
      if (c.muted !== undefined) {
        window.xleth?.timeline?.setTrackMuted(c.id, c.muted)
        dispatchTimelineTrackPatch(c.id, { muted: c.muted })
      }
    }
  },

  toggleVisualOnly: (trackId) => {
    const t = get().tracks[trackId]
    if (!t) return
    const next = !t.visualOnly
    set(s => ({ tracks: { ...s.tracks, [trackId]: { ...s.tracks[trackId], visualOnly: next } } }))
    window.xleth?.timeline?.setTrackVisualOnly(trackId, next)
    dispatchTimelineTrackPatch(trackId, { visualOnly: next })
  },

  // Output routing state mirrors engine/project state; engine validation remains final.
  getTrackOutputRoute: (trackId) => ({
    targetTrackId: get().outputRoutes[normalizeOutputTargetId(trackId)] ?? MASTER_OUTPUT_TARGET_ID,
  }),

  getBusInputCount: (trackId) => {
    const id = normalizeOutputTargetId(trackId)
    if (id === MASTER_OUTPUT_TARGET_ID) return 0
    const { outputRoutes, sends, tracks } = get()
    const sources = new Set()
    for (const [sourceId, targetId] of Object.entries(outputRoutes)) {
      if (normalizeOutputTargetId(targetId) === id && tracks[sourceId]) sources.add(sourceId)
    }
    for (const [sourceId, list] of Object.entries(sends ?? {})) {
      if (tracks[sourceId] && (list ?? []).some(s => s.targetTrackId === id)) sources.add(sourceId)
    }
    return sources.size
  },

  getSidechainRouteForEffect: (targetTrackId, effectInstanceId) =>
    findSidechainRouteForEffect(get().sidechainRoutes, targetTrackId, effectInstanceId),

  getSidechainErrorForEffect: (targetTrackId, effectInstanceId) =>
    get().sidechainRoutingErrors[sidechainEffectKey(targetTrackId, effectInstanceId)] ?? null,

  getEligibleSidechainSources: (targetTrackId) => {
    const targetId = normalizeOutputTargetId(targetTrackId)
    const { tracks, trackOrder, outputRoutes, sends, sidechainRoutes } = get()
    const sources = []
    for (const id of trackOrder) {
      const source = tracks[id]
      if (!source || id === targetId) continue
      if (!isAudioMixerTarget(source)) continue
      if (wouldCreateSidechainRouteCycle(outputRoutes, sidechainRoutes, id, targetId, sends)) continue
      sources.push({ sourceTrackId: id, name: source.name || `Track ${id}` })
    }
    return sources
  },

  getEligibleOutputTargets: (trackId) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const { tracks, trackOrder, outputRoutes, sends, sidechainRoutes } = get()
    const targets = [{ targetTrackId: MASTER_OUTPUT_TARGET_ID, name: 'Master' }]
    for (const id of trackOrder) {
      const target = tracks[id]
      if (!target || id === sourceId) continue
      if (!isAudioMixerTarget(target)) continue
      if (wouldCreateOutputRouteCycle(outputRoutes, sourceId, id, sends, sidechainRoutes)) continue
      targets.push({ targetTrackId: id, name: target.name || `Track ${id}` })
    }
    return targets
  },

  getOutputTargetRejectionReason: (trackId, targetTrackId) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const targetId = normalizeOutputTargetId(targetTrackId)
    const { tracks, outputRoutes, sends, sidechainRoutes } = get()
    if (targetId === MASTER_OUTPUT_TARGET_ID) return null
    if (targetId === sourceId) return 'self_route'
    const target = tracks[targetId]
    if (!target) return 'unknown_track'
    if (!isAudioMixerTarget(target)) return 'invalid_target'
    if (wouldCreateOutputRouteCycle(outputRoutes, sourceId, targetId, sends, sidechainRoutes)) return 'cycle'
    return null
  },

  refreshRouting: async () => {
    try {
      const routing = await window.xleth?.timeline?.getRouting?.()
      if (!Array.isArray(routing)) return null
      const fetchedRoutes = normalizeOutputRoutesFromRoutingSnapshot(routing)
      const fetchedSends = normalizeSendsByTrack(routing)
      const sidechainRoutes = normalizeSidechainRoutesFromRoutingSnapshot(routing)
      set(s => {
        const outputRoutes = {}
        const sends = {}
        for (const id of s.trackOrder) {
          outputRoutes[id] = fetchedRoutes[id] ?? MASTER_OUTPUT_TARGET_ID
          sends[id] = fetchedSends[id] ?? []
        }
        return { outputRoutes, sends, sidechainRoutes, routingError: null }
      })
      return { outputRoutes: fetchedRoutes, sends: fetchedSends, sidechainRoutes }
    } catch (e) {
      console.warn('[mixerStore] refreshRouting failed:', e.message)
      return null
    }
  },

  setOutputRoute: async (trackId, targetTrackId) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const targetId = normalizeOutputTargetId(targetTrackId)
    const rejectionReason = get().getOutputTargetRejectionReason(sourceId, targetId)
    if (rejectionReason) {
      const error = mapOutputRouteError(rejectionReason)
      set({ routingError: error })
      return { ok: false, reason: rejectionReason, error }
    }

    const previousTargetId = get().outputRoutes[sourceId] ?? MASTER_OUTPUT_TARGET_ID
    set(s => ({
      outputRoutes: { ...s.outputRoutes, [sourceId]: targetId },
      routingError: null,
    }))

    try {
      const result = await window.xleth?.timeline?.setTrackOutputRoute?.(sourceId, targetId)
      if (!result || result.ok === false) {
        const reason = result?.reason || 'rejected'
        const error = mapOutputRouteError(reason)
        set(s => ({
          outputRoutes: { ...s.outputRoutes, [sourceId]: previousTargetId },
          routingError: error,
        }))
        await get().refreshRouting()
        set({ routingError: error })
        return { ok: false, reason, error }
      }

      const confirmedTargetId = normalizeOutputTargetId(result.targetTrackId ?? targetId)
      set(s => ({
        outputRoutes: { ...s.outputRoutes, [sourceId]: confirmedTargetId },
        routingError: null,
      }))
      timelineEvents.dispatchEvent(new Event('timeline-routing-changed'))
      return { ok: true, targetTrackId: confirmedTargetId }
    } catch (e) {
      const error = 'Route rejected'
      set(s => ({
        outputRoutes: { ...s.outputRoutes, [sourceId]: previousTargetId },
        routingError: error,
      }))
      await get().refreshRouting()
      set({ routingError: error })
      return { ok: false, reason: 'ipc_error', error }
    }
  },

  // ── FL-style multi-wiring ──────────────────────────────────────────────────
  // Replace a track's whole audible destination set (primary + sends) in one
  // undoable engine call. Optimistic; rolled back from the engine on rejection.
  setTrackRoutes: async (trackId, next) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const prevTarget = get().outputRoutes[sourceId] ?? MASTER_OUTPUT_TARGET_ID
    const prevSends = get().sends[sourceId] ?? []
    const nextTarget = normalizeOutputTargetId(next?.targetTrackId)
    const nextSends = normalizeSends(next?.sends)
    set(s => ({
      outputRoutes: { ...s.outputRoutes, [sourceId]: nextTarget },
      sends: { ...s.sends, [sourceId]: nextSends },
      routingError: null,
    }))
    const fail = async (reason) => {
      const error = mapOutputRouteError(reason)
      set(s => ({
        outputRoutes: { ...s.outputRoutes, [sourceId]: prevTarget },
        sends: { ...s.sends, [sourceId]: prevSends },
      }))
      await get().refreshRouting()
      set({ routingError: error })
      return { ok: false, reason, error }
    }
    const setRoutes = window.xleth?.timeline?.setTrackRoutes
    if (typeof setRoutes !== 'function') return fail('engine_unavailable')
    try {
      const result = await setRoutes(sourceId, { targetTrackId: nextTarget, sends: nextSends })
      if (!result || result.ok === false) return fail(result?.reason || 'rejected')
      set(s => ({
        outputRoutes: { ...s.outputRoutes, [sourceId]: normalizeOutputTargetId(result.targetTrackId ?? nextTarget) },
        sends: { ...s.sends, [sourceId]: Array.isArray(result.sends) ? normalizeSends(result.sends) : nextSends },
        routingError: null,
      }))
      timelineEvents.dispatchEvent(new Event('timeline-routing-changed'))
      return { ok: true }
    } catch {
      return fail('ipc_error')
    }
  },

  /**
   * Left-click on a target's route arrow: route `trackId` there as well, or
   * unroute it (FL). `only` (Ctrl+click) routes to that target alone.
   */
  toggleAudioRoute: async (trackId, targetTrackId, { only = false } = {}) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const targetId = normalizeOutputTargetId(targetTrackId)
    const primary = get().outputRoutes[sourceId] ?? MASTER_OUTPUT_TARGET_ID
    const sends = get().sends[sourceId] ?? []
    const routedThere = primary === targetId || sends.some(s => s.targetTrackId === targetId)
    if (!routedThere || only) {
      const reason = get().getOutputTargetRejectionReason(sourceId, targetId)
      if (reason) {
        const error = mapOutputRouteError(reason)
        set({ routingError: error })
        return { ok: false, reason, error }
      }
    }
    const next = only ? routeOnly(targetId) : toggleDestination(primary, sends, targetId)
    if (!next) {
      const reason = routedThere ? 'last_route' : 'too_many_sends'
      const error = mapOutputRouteError(reason)
      set({ routingError: error })
      return { ok: false, reason, error }
    }
    return get().setTrackRoutes(sourceId, next)
  },

  /** Live level of an existing send (knob drag). One drag is one undo step, like the fader. */
  setSendGain: (trackId, targetTrackId, gain) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const targetId = normalizeOutputTargetId(targetTrackId)
    const g = Math.min(SEND_GAIN_MAX, Math.max(0, Number(gain) || 0))
    set(s => ({
      sends: {
        ...s.sends,
        [sourceId]: (s.sends[sourceId] ?? []).map(x => (x.targetTrackId === targetId ? { ...x, gain: g } : x)),
      },
    }))
    window.xleth?.timeline?.setTrackSendGain?.(sourceId, targetId, g)
  },

  /**
   * Right-click on a target's route arrow: toggle a track-level sidechain
   * route source → target (FL "Sidechain to this track"). The key is silent;
   * an effect on the target listens when its own sidechain is set to external.
   */
  toggleTrackSidechain: async (trackId, targetTrackId) => {
    const sourceId = normalizeOutputTargetId(trackId)
    const targetId = normalizeOutputTargetId(targetTrackId)
    const timeline = window.xleth?.timeline
    const existing = findTrackSidechain(get().sidechainRoutes, sourceId, targetId)
    const fail = async (reason) => {
      const error = mapSidechainRouteError(reason)
      await get().refreshRouting()
      set({ routingError: error })
      return { ok: false, reason, error }
    }
    try {
      if (existing) {
        const result = await timeline?.removeSidechainRoute?.(sourceId, existing.routeId)
        if (!result || result.ok === false) return fail(result?.reason || 'rejected')
      } else {
        if (targetId === MASTER_OUTPUT_TARGET_ID) return fail('master_as_target')
        if (sourceId === targetId) return fail('self_sidechain')
        if (wouldCreateSidechainRouteCycle(get().outputRoutes, get().sidechainRoutes, sourceId, targetId, get().sends)) {
          return fail('cycle')
        }
        const result = await timeline?.addSidechainRoute?.(sourceId, {
          targetTrackId: targetId,
          targetEffectInstanceId: '',
          gain: 1.0,
          preFader: false,
          enabled: true,
        })
        if (!result || result.ok === false) return fail(result?.reason || 'rejected')
      }
      await get().refreshRouting()
      set({ routingError: null })
      timelineEvents.dispatchEvent(new Event('timeline-routing-changed'))
      return { ok: true, removed: Boolean(existing) }
    } catch {
      return fail('ipc_error')
    }
  },

  removeSidechainRouteForEffect: async ({ targetTrackId, effectInstanceId } = {}, options = {}) => {
    const targetId = normalizeOutputTargetId(targetTrackId)
    const route = findSidechainRouteForEffect(get().sidechainRoutes, targetId, effectInstanceId)
    const errorKey = sidechainEffectKey(targetId, effectInstanceId)
    if (!route) {
      set(s => {
        const nextErrors = { ...s.sidechainRoutingErrors }
        delete nextErrors[errorKey]
        return { sidechainRoutingErrors: nextErrors }
      })
      return { ok: true, removed: false }
    }

    const timeline = options.timeline ?? globalThis.window?.xleth?.timeline
    const removeRoute = options.removeSidechainRoute ?? timeline?.removeSidechainRoute
    if (typeof removeRoute !== 'function') {
      const error = mapSidechainRouteRemoveError()
      set(s => ({
        sidechainRoutingErrors: { ...s.sidechainRoutingErrors, [errorKey]: error },
      }))
      return { ok: false, reason: 'engine_unavailable', error }
    }

    try {
      const result = await removeRoute(route.sourceTrackId, route.routeId)
      if (result === false || result?.ok === false) {
        const reason = result?.reason || 'rejected'
        const error = mapSidechainRouteRemoveError()
        await get().refreshRouting()
        set(s => ({
          sidechainRoutingErrors: { ...s.sidechainRoutingErrors, [errorKey]: error },
        }))
        return { ok: false, reason, error }
      }
      await get().refreshRouting()
      set(s => {
        const nextErrors = { ...s.sidechainRoutingErrors }
        delete nextErrors[errorKey]
        return { sidechainRoutingErrors: nextErrors }
      })
      timelineEvents.dispatchEvent(new Event('timeline-routing-changed'))
      return { ok: true, removed: true }
    } catch (e) {
      ;(options.warn ?? console.warn)?.('[mixerStore] removeSidechainRouteForEffect failed:', e?.message ?? e)
      const error = mapSidechainRouteRemoveError()
      await get().refreshRouting()
      set(s => ({
        sidechainRoutingErrors: { ...s.sidechainRoutingErrors, [errorKey]: error },
      }))
      return { ok: false, reason: 'ipc_error', error }
    }
  },

  // The route and the effect's own "listen to the sidechain" switch: one undo step.
  setEffectExternalSidechain: (args, options) => withSharedUndoGroup('Sidechain', () => get().applyEffectExternalSidechain(args, options)),

  applyEffectExternalSidechain: async ({
    targetTrackId,
    targetNodeId,
    effectInstanceId,
    enabled,
    sourceTrackId = null,
    requireExternalParam = false,
  } = {}, options = {}) => {
    const targetId = normalizeOutputTargetId(targetTrackId)
    const sourceId = sourceTrackId == null || sourceTrackId === ''
      ? null
      : normalizeOutputTargetId(sourceTrackId)
    const errorKey = sidechainEffectKey(targetId, effectInstanceId)

    const setError = (error) => set(s => ({
      sidechainRoutingErrors: { ...s.sidechainRoutingErrors, [errorKey]: error },
    }))
    const clearError = () => set(s => {
      const nextErrors = { ...s.sidechainRoutingErrors }
      delete nextErrors[errorKey]
      return { sidechainRoutingErrors: nextErrors }
    })

    if (targetId === MASTER_OUTPUT_TARGET_ID) {
      const error = mapSidechainRouteError('master_as_target')
      setError(error)
      return { ok: false, reason: 'master_as_target', error, externalEnabled: false }
    }
    if (typeof effectInstanceId !== 'string' || effectInstanceId.length === 0) {
      const reason = 'empty_effect_instance'
      const error = mapSidechainRouteError(reason)
      setError(error)
      return { ok: false, reason, error, externalEnabled: false }
    }
    if (enabled === true && sourceId != null) {
      if (sourceId === targetId) {
        const reason = 'self_sidechain'
        const error = mapSidechainRouteError(reason)
        setError(error)
        return { ok: false, reason, error, externalEnabled: false }
      }
      if (!get().tracks[sourceId]) {
        const reason = 'unknown_source_track'
        const error = mapSidechainRouteError(reason)
        setError(error)
        return { ok: false, reason, error, externalEnabled: false }
      }
      if (wouldCreateSidechainRouteCycle(get().outputRoutes, get().sidechainRoutes, sourceId, targetId, get().sends)) {
        const reason = 'cycle'
        const error = mapSidechainRouteError(reason)
        setError(error)
        return { ok: false, reason, error, externalEnabled: false }
      }
    }

    const previousRoute = findSidechainRouteForEffect(get().sidechainRoutes, targetId, effectInstanceId)
    if (requireExternalParam) {
      const paramResult = await setCompressorExternalSidechainParam({
        targetTrackId: targetId,
        targetNodeId,
        enabled: enabled === true,
        options,
      })
      if (!paramResult.ok) {
        setError(paramResult.error)
        return {
          ok: false,
          reason: paramResult.reason,
          error: paramResult.error,
          externalEnabled: !enabled,
        }
      }
    }

    if (enabled !== true) {
      const removeResult = await get().removeSidechainRouteForEffect({
        targetTrackId: targetId,
        effectInstanceId,
      }, options)
      if (!removeResult.ok) {
        return { ...removeResult, externalEnabled: false }
      }
      clearError()
      return { ok: true, externalEnabled: false, route: null }
    }

    if (sourceId == null) {
      const removeResult = previousRoute
        ? await get().removeSidechainRouteForEffect({ targetTrackId: targetId, effectInstanceId }, options)
        : { ok: true }
      if (!removeResult.ok) {
        return { ...removeResult, externalEnabled: true }
      }
      clearError()
      return { ok: true, externalEnabled: true, route: null }
    }

    if (previousRoute?.sourceTrackId === sourceId && previousRoute.enabled !== false) {
      clearError()
      return { ok: true, externalEnabled: true, route: previousRoute }
    }

    if (previousRoute) {
      const removeResult = await get().removeSidechainRouteForEffect({
        targetTrackId: targetId,
        effectInstanceId,
      }, options)
      if (!removeResult.ok) {
        return { ...removeResult, externalEnabled: true }
      }
    }

    const timeline = options.timeline ?? globalThis.window?.xleth?.timeline
    const addRoute = options.addSidechainRoute ?? timeline?.addSidechainRoute
    if (typeof addRoute !== 'function') {
      const error = mapSidechainRouteError('engine_unavailable')
      setError(error)
      return { ok: false, reason: 'engine_unavailable', error, externalEnabled: true }
    }

    try {
      const payload = {
        targetTrackId: targetId,
        targetEffectInstanceId: effectInstanceId,
        gain: 1.0,
        preFader: false,
        enabled: true,
      }
      const result = await addRoute(sourceId, payload)
      if (result === false || result?.ok === false) {
        const reason = result?.reason || 'rejected'
        const error = mapSidechainRouteError(reason)
        if (previousRoute) {
          try {
            await addRoute(previousRoute.sourceTrackId, {
              targetTrackId: previousRoute.targetTrackId,
              targetEffectInstanceId: previousRoute.targetEffectInstanceId,
              gain: previousRoute.gain,
              preFader: previousRoute.preFader,
              enabled: previousRoute.enabled,
            })
          } catch {}
        }
        await get().refreshRouting()
        setError(error)
        return { ok: false, reason, error, externalEnabled: true }
      }

      await get().refreshRouting()
      clearError()
      timelineEvents.dispatchEvent(new Event('timeline-routing-changed'))
      return {
        ok: true,
        externalEnabled: true,
        routeId: result?.routeId,
      }
    } catch (e) {
      ;(options.warn ?? console.warn)?.('[mixerStore] setCompressorExternalSidechain failed:', e?.message ?? e)
      if (previousRoute) {
        try {
          await addRoute(previousRoute.sourceTrackId, {
            targetTrackId: previousRoute.targetTrackId,
            targetEffectInstanceId: previousRoute.targetEffectInstanceId,
            gain: previousRoute.gain,
            preFader: previousRoute.preFader,
            enabled: previousRoute.enabled,
          })
        } catch {}
      }
      const error = 'Route rejected'
      await get().refreshRouting()
      setError(error)
      return { ok: false, reason: 'ipc_error', error, externalEnabled: true }
    }
  },

  setCompressorExternalSidechain: async (request = {}, options = {}) =>
    get().setEffectExternalSidechain({ ...request, requireExternalParam: true }, options),

  // One-way sync from timeline fetches — only muted/solo/name/order/routes, NOT vol/pan/spread
  syncFromTimeline: (allTracks, rawAllLayout = null) => {
    if (!Array.isArray(allTracks)) return
    // Clones have no audio (docs/XLETH_CLONE_SPEC.md): no strip, no route, no send.
    const { list, layout: rawLayout } = withoutCloneTracks(allTracks, rawAllLayout)
    set(s => {
      const trackLayout = normalizeTrackLayout(rawLayout ?? s.trackLayout, list)
      const tracks = { ...s.tracks }
      const trackOrder = []
      const outputRoutes = { ...s.outputRoutes }
      const sends = { ...s.sends }
      for (const t of list) {
        trackOrder.push(t.id)
        if (Object.prototype.hasOwnProperty.call(t, 'outputRoute')) {
          outputRoutes[t.id] = normalizeOutputTargetId(t.outputRoute?.targetTrackId)
        } else if (!Object.prototype.hasOwnProperty.call(outputRoutes, t.id)) {
          outputRoutes[t.id] = MASTER_OUTPUT_TARGET_ID
        }
        if (Object.prototype.hasOwnProperty.call(t, 'sends')) {
          sends[t.id] = normalizeSends(t.sends)
        } else if (!Object.prototype.hasOwnProperty.call(sends, t.id)) {
          sends[t.id] = []
        }
        const existing = tracks[t.id]
        if (existing) {
          tracks[t.id] = { ...existing, name: t.name, muted: t.muted, solo: t.solo, visualOnly: t.visualOnly ?? false, type: t.type }
        } else {
          tracks[t.id] = {
            id: t.id, name: t.name,
            volume: t.volume ?? 1.0, pan: t.pan ?? 0.0, spread: t.stereoSpread ?? 1.0,
            muted: t.muted, solo: t.solo, visualOnly: t.visualOnly ?? false, type: t.type,
          }
          if (!peaksSnapshot.tracks[t.id]) {
            peaksSnapshot.tracks[t.id] = createPeakEntry()
          }
        }
      }
      // Remove tracks that no longer exist
      for (const id of Object.keys(tracks)) {
        if (!trackOrder.includes(Number(id))) {
          delete tracks[id]
          delete outputRoutes[id]
          delete sends[id]
        }
      }
      prunePeakSnapshotTracks(peaksSnapshot, trackOrder)
      const nextSidechainRoutes = s.sidechainRoutes.filter((route) =>
        trackOrder.includes(Number(route.sourceTrackId)) &&
        trackOrder.includes(Number(route.targetTrackId)))
      return {
        tracks,
        trackOrder,
        trackLayout,
        outputRoutes,
        sends,
        sidechainRoutes: nextSidechainRoutes,
        routingError: null,
        selectedChainKey: resolveSelectedMixerChainKey(s.selectedChainKey, trackOrder),
      }
    })
  },
}))

// A project load restores volume / pan / width engine-side, and syncFromTimeline never copies
// those (so a refetch cannot fight a fader drag). Without this the strips of a newly loaded
// project kept the previous project's fader positions wherever a track id was reused, whether
// or not the mixer was open. The master's held max peak belongs to the old project too.
globalThis.window?.xleth?.onProjectLoaded?.(() => {
  resetMasterPeakHold()
  useMixerStore.getState().init({ adoptEngine: true })
})

// An undo or redo can move a fader, a pan or a send, and the strips otherwise keep the
// value they last set.
timelineEvents.addEventListener('timeline-tracks-changed', (e) => {
  if (e.detail?.history) useMixerStore.getState().init({ adoptEngine: true })
})

// The focused track's chain is the one Devices and the mixer show. Here, not in MixerPanel:
// with the mixer closed, Devices kept editing the previously focused track.
onTrackFocusRequest((trackId) => {
  const { tracks, setSelectedChainKey } = useMixerStore.getState()
  if (tracks[trackId]) setSelectedChainKey(String(trackId))
})

export default useMixerStore
