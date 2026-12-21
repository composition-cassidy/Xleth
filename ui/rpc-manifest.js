'use strict';

// ── RPC method manifest — single source of truth for the RPC surface ─────────
// AUDIT.md S1. One entry here wires all five layers that used to be
// hand-maintained per method: the preload wrapper, the ipcMain channel, the
// worker method string, the addon export, and the engine dispatch line.
// See docs/rpc-manifest.md for the design and the migration plan.
//
// Consumed by:
//   ui/preload.js                    — attachRpcWrappers() builds window.xleth.* wrappers
//   ui/electron-main/rpc-registry.js — registers ipcMain.handle() channels
//   scripts/generate-rpc-registries.js — emits bridge/src/XlethRpcExports.inc and
//                                        engine/src/XlethRpcDispatch.inc (checked in;
//                                        staleness enforced by bridge/test_rpc_manifest.js)
//
// Entry fields:
//   method   — worker message string == addon export name == engine dispatch name
//   channels — ipcMain.handle channel(s) routed to this method (phase0 legacy
//              surfaces map two channels to one method, e.g. getFrameRGBA)
//   api      — window.xleth wrapper path(s) → which channel each invokes
//   handler  — C++ handler symbol inside engine/src/XlethEngineService.cpp
//   returns  — 'value' | 'void': shape of the generated dispatch wrapper
//   binary   — null | 'frame' | 'midiImport'. Binary transport handling stays
//              EXPLICIT in ui/addon-worker.js (frames as Buffer sends, ArrayBuffer
//              conversion); this field only declares which methods those explicit
//              branches apply to. Do not genericize the binary paths.
//   graph    — (optional) 'track' | 'master'. Declares a graph mutation: after
//              the worker call resolves, main.js broadcasts xleth:graph:changed
//              to every renderer, keyed by trackKey (first IPC arg is the
//              trackId) or masterKey ('master'). rpc-registry.js maps the value
//              to the canonical key fn (exported by electron-main/effects.js)
//              and registers through main.js's graphHandler instead of plain
//              safeHandler. Like `binary`, this is declarative metadata — the
//              broadcast logic itself stays in main.js, unchanged. Absent
//              (or null) means plain pass-through.
//
// Methods with per-call logic in main.js (arg fixups, dialogs, progress
// intervals) do NOT belong here — only pure pass-throughs migrate. The one
// sanctioned exception is the `graph` broadcast above: it is a fixed,
// declarative post-call side effect shared by every chain/wire mutation, not
// per-method business logic.

const METHODS = [
  {
    method: 'timeline_getBPM',
    channels: ['xleth:timeline:getBPM'],
    api: { 'timeline.getBPM': 'xleth:timeline:getBPM' },
    handler: 'Timeline_GetBPM',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getTempoLocked',
    channels: ['xleth:timeline:getTempoLocked'],
    api: { 'timeline.getTempoLocked': 'xleth:timeline:getTempoLocked' },
    handler: 'Timeline_GetTempoLocked',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setBPM',
    channels: ['xleth:timeline:setBPM'],
    api: { 'timeline.setBPM': 'xleth:timeline:setBPM' },
    handler: 'Timeline_SetBPM',
    returns: 'void',
    binary: null,
  },
  {
    // Phase 0 legacy frame fetch (per-call RGBA over IPC; the hot path is the
    // shm mapping, not this). Two legacy channels and four wrapper paths all
    // funnel into the one worker method — its Buffer 'frame' send stays
    // hand-written in addon-worker.js.
    method: 'getFrameRGBA',
    channels: ['xleth:currentFrame', 'xleth:frameRGBA'],
    api: {
      'getCurrentFrame':      'xleth:currentFrame',
      'getFrameRGBA':         'xleth:frameRGBA',
      'video.getFrameBuffer': 'xleth:currentFrame',
      'video.getFrameRGBA':   'xleth:frameRGBA',
    },
    handler: 'GetCurrentFrameRGBA',
    returns: 'value',
    binary: 'frame',
  },
  // ── Undo / redo (AUDIT.md S1 slice 2) ──
  {
    method: 'undo_undo',
    channels: ['xleth:undo:undo'],
    api: { 'undo.undo': 'xleth:undo:undo' },
    handler: 'Undo_Undo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_redo',
    channels: ['xleth:undo:redo'],
    api: { 'undo.redo': 'xleth:undo:redo' },
    handler: 'Undo_Redo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_canUndo',
    channels: ['xleth:undo:canUndo'],
    api: { 'undo.canUndo': 'xleth:undo:canUndo' },
    handler: 'Undo_CanUndo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_canRedo',
    channels: ['xleth:undo:canRedo'],
    api: { 'undo.canRedo': 'xleth:undo:canRedo' },
    handler: 'Undo_CanRedo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_getUndoDescription',
    channels: ['xleth:undo:getUndoDescription'],
    api: { 'undo.getUndoDescription': 'xleth:undo:getUndoDescription' },
    handler: 'Undo_GetUndoDescription',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_getRedoDescription',
    channels: ['xleth:undo:getRedoDescription'],
    api: { 'undo.getRedoDescription': 'xleth:undo:getRedoDescription' },
    handler: 'Undo_GetRedoDescription',
    returns: 'value',
    binary: null,
  },
  // A gesture made of several calls is one undo entry between these two.
  {
    method: 'undo_beginGroup',
    channels: ['xleth:undo:beginGroup'],
    api: { 'undo.beginGroup': 'xleth:undo:beginGroup' },
    handler: 'Undo_BeginGroup',
    returns: 'value',
    binary: null,
  },
  // The pointer went down / up anywhere: one press is one undo entry for the live
  // control it drags (fader, knob).
  {
    method: 'undo_setGesture',
    channels: ['xleth:undo:setGesture'],
    api: { 'undo.setGesture': 'xleth:undo:setGesture' },
    handler: 'Undo_SetGesture',
    returns: 'value',
    binary: null,
  },
  {
    method: 'undo_endGroup',
    channels: ['xleth:undo:endGroup'],
    api: { 'undo.endGroup': 'xleth:undo:endGroup' },
    handler: 'Undo_EndGroup',
    returns: 'value',
    binary: null,
  },

  // ── Phase 0 transport / status compatibility (AUDIT.md S1) ───────────────
  {
    method: 'play',
    channels: ['xleth:play'],
    api: { play: 'xleth:play', 'transport.play': 'xleth:play' },
    handler: 'Play',
    returns: 'void',
    binary: null,
  },
  {
    method: 'stop',
    channels: ['xleth:stop'],
    api: { stop: 'xleth:stop', 'transport.stop': 'xleth:stop' },
    handler: 'Stop',
    returns: 'void',
    binary: null,
  },
  {
    method: 'pause',
    channels: ['xleth:pause'],
    api: { pause: 'xleth:pause', 'transport.pause': 'xleth:pause' },
    handler: 'Pause',
    returns: 'void',
    binary: null,
  },
  {
    method: 'getTransportState',
    channels: ['xleth:transportState'],
    api: {
      getTransportState: 'xleth:transportState',
      'transport.getState': 'xleth:transportState',
    },
    handler: 'GetTransportState',
    returns: 'value',
    binary: null,
  },
  {
    method: 'proxy_getStatus',
    channels: ['xleth:proxy:getStatus'],
    api: { 'proxy.getStatus': 'xleth:proxy:getStatus' },
    handler: 'Proxy_GetStatus',
    returns: 'value',
    binary: null,
  },
  {
    method: 'proxy_getCodec',
    channels: ['xleth:proxy:getCodec'],
    api: { 'proxy.getCodec': 'xleth:proxy:getCodec' },
    handler: 'Proxy_GetCodec',
    returns: 'value',
    binary: null,
  },
  {
    // Returns the resulting { requested, effective, h264Available } state, so a
    // caller can confirm the call really reached the engine.
    method: 'proxy_setCodec',
    channels: ['xleth:proxy:setCodec'],
    api: { 'proxy.setCodec': 'xleth:proxy:setCodec' },
    handler: 'Proxy_SetCodec',
    returns: 'value',
    binary: null,
  },
  {
    method: 'posterPrepass_getStatus',
    channels: ['xleth:posterPrepass:getStatus'],
    api: { 'posterPrepass.getStatus': 'xleth:posterPrepass:getStatus' },
    handler: 'PosterPrepass_GetStatus',
    returns: 'value',
    binary: null,
  },
  {
    method: 'posterPrepass_skip',
    channels: ['xleth:posterPrepass:skip'],
    api: { 'posterPrepass.skip': 'xleth:posterPrepass:skip' },
    handler: 'PosterPrepass_Skip',
    returns: 'void',
    binary: null,
  },
  {
    method: 'getSyncStats',
    channels: ['xleth:syncStats'],
    api: { getSyncStats: 'xleth:syncStats', 'sync.getStats': 'xleth:syncStats' },
    handler: 'GetSyncStats',
    returns: 'value',
    binary: null,
  },
  {
    method: 'setVideoResolution',
    channels: ['xleth:setVideoResolution'],
    api: {
      setVideoResolution: 'xleth:setVideoResolution',
      'video.setResolution': 'xleth:setVideoResolution',
    },
    handler: 'SetVideoResolution',
    returns: 'void',
    binary: null,
  },

  // ── Transport (Phase 1 extension) (AUDIT.md S1 slice 2) ──────────────────
  {
    method: 'transport_seek',
    channels: ['xleth:transport:seek'],
    api: { 'transport.seek': 'xleth:transport:seek' },
    handler: 'Transport_Seek',
    returns: 'void',
    binary: null,
  },

  // ── Timeline queries + single-entity mutations (AUDIT.md S1 slice 2) ──
  {
    method: 'timeline_getDeclickMs',
    channels: ['xleth:timeline:getDeclickMs'],
    api: { 'timeline.getDeclickMs': 'xleth:timeline:getDeclickMs' },
    handler: 'Timeline_GetDeclickMs',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getGlobalStretchMethod',
    channels: ['xleth:timeline:getGlobalStretchMethod'],
    api: { 'timeline.getGlobalStretchMethod': 'xleth:timeline:getGlobalStretchMethod' },
    handler: 'Timeline_GetGlobalStretchMethod',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getSources',
    channels: ['xleth:timeline:getSources'],
    api: { 'timeline.getSources': 'xleth:timeline:getSources' },
    handler: 'Timeline_GetSources',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getRegions',
    channels: ['xleth:timeline:getRegions'],
    api: { 'timeline.getRegions': 'xleth:timeline:getRegions' },
    handler: 'Timeline_GetRegions',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getRegionsByLabel',
    channels: ['xleth:timeline:getRegionsByLabel'],
    api: { 'timeline.getRegionsByLabel': 'xleth:timeline:getRegionsByLabel' },
    handler: 'Timeline_GetRegionsByLabel',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getTracks',
    channels: ['xleth:timeline:getTracks'],
    api: { 'timeline.getTracks': 'xleth:timeline:getTracks' },
    handler: 'Timeline_GetTracks',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getTrackLayout',
    channels: ['xleth:timeline:getTrackLayout'],
    api: { 'timeline.getTrackLayout': 'xleth:timeline:getTrackLayout' },
    handler: 'Timeline_GetTrackLayout',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getClips',
    channels: ['xleth:timeline:getClips'],
    api: { 'timeline.getClips': 'xleth:timeline:getClips' },
    handler: 'Timeline_GetClips',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getClipsOnTrack',
    channels: ['xleth:timeline:getClipsOnTrack'],
    api: { 'timeline.getClipsOnTrack': 'xleth:timeline:getClipsOnTrack' },
    handler: 'Timeline_GetClipsOnTrack',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getClipsInRange',
    channels: ['xleth:timeline:getClipsInRange'],
    api: { 'timeline.getClipsInRange': 'xleth:timeline:getClipsInRange' },
    handler: 'Timeline_GetClipsInRange',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getLoopRegion',
    channels: ['xleth:timeline:getLoopRegion'],
    api: { 'timeline.getLoopRegion': 'xleth:timeline:getLoopRegion' },
    handler: 'Timeline_GetLoopRegion',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getRouting',
    channels: ['xleth:timeline:getRouting'],
    api: { 'timeline.getRouting': 'xleth:timeline:getRouting' },
    handler: 'Timeline_GetRouting',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPreviewResolutionScale',
    channels: ['xleth:timeline:getPreviewResolutionScale'],
    api: { 'timeline.getPreviewResolutionScale': 'xleth:timeline:getPreviewResolutionScale' },
    handler: 'Timeline_GetPreviewResolutionScale',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPreviewEffectsBypass',
    channels: ['xleth:timeline:getPreviewEffectsBypass'],
    api: { 'timeline.getPreviewEffectsBypass': 'xleth:timeline:getPreviewEffectsBypass' },
    handler: 'Timeline_GetPreviewEffectsBypass',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPreviewResolutionAutoMode',
    channels: ['xleth:timeline:getPreviewResolutionAutoMode'],
    api: { 'timeline.getPreviewResolutionAutoMode': 'xleth:timeline:getPreviewResolutionAutoMode' },
    handler: 'Timeline_GetPreviewResolutionAutoMode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPreviewPosterMode',
    channels: ['xleth:timeline:getPreviewPosterMode'],
    api: { 'timeline.getPreviewPosterMode': 'xleth:timeline:getPreviewPosterMode' },
    handler: 'Timeline_GetPreviewPosterMode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getVisualEffectChain',
    channels: ['xleth:timeline:getVisualEffectChain'],
    api: { 'timeline.getVisualEffectChain': 'xleth:timeline:getVisualEffectChain' },
    handler: 'Timeline_GetVisualEffectChain',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setDeclickMs',
    channels: ['xleth:timeline:setDeclickMs'],
    api: { 'timeline.setDeclickMs': 'xleth:timeline:setDeclickMs' },
    handler: 'Timeline_SetDeclickMs',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setGlobalStretchMethod',
    channels: ['xleth:timeline:setGlobalStretchMethod'],
    api: { 'timeline.setGlobalStretchMethod': 'xleth:timeline:setGlobalStretchMethod' },
    handler: 'Timeline_SetGlobalStretchMethod',
    returns: 'void',
    binary: null,
  },
  // Project-wide motion blur for Lens / Roam / Sweep (render/MotionBlur.h).
  // { enabled, shutterAngle }; set merges the fields given and returns the
  // stored, sanitized settings. Zoom/pan/rot has its own, per track, on
  // timeline_setTrackZoomPanRotSettings ("motionBlur").
  {
    method: 'timeline_getMotionBlur',
    channels: ['xleth:timeline:getMotionBlur'],
    api: { 'timeline.getMotionBlur': 'xleth:timeline:getMotionBlur' },
    handler: 'Timeline_GetMotionBlur',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setMotionBlur',
    channels: ['xleth:timeline:setMotionBlur'],
    api: { 'timeline.setMotionBlur': 'xleth:timeline:setMotionBlur' },
    handler: 'Timeline_SetMotionBlur',
    returns: 'value',
    binary: null,
  },
  // Master video channel: effects over the whole picture, each with a keyable
  // Intensity (model/TimelineTypes.h MasterFx). set replaces the whole list in
  // one undo step and returns the stored list.
  {
    method: 'timeline_getMasterFx',
    channels: ['xleth:timeline:getMasterFx'],
    api: { 'timeline.getMasterFx': 'xleth:timeline:getMasterFx' },
    handler: 'Timeline_GetMasterFx',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setMasterFx',
    channels: ['xleth:timeline:setMasterFx'],
    api: { 'timeline.setMasterFx': 'xleth:timeline:setMasterFx' },
    handler: 'Timeline_SetMasterFx',
    returns: 'value',
    binary: null,
  },
  // ── Color Grade (engine/src/model/ColorGrade.h) ──────────────────────────
  // Colour correction at four levels: Source -> Clip (or Region) -> Layer ->
  // Master. A target is { level: 'source'|'clip'|'region'|'layer'|'master', id }.
  // preview / commit / cancel are one drag: preview writes live with no undo
  // entry, commit ends it as ONE undo step, cancel restores what was there.
  // setMany writes several targets as one undo step (bulk apply, paste, Auto
  // over a selection). setCompare is preview-only (hold to compare) and is
  // never saved or exported.
  {
    method: 'colorGrade_get',
    channels: ['xleth:colorGrade:get'],
    api: { 'colorGrade.get': 'xleth:colorGrade:get' },
    handler: 'ColorGrade_Get',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_getAll',
    channels: ['xleth:colorGrade:getAll'],
    api: { 'colorGrade.getAll': 'xleth:colorGrade:getAll' },
    handler: 'ColorGrade_GetAll',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_preview',
    channels: ['xleth:colorGrade:preview'],
    api: { 'colorGrade.preview': 'xleth:colorGrade:preview' },
    handler: 'ColorGrade_Preview',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_commit',
    channels: ['xleth:colorGrade:commit'],
    api: { 'colorGrade.commit': 'xleth:colorGrade:commit' },
    handler: 'ColorGrade_Commit',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_cancel',
    channels: ['xleth:colorGrade:cancel'],
    api: { 'colorGrade.cancel': 'xleth:colorGrade:cancel' },
    handler: 'ColorGrade_Cancel',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_setMany',
    channels: ['xleth:colorGrade:setMany'],
    api: { 'colorGrade.setMany': 'xleth:colorGrade:setMany' },
    handler: 'ColorGrade_SetMany',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_analyze',
    channels: ['xleth:colorGrade:analyze'],
    api: { 'colorGrade.analyze': 'xleth:colorGrade:analyze' },
    handler: 'ColorGrade_Analyze',
    returns: 'value',
    binary: null,
  },
  {
    method: 'colorGrade_setCompare',
    channels: ['xleth:colorGrade:setCompare'],
    api: { 'colorGrade.setCompare': 'xleth:colorGrade:setCompare' },
    handler: 'ColorGrade_SetCompare',
    returns: 'void',
    binary: null,
  },
  {
    method: 'colorGrade_checkLut',
    channels: ['xleth:colorGrade:checkLut'],
    api: { 'colorGrade.checkLut': 'xleth:colorGrade:checkLut' },
    handler: 'ColorGrade_CheckLut',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setLoopRegion',
    channels: ['xleth:timeline:setLoopRegion'],
    api: { 'timeline.setLoopRegion': 'xleth:timeline:setLoopRegion' },
    handler: 'Timeline_SetLoopRegion',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTempoLocked',
    channels: ['xleth:timeline:setTempoLocked'],
    api: { 'timeline.setTempoLocked': 'xleth:timeline:setTempoLocked' },
    handler: 'Timeline_SetTempoLocked',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_addTrack',
    channels: ['xleth:timeline:addTrack'],
    api: { 'timeline.addTrack': 'xleth:timeline:addTrack' },
    handler: 'Timeline_AddTrack',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeTrack',
    channels: ['xleth:timeline:removeTrack'],
    api: { 'timeline.removeTrack': 'xleth:timeline:removeTrack' },
    handler: 'Timeline_RemoveTrack',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackMuted',
    channels: ['xleth:timeline:setTrackMuted'],
    api: { 'timeline.setTrackMuted': 'xleth:timeline:setTrackMuted' },
    handler: 'Timeline_SetTrackMuted',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackVisualOnly',
    channels: ['xleth:timeline:setTrackVisualOnly'],
    api: { 'timeline.setTrackVisualOnly': 'xleth:timeline:setTrackVisualOnly' },
    handler: 'Timeline_SetTrackVisualOnly',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackVideoHidden',
    channels: ['xleth:timeline:setTrackVideoHidden'],
    api: { 'timeline.setTrackVideoHidden': 'xleth:timeline:setTrackVideoHidden' },
    handler: 'Timeline_SetTrackVideoHidden',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackSolo',
    channels: ['xleth:timeline:setTrackSolo'],
    api: { 'timeline.setTrackSolo': 'xleth:timeline:setTrackSolo' },
    handler: 'Timeline_SetTrackSolo',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackOrder',
    channels: ['xleth:timeline:setTrackOrder'],
    api: { 'timeline.setTrackOrder': 'xleth:timeline:setTrackOrder' },
    handler: 'Timeline_SetTrackOrder',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackLayout',
    channels: ['xleth:timeline:setTrackLayout'],
    api: { 'timeline.setTrackLayout': 'xleth:timeline:setTrackLayout' },
    handler: 'Timeline_SetTrackLayout',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_createTrackFolder',
    channels: ['xleth:timeline:createTrackFolder'],
    api: { 'timeline.createTrackFolder': 'xleth:timeline:createTrackFolder' },
    handler: 'Timeline_CreateTrackFolder',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackFolderName',
    channels: ['xleth:timeline:setTrackFolderName'],
    api: { 'timeline.setTrackFolderName': 'xleth:timeline:setTrackFolderName' },
    handler: 'Timeline_SetTrackFolderName',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackFolderCollapsed',
    channels: ['xleth:timeline:setTrackFolderCollapsed'],
    api: { 'timeline.setTrackFolderCollapsed': 'xleth:timeline:setTrackFolderCollapsed' },
    handler: 'Timeline_SetTrackFolderCollapsed',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeTrackFolder',
    channels: ['xleth:timeline:removeTrackFolder'],
    api: { 'timeline.removeTrackFolder': 'xleth:timeline:removeTrackFolder' },
    handler: 'Timeline_RemoveTrackFolder',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackOutputRoute',
    channels: ['xleth:timeline:setTrackOutputRoute'],
    api: { 'timeline.setTrackOutputRoute': 'xleth:timeline:setTrackOutputRoute' },
    handler: 'Timeline_SetTrackOutputRoute',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackRoutes',
    channels: ['xleth:timeline:setTrackRoutes'],
    api: { 'timeline.setTrackRoutes': 'xleth:timeline:setTrackRoutes' },
    handler: 'Timeline_SetTrackRoutes',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackSendGain',
    channels: ['xleth:timeline:setTrackSendGain'],
    api: { 'timeline.setTrackSendGain': 'xleth:timeline:setTrackSendGain' },
    handler: 'Timeline_SetTrackSendGain',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_addSidechainRoute',
    channels: ['xleth:timeline:addSidechainRoute'],
    api: { 'timeline.addSidechainRoute': 'xleth:timeline:addSidechainRoute' },
    handler: 'Timeline_AddSidechainRoute',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeSidechainRoute',
    channels: ['xleth:timeline:removeSidechainRoute'],
    api: { 'timeline.removeSidechainRoute': 'xleth:timeline:removeSidechainRoute' },
    handler: 'Timeline_RemoveSidechainRoute',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setSidechainRouteParams',
    channels: ['xleth:timeline:setSidechainRouteParams'],
    api: { 'timeline.setSidechainRouteParams': 'xleth:timeline:setSidechainRouteParams' },
    handler: 'Timeline_SetSidechainRouteParams',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackName',
    channels: ['xleth:timeline:setTrackName'],
    api: { 'timeline.setTrackName': 'xleth:timeline:setTrackName' },
    handler: 'Timeline_SetTrackName',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackFxMode',
    channels: ['xleth:timeline:setTrackFxMode'],
    api: { 'timeline.setTrackFxMode': 'xleth:timeline:setTrackFxMode' },
    handler: 'Timeline_SetTrackFxMode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackGraphState',
    channels: ['xleth:timeline:setTrackGraphState'],
    api: { 'timeline.setTrackGraphState': 'xleth:timeline:setTrackGraphState' },
    handler: 'Timeline_SetTrackGraphState',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setPatternName',
    channels: ['xleth:timeline:setPatternName'],
    api: { 'timeline.setPatternName': 'xleth:timeline:setPatternName' },
    handler: 'Timeline_SetPatternName',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPatternRegion',
    channels: ['xleth:timeline:setPatternRegion'],
    api: { 'timeline.setPatternRegion': 'xleth:timeline:setPatternRegion' },
    handler: 'Timeline_SetPatternRegion',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_convertToPatternTrack',
    channels: ['xleth:timeline:convertToPatternTrack'],
    api: { 'timeline.convertToPatternTrack': 'xleth:timeline:convertToPatternTrack' },
    handler: 'Timeline_ConvertToPatternTrack',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_convertToClipTrack',
    channels: ['xleth:timeline:convertToClipTrack'],
    api: { 'timeline.convertToClipTrack': 'xleth:timeline:convertToClipTrack' },
    handler: 'Timeline_ConvertToClipTrack',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVideoFlipConfig',
    channels: ['xleth:timeline:setVideoFlipConfig'],
    api: { 'timeline.setVideoFlipConfig': 'xleth:timeline:setVideoFlipConfig' },
    handler: 'Timeline_SetVideoFlipConfig',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVideoHoldLastFrame',
    channels: ['xleth:timeline:setVideoHoldLastFrame'],
    api: { 'timeline.setVideoHoldLastFrame': 'xleth:timeline:setVideoHoldLastFrame' },
    handler: 'Timeline_SetVideoHoldLastFrame',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVideoHoldLastFrameThreshold',
    channels: ['xleth:timeline:setVideoHoldLastFrameThreshold'],
    api: { 'timeline.setVideoHoldLastFrameThreshold': 'xleth:timeline:setVideoHoldLastFrameThreshold' },
    handler: 'Timeline_SetVideoHoldLastFrameThreshold',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVideoHoldBehavior',
    channels: ['xleth:timeline:setVideoHoldBehavior'],
    api: { 'timeline.setVideoHoldBehavior': 'xleth:timeline:setVideoHoldBehavior' },
    handler: 'Timeline_SetVideoHoldBehavior',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackCornerRadius',
    channels: ['xleth:timeline:setTrackCornerRadius'],
    api: { 'timeline.setTrackCornerRadius': 'xleth:timeline:setTrackCornerRadius' },
    handler: 'Timeline_SetTrackCornerRadius',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackGapScaleOverride',
    channels: ['xleth:timeline:setTrackGapScaleOverride'],
    api: { 'timeline.setTrackGapScaleOverride': 'xleth:timeline:setTrackGapScaleOverride' },
    handler: 'Timeline_SetTrackGapScaleOverride',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackSubdivisionFactor',
    channels: ['xleth:timeline:setTrackSubdivisionFactor'],
    api: { 'timeline.setTrackSubdivisionFactor': 'xleth:timeline:setTrackSubdivisionFactor' },
    handler: 'Timeline_SetTrackSubdivisionFactor',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackColor',
    channels: ['xleth:timeline:setTrackColor'],
    api: { 'timeline.setTrackColor': 'xleth:timeline:setTrackColor' },
    handler: 'Timeline_SetTrackColor',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackBounceSettings',
    channels: ['xleth:timeline:setTrackBounceSettings'],
    api: { 'timeline.setTrackBounceSettings': 'xleth:timeline:setTrackBounceSettings' },
    handler: 'Timeline_SetTrackBounceSettings',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackZoomPanRotSettings',
    channels: ['xleth:timeline:setTrackZoomPanRotSettings'],
    api: { 'timeline.setTrackZoomPanRotSettings': 'xleth:timeline:setTrackZoomPanRotSettings' },
    handler: 'Timeline_SetTrackZoomPanRotSettings',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackZprTracks',
    channels: ['xleth:timeline:setTrackZprTracks'],
    api: { 'timeline.setTrackZprTracks': 'xleth:timeline:setTrackZprTracks' },
    handler: 'Timeline_SetTrackZprTracks',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackPingPongSettings',
    channels: ['xleth:timeline:setTrackPingPongSettings'],
    api: { 'timeline.setTrackPingPongSettings': 'xleth:timeline:setTrackPingPongSettings' },
    handler: 'Timeline_SetTrackPingPongSettings',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackSlideNoteEffect',
    channels: ['xleth:timeline:setTrackSlideNoteEffect'],
    api: { 'timeline.setTrackSlideNoteEffect': 'xleth:timeline:setTrackSlideNoteEffect' },
    handler: 'Timeline_SetTrackSlideNoteEffect',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackNoteFade',
    channels: ['xleth:timeline:setTrackNoteFade'],
    api: { 'timeline.setTrackNoteFade': 'xleth:timeline:setTrackNoteFade' },
    handler: 'Timeline_SetTrackNoteFade',
    returns: 'void',
    binary: null,
  },
  // ── Lens + Roam (docs/XLETH_LENS_ROAM_SPEC.md, P3) ──
  // Each setter/reset is one undo command; no streaming path (drags preview
  // locally and commit once on mouseup). Renderer entry point:
  // ui/src/lensRoam/lensRoamApi.js.
  {
    method: 'timeline_setClipLens',
    channels: ['xleth:timeline:setClipLens'],
    api: { 'timeline.setClipLens': 'xleth:timeline:setClipLens' },
    handler: 'Timeline_SetClipLens',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_resetClipLens',
    channels: ['xleth:timeline:resetClipLens'],
    api: { 'timeline.resetClipLens': 'xleth:timeline:resetClipLens' },
    handler: 'Timeline_ResetClipLens',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackLens',
    channels: ['xleth:timeline:setTrackLens'],
    api: { 'timeline.setTrackLens': 'xleth:timeline:setTrackLens' },
    handler: 'Timeline_SetTrackLens',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_resetTrackLens',
    channels: ['xleth:timeline:resetTrackLens'],
    api: { 'timeline.resetTrackLens': 'xleth:timeline:resetTrackLens' },
    handler: 'Timeline_ResetTrackLens',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackRoam',
    channels: ['xleth:timeline:setTrackRoam'],
    api: { 'timeline.setTrackRoam': 'xleth:timeline:setTrackRoam' },
    handler: 'Timeline_SetTrackRoam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_resetTrackRoam',
    channels: ['xleth:timeline:resetTrackRoam'],
    api: { 'timeline.resetTrackRoam': 'xleth:timeline:resetTrackRoam' },
    handler: 'Timeline_ResetTrackRoam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getLensRoam',
    channels: ['xleth:timeline:getLensRoam'],
    api: { 'timeline.getLensRoam': 'xleth:timeline:getLensRoam' },
    handler: 'Timeline_GetLensRoam',
    returns: 'value',
    binary: null,
  },
  // ── Lens + Roam P8: per-note overrides ({patternId, noteId}), hit curve, presets ──
  {
    method: 'timeline_setNoteLensMode',
    channels: ['xleth:timeline:setNoteLensMode'],
    api: { 'timeline.setNoteLensMode': 'xleth:timeline:setNoteLensMode' },
    handler: 'Timeline_SetNoteLensMode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setNoteLensKeys',
    channels: ['xleth:timeline:setNoteLensKeys'],
    api: { 'timeline.setNoteLensKeys': 'xleth:timeline:setNoteLensKeys' },
    handler: 'Timeline_SetNoteLensKeys',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_revertNotesToFollow',
    channels: ['xleth:timeline:revertNotesToFollow'],
    api: { 'timeline.revertNotesToFollow': 'xleth:timeline:revertNotesToFollow' },
    handler: 'Timeline_RevertNotesToFollow',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setHitCurve',
    channels: ['xleth:timeline:setHitCurve'],
    api: { 'timeline.setHitCurve': 'xleth:timeline:setHitCurve' },
    handler: 'Timeline_SetHitCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_applyHitPreset',
    channels: ['xleth:timeline:applyHitPreset'],
    api: { 'timeline.applyHitPreset': 'xleth:timeline:applyHitPreset' },
    handler: 'Timeline_ApplyHitPreset',
    returns: 'value',
    binary: null,
  },
  // ── Lens + Roam P10: Track Roam keys (TimelineTicks) ──
  {
    method: 'timeline_setTrackRoamKeys',
    channels: ['xleth:timeline:setTrackRoamKeys'],
    api: { 'timeline.setTrackRoamKeys': 'xleth:timeline:setTrackRoamKeys' },
    handler: 'Timeline_SetTrackRoamKeys',
    returns: 'value',
    binary: null,
  },
  // ── Landing (docs/XLETH_LANDING_SPEC.md, P4) ──
  // Per-track moves owned by a snapshot cue, ending on its pin. Both return the
  // post-mutation cue list (the shape listCues returns; a cue carries `landings`
  // only when it has some). Like every other cue edit they are not on the
  // UndoManager. No streaming path: a drag previews locally and commits one
  // setCueLandings on release. The older cue RPCs (addCue, setCueTransition, ...)
  // are still hand-wired in grid-layout.js / preload.js / XlethAddon.cpp; these
  // two are pure pass-throughs, so they are declared here and nowhere else.
  {
    method: 'timeline_setCueLandings',
    channels: ['xleth:timeline:setCueLandings'],
    api: { 'timeline.setCueLandings': 'xleth:timeline:setCueLandings' },
    handler: 'Timeline_SetCueLandings',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_reflowCueLandings',
    channels: ['xleth:timeline:reflowCueLandings'],
    api: { 'timeline.reflowCueLandings': 'xleth:timeline:reflowCueLandings' },
    handler: 'Timeline_ReflowCueLandings',
    returns: 'value',
    binary: null,
  },
  // ── Lens + Roam P11: Track Sweep keys (TimelineTicks, a Lens layer) ──
  {
    method: 'timeline_setTrackSweepKeys',
    channels: ['xleth:timeline:setTrackSweepKeys'],
    api: { 'timeline.setTrackSweepKeys': 'xleth:timeline:setTrackSweepKeys' },
    handler: 'Timeline_SetTrackSweepKeys',
    returns: 'value',
    binary: null,
  },
  // ── Motion view: video effect param keys (TimelineTicks, uid + params index) ──
  {
    method: 'timeline_setTrackFxKeys',
    channels: ['xleth:timeline:setTrackFxKeys'],
    api: { 'timeline.setTrackFxKeys': 'xleth:timeline:setTrackFxKeys' },
    handler: 'Timeline_SetTrackFxKeys',
    returns: 'value',
    binary: null,
  },
  // ── Motion view: Parent and Masks (docs/XLETH_MOTION_VIEW_DESIGN.md 3.1) ──
  {
    method: 'timeline_setTrackParent',
    channels: ['xleth:timeline:setTrackParent'],
    api: { 'timeline.setTrackParent': 'xleth:timeline:setTrackParent' },
    handler: 'Timeline_SetTrackParent',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setTrackMasks',
    channels: ['xleth:timeline:setTrackMasks'],
    api: { 'timeline.setTrackMasks': 'xleth:timeline:setTrackMasks' },
    handler: 'Timeline_SetTrackMasks',
    returns: 'value',
    binary: null,
  },
  // ── Clones (docs/XLETH_CLONE_SPEC.md, engine model/Clone.h) ──
  {
    method: 'timeline_addClone',
    channels: ['xleth:timeline:addClone'],
    api: { 'timeline.addClone': 'xleth:timeline:addClone' },
    handler: 'Timeline_AddClone',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setCloneSettings',
    channels: ['xleth:timeline:setCloneSettings'],
    api: { 'timeline.setCloneSettings': 'xleth:timeline:setCloneSettings' },
    handler: 'Timeline_SetCloneSettings',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_reorderClones',
    channels: ['xleth:timeline:reorderClones'],
    api: { 'timeline.reorderClones': 'xleth:timeline:reorderClones' },
    handler: 'Timeline_ReorderClones',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setNotesVoicePin',
    channels: ['xleth:timeline:setNotesVoicePin'],
    api: { 'timeline.setNotesVoicePin': 'xleth:timeline:setNotesVoicePin' },
    handler: 'Timeline_SetNotesVoicePin',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getVoiceAssignment',
    channels: ['xleth:timeline:getVoiceAssignment'],
    api: { 'timeline.getVoiceAssignment': 'xleth:timeline:getVoiceAssignment' },
    handler: 'Timeline_GetVoiceAssignment',
    returns: 'value',
    binary: null,
  },
  // ── Lens + Roam P9: Clip Track event Lens keys (EventTicks) ──
  {
    method: 'timeline_setClipLensKeys',
    channels: ['xleth:timeline:setClipLensKeys'],
    api: { 'timeline.setClipLensKeys': 'xleth:timeline:setClipLensKeys' },
    handler: 'Timeline_SetClipLensKeys',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setNotesLensKeys',
    channels: ['xleth:timeline:setNotesLensKeys'],
    api: { 'timeline.setNotesLensKeys': 'xleth:timeline:setNotesLensKeys' },
    handler: 'Timeline_SetNotesLensKeys',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getHitPresets',
    channels: ['xleth:timeline:getHitPresets'],
    api: { 'timeline.getHitPresets': 'xleth:timeline:getHitPresets' },
    handler: 'Timeline_GetHitPresets',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setPreviewResolutionScale',
    channels: ['xleth:timeline:setPreviewResolutionScale'],
    api: { 'timeline.setPreviewResolutionScale': 'xleth:timeline:setPreviewResolutionScale' },
    handler: 'Timeline_SetPreviewResolutionScale',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPreviewEffectsBypass',
    channels: ['xleth:timeline:setPreviewEffectsBypass'],
    api: { 'timeline.setPreviewEffectsBypass': 'xleth:timeline:setPreviewEffectsBypass' },
    handler: 'Timeline_SetPreviewEffectsBypass',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPreviewResolutionAutoMode',
    channels: ['xleth:timeline:setPreviewResolutionAutoMode'],
    api: { 'timeline.setPreviewResolutionAutoMode': 'xleth:timeline:setPreviewResolutionAutoMode' },
    handler: 'Timeline_SetPreviewResolutionAutoMode',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPreviewPosterMode',
    channels: ['xleth:timeline:setPreviewPosterMode'],
    api: { 'timeline.setPreviewPosterMode': 'xleth:timeline:setPreviewPosterMode' },
    handler: 'Timeline_SetPreviewPosterMode',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setNoteSlide',
    channels: ['xleth:timeline:setNoteSlide'],
    api: { 'timeline.setNoteSlide': 'xleth:timeline:setNoteSlide' },
    handler: 'Timeline_SetNoteSlide',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_addVisualEffect',
    channels: ['xleth:timeline:addVisualEffect'],
    api: { 'timeline.addVisualEffect': 'xleth:timeline:addVisualEffect' },
    handler: 'Timeline_AddVisualEffect',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeVisualEffect',
    channels: ['xleth:timeline:removeVisualEffect'],
    api: { 'timeline.removeVisualEffect': 'xleth:timeline:removeVisualEffect' },
    handler: 'Timeline_RemoveVisualEffect',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_reorderVisualEffect',
    channels: ['xleth:timeline:reorderVisualEffect'],
    api: { 'timeline.reorderVisualEffect': 'xleth:timeline:reorderVisualEffect' },
    handler: 'Timeline_ReorderVisualEffect',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVisualEffectParam',
    channels: ['xleth:timeline:setVisualEffectParam'],
    api: { 'timeline.setVisualEffectParam': 'xleth:timeline:setVisualEffectParam' },
    handler: 'Timeline_SetVisualEffectParam',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setVisualEffectBypassed',
    channels: ['xleth:timeline:setVisualEffectBypassed'],
    api: { 'timeline.setVisualEffectBypassed': 'xleth:timeline:setVisualEffectBypassed' },
    handler: 'Timeline_SetVisualEffectBypassed',
    returns: 'void',
    binary: null,
  },
  {
    // Preview-only, non-undoable whole-chain mute for the chroma-key eyedropper
    // (ChainableEffectParams.jsx). Not persisted, not seen by export — see
    // Timeline::setVisualEffectChainPreviewMuted / FrameCollector's
    // applyPreviewEffectMute. Do not route this through UndoManager.
    method: 'timeline_setVisualEffectChainPreviewMuted',
    channels: ['xleth:timeline:setVisualEffectChainPreviewMuted'],
    api: { 'timeline.setVisualEffectChainPreviewMuted': 'xleth:timeline:setVisualEffectChainPreviewMuted' },
    handler: 'Timeline_SetVisualEffectChainPreviewMuted',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setTrackVisualEffectChainOrder',
    channels: ['xleth:timeline:setTrackVisualEffectChainOrder'],
    api: { 'timeline.setTrackVisualEffectChainOrder': 'xleth:timeline:setTrackVisualEffectChainOrder' },
    handler: 'Timeline_SetTrackVisualEffectChainOrder',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_addClip',
    channels: ['xleth:timeline:addClip'],
    api: { 'timeline.addClip': 'xleth:timeline:addClip' },
    handler: 'Timeline_AddClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeClip',
    channels: ['xleth:timeline:removeClip'],
    api: { 'timeline.removeClip': 'xleth:timeline:removeClip' },
    handler: 'Timeline_RemoveClip',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_moveClip',
    channels: ['xleth:timeline:moveClip'],
    api: { 'timeline.moveClip': 'xleth:timeline:moveClip' },
    handler: 'Timeline_MoveClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_resizeClip',
    channels: ['xleth:timeline:resizeClip'],
    api: { 'timeline.resizeClip': 'xleth:timeline:resizeClip' },
    handler: 'Timeline_ResizeClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_resizeClipLeft',
    channels: ['xleth:timeline:resizeClipLeft'],
    api: { 'timeline.resizeClipLeft': 'xleth:timeline:resizeClipLeft' },
    handler: 'Timeline_ResizeClipLeft',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_stretchClip',
    channels: ['xleth:timeline:stretchClip'],
    api: { 'timeline.stretchClip': 'xleth:timeline:stretchClip' },
    handler: 'Timeline_StretchClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_stretchClipLeft',
    channels: ['xleth:timeline:stretchClipLeft'],
    api: { 'timeline.stretchClipLeft': 'xleth:timeline:stretchClipLeft' },
    handler: 'Timeline_StretchClipLeft',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_pitchShiftClip',
    channels: ['xleth:timeline:pitchShiftClip'],
    api: { 'timeline.pitchShiftClip': 'xleth:timeline:pitchShiftClip' },
    handler: 'Timeline_PitchShiftClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_reverseClip',
    channels: ['xleth:timeline:reverseClip'],
    api: { 'timeline.reverseClip': 'xleth:timeline:reverseClip' },
    handler: 'Timeline_ReverseClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setClipParams',
    channels: ['xleth:timeline:setClipParams'],
    api: { 'timeline.setClipParams': 'xleth:timeline:setClipParams' },
    handler: 'Timeline_SetClipParams',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_beginClipControlEdit',
    channels: ['xleth:timeline:beginClipControlEdit'],
    api: { 'timeline.beginClipControlEdit': 'xleth:timeline:beginClipControlEdit' },
    handler: 'Timeline_BeginClipControlEdit',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_previewClipControlEdit',
    channels: ['xleth:timeline:previewClipControlEdit'],
    api: { 'timeline.previewClipControlEdit': 'xleth:timeline:previewClipControlEdit' },
    handler: 'Timeline_PreviewClipControlEdit',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_commitClipControlEdit',
    channels: ['xleth:timeline:commitClipControlEdit'],
    api: { 'timeline.commitClipControlEdit': 'xleth:timeline:commitClipControlEdit' },
    handler: 'Timeline_CommitClipControlEdit',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_cancelClipControlEdit',
    channels: ['xleth:timeline:cancelClipControlEdit'],
    api: { 'timeline.cancelClipControlEdit': 'xleth:timeline:cancelClipControlEdit' },
    handler: 'Timeline_CancelClipControlEdit',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setClipModulation',
    channels: ['xleth:timeline:setClipModulation'],
    api: { 'timeline.setClipModulation': 'xleth:timeline:setClipModulation' },
    handler: 'Timeline_SetClipModulation',
    returns: 'value',
    binary: null,
  },
  {
    // Manifest-eligible for the same reason as timeline_addPatternBlocksBatch:
    // the batching lives entirely in the engine handler and every JS layer is a
    // single-arg pass-through.
    method: 'timeline_setClipModulationBatch',
    channels: ['xleth:timeline:setClipModulationBatch'],
    api: { 'timeline.setClipModulationBatch': 'xleth:timeline:setClipModulationBatch' },
    handler: 'Timeline_SetClipModulationBatch',
    returns: 'value',
    binary: null,
  },

  // ── Project lifecycle (AUDIT.md S1 slice 3) ──
  // Pure engine pass-throughs from ui/electron-main/project.js. project.load /
  // project.newBlank are NOT here: they own per-call main-process logic (broadcast
  // xleth:project-loaded to all renderers + restartAutosaveTimer, and newBlank also
  // reads the settings default to build its arg). The xleth:dialog:* handlers own
  // Electron dialogs, not engine calls, and stay hand-written too. All engine
  // handlers below dispatch with the value shape (return Handler(info).raw()).
  {
    method: 'project_create',
    channels: ['xleth:project:create'],
    api: { 'project.create': 'xleth:project:create' },
    handler: 'Project_Create',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_save',
    channels: ['xleth:project:save'],
    api: { 'project.save': 'xleth:project:save' },
    handler: 'Project_Save',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_saveAs',
    channels: ['xleth:project:saveAs'],
    api: { 'project.saveAs': 'xleth:project:saveAs' },
    handler: 'Project_SaveAs',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_hasProjectDir',
    channels: ['xleth:project:hasProjectDir'],
    api: { 'project.hasProjectDir': 'xleth:project:hasProjectDir' },
    handler: 'Project_HasProjectDir',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_importSource',
    channels: ['xleth:project:importSource'],
    api: { 'project.importSource': 'xleth:project:importSource' },
    handler: 'Project_ImportSource',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_removeSource',
    channels: ['xleth:project:removeSource'],
    api: { 'project.removeSource': 'xleth:project:removeSource' },
    handler: 'Project_RemoveSource',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_validateMedia',
    channels: ['xleth:project:validateMedia'],
    api: { 'project.validateMedia': 'xleth:project:validateMedia' },
    handler: 'Project_ValidateMedia',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_relinkSource',
    channels: ['xleth:project:relinkSource'],
    api: { 'project.relinkSource': 'xleth:project:relinkSource' },
    handler: 'Project_RelinkSource',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_relinkRegionAudio',
    channels: ['xleth:project:relinkRegionAudio'],
    api: { 'project.relinkRegionAudio': 'xleth:project:relinkRegionAudio' },
    handler: 'Project_RelinkRegionAudio',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_getInfo',
    channels: ['xleth:project:getInfo'],
    api: { 'project.getInfo': 'xleth:project:getInfo' },
    handler: 'Project_GetInfo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_isDirty',
    channels: ['xleth:project:isDirty'],
    api: { 'project.isDirty': 'xleth:project:isDirty' },
    handler: 'Project_IsDirty',
    returns: 'value',
    binary: null,
  },
  // ── Motion view UI state (design R19): opaque, saved under "motionView",
  // not undoable, not dirtying ──
  {
    method: 'project_getMotionViewState',
    channels: ['xleth:project:getMotionViewState'],
    api: { 'project.getMotionViewState': 'xleth:project:getMotionViewState' },
    handler: 'Project_GetMotionViewState',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_setMotionViewState',
    channels: ['xleth:project:setMotionViewState'],
    api: { 'project.setMotionViewState': 'xleth:project:setMotionViewState' },
    handler: 'Project_SetMotionViewState',
    returns: 'value',
    binary: null,
  },
  {
    // The app setting "Delete regenerable files when closing a project". Returns
    // the value now in force, so a caller can confirm the call reached the engine.
    method: 'project_setPurgeOnClose',
    channels: ['xleth:project:setPurgeOnClose'],
    api: { 'project.setPurgeOnClose': 'xleth:project:setPurgeOnClose' },
    handler: 'Project_SetPurgeOnClose',
    returns: 'value',
    binary: null,
  },
  {
    // null | { projectDir, freedBytes, filesRemoved, filesFailed, categories[] } —
    // the last purge-on-close result, consumed on read.
    method: 'project_takeLastPurge',
    channels: ['xleth:project:takeLastPurge'],
    api: { 'project.takeLastPurge': 'xleth:project:takeLastPurge' },
    handler: 'Project_TakeLastPurge',
    returns: 'value',
    binary: null,
  },
  {
    // Dry run of "Clean up project" for the confirmation dialog. Deletes nothing.
    method: 'project_cleanupScan',
    channels: ['xleth:project:cleanupScan'],
    api: { 'project.cleanupScan': 'xleth:project:cleanupScan' },
    handler: 'Project_CleanupScan',
    returns: 'value',
    binary: null,
  },
  {
    // "Clean up project": delete orphaned + leftover-partial files now.
    method: 'project_cleanupRun',
    channels: ['xleth:project:cleanupRun'],
    api: { 'project.cleanupRun': 'xleth:project:cleanupRun' },
    handler: 'Project_CleanupRun',
    returns: 'value',
    binary: null,
  },
  {
    method: 'project_isExportRunning',
    channels: ['xleth:project:isExportRunning'],
    api: { 'project.isExportRunning': 'xleth:project:isExportRunning' },
    handler: 'Project_IsExportRunning',
    returns: 'value',
    binary: null,
  },

  // ── Patterns / regions / notes (AUDIT.md S1 slice 4) ──
  // Pure engine pass-throughs from ui/electron-main/patterns.js: the region /
  // syllable group, patterns, pattern-blocks, single-note editing, and the
  // read-only .fsc parse. The value/void shape below mirrors each removed hand
  // dispatch line verbatim. EXCLUDED and left hand-written in patterns.js:
  //   • timeline_previewNote — its preload wrapper supplies a velocity=0.8
  //     default the generic attachRpcWrappers forward would drop (behavior
  //     change on a 2-arg call), same disqualifier class as autoTrimClip.
  //   • moveNotesBatch / addNotesBatch / quantizeClipsBatch / resizeNotesBatch —
  //     batch / multi-entry ops, excluded per the timeline.js batch precedent.
  // fsc_parse keeps its own xleth:fsc:* namespace (attachRpcWrappers creates the
  // fsc.* wrapper namespace on demand).
  {
    method: 'timeline_addRegion',
    channels: ['xleth:timeline:addRegion'],
    api: { 'timeline.addRegion': 'xleth:timeline:addRegion' },
    handler: 'Timeline_AddRegion',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_modifyRegion',
    channels: ['xleth:timeline:modifyRegion'],
    api: { 'timeline.modifyRegion': 'xleth:timeline:modifyRegion' },
    handler: 'Timeline_ModifyRegion',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setSyllables',
    channels: ['xleth:timeline:setSyllables'],
    api: { 'timeline.setSyllables': 'xleth:timeline:setSyllables' },
    handler: 'Timeline_SetSyllables',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_getSyllables',
    channels: ['xleth:timeline:getSyllables'],
    api: { 'timeline.getSyllables': 'xleth:timeline:getSyllables' },
    handler: 'Timeline_GetSyllables',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeRegion',
    channels: ['xleth:timeline:removeRegion'],
    api: { 'timeline.removeRegion': 'xleth:timeline:removeRegion' },
    handler: 'Timeline_RemoveRegion',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_addPattern',
    channels: ['xleth:timeline:addPattern'],
    api: { 'timeline.addPattern': 'xleth:timeline:addPattern' },
    handler: 'Timeline_AddPattern',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPattern',
    channels: ['xleth:timeline:getPattern'],
    api: { 'timeline.getPattern': 'xleth:timeline:getPattern' },
    handler: 'Timeline_GetPattern',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getAllPatterns',
    channels: ['xleth:timeline:getAllPatterns'],
    api: { 'timeline.getAllPatterns': 'xleth:timeline:getAllPatterns' },
    handler: 'Timeline_GetAllPatterns',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removePattern',
    channels: ['xleth:timeline:removePattern'],
    api: { 'timeline.removePattern': 'xleth:timeline:removePattern' },
    handler: 'Timeline_RemovePattern',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_updateSamplerSettings',
    channels: ['xleth:timeline:updateSamplerSettings'],
    api: { 'timeline.updateSamplerSettings': 'xleth:timeline:updateSamplerSettings' },
    handler: 'Timeline_UpdateSamplerSettings',
    returns: 'void',
    binary: null,
  },
  {
    // ── Sampler modulation (6 ENV + 6 LFO + VELO + NOTE + routes) ──────────
    // A PATCH: only the keys you send change, except `routes`, which replaces
    // the whole list when present (a route has no stable identity). Routes the
    // engine rejects as invalid are counted in the reply's `rejectedRoutes`
    // rather than silently dropped. Undoable — routes through the same
    // SetSamplerSettingsCommand as every other sampler edit.
    method: 'timeline_setSamplerModulation',
    channels: ['xleth:timeline:setSamplerModulation'],
    api: { 'timeline.setSamplerModulation': 'xleth:timeline:setSamplerModulation' },
    handler: 'Timeline_SetSamplerModulation',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getSamplerModulation',
    channels: ['xleth:timeline:getSamplerModulation'],
    api: { 'timeline.getSamplerModulation': 'xleth:timeline:getSamplerModulation' },
    handler: 'Timeline_GetSamplerModulation',
    returns: 'value',
    binary: null,
  },
  {
    // ── Sample slots (8-slot layered sampler) ──────────────────────────────
    // Slot 0 is the region's own audio and has no loader here — changing it is
    // audio_swapRegionAudio's job. Slots 1..7 own a file in the project's
    // slots/ dir. All three route through SetSamplerSettingsCommand, so add /
    // remove / retarget are single-step undoable.
    method: 'timeline_addSampleSlot',
    channels: ['xleth:timeline:addSampleSlot'],
    api: { 'timeline.addSampleSlot': 'xleth:timeline:addSampleSlot' },
    handler: 'Timeline_AddSampleSlot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeSampleSlot',
    channels: ['xleth:timeline:removeSampleSlot'],
    api: { 'timeline.removeSampleSlot': 'xleth:timeline:removeSampleSlot' },
    handler: 'Timeline_RemoveSampleSlot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_setSlotAudio',
    channels: ['xleth:timeline:setSlotAudio'],
    api: { 'timeline.setSlotAudio': 'xleth:timeline:setSlotAudio' },
    handler: 'Timeline_SetSlotAudio',
    returns: 'value',
    binary: null,
  },
  {
    // Duplicates an existing slot (including slot 0, the region's own sample)
    // into a new layer: a fresh copy of its audio file plus every setting the
    // source slot carries. See Timeline_DuplicateSampleSlot for slot-0 handling.
    method: 'timeline_duplicateSampleSlot',
    channels: ['xleth:timeline:duplicateSampleSlot'],
    api: { 'timeline.duplicateSampleSlot': 'xleth:timeline:duplicateSampleSlot' },
    handler: 'Timeline_DuplicateSampleSlot',
    returns: 'value',
    binary: null,
  },
  {
    // Per-slot PREP bake status, and the main-thread pump that publishes
    // finished bakes into the live samplers. The sampler editor polls this
    // while its PREP indicator is up; `changed: true` means a baked buffer was
    // just swapped in and the waveform / sample length should be refetched.
    method: 'timeline_getSlotBakeStatus',
    channels: ['xleth:timeline:getSlotBakeStatus'],
    api: { 'timeline.getSlotBakeStatus': 'xleth:timeline:getSlotBakeStatus' },
    handler: 'Timeline_GetSlotBakeStatus',
    returns: 'value',
    binary: null,
  },
  {
    // Per-slot read-head position (source samples, -1 = not sounding) for the
    // sampler editor's waveform playhead. Reads the region's PREVIEW sampler,
    // which is the instance the panel's own audition keyboard drives. Polled
    // only while a note is held.
    method: 'timeline_getSamplerPlayPositions',
    channels: ['xleth:timeline:getSamplerPlayPositions'],
    api: { 'timeline.getSamplerPlayPositions': 'xleth:timeline:getSamplerPlayPositions' },
    handler: 'Timeline_GetSamplerPlayPositions',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPatternAudioInfo',
    channels: ['xleth:timeline:getPatternAudioInfo'],
    api: { 'timeline.getPatternAudioInfo': 'xleth:timeline:getPatternAudioInfo' },
    handler: 'Timeline_GetPatternAudioInfo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getRegionAudioInfo',
    channels: ['xleth:timeline:getRegionAudioInfo'],
    api: { 'timeline.getRegionAudioInfo': 'xleth:timeline:getRegionAudioInfo' },
    handler: 'Timeline_GetRegionAudioInfo',
    returns: 'value',
    binary: null,
  },
  {
    // Selection-first AUTO loop (policy v2 port). Computes + writes a period-
    // aligned, formant-stable loop inside the given selection (engine-buffer
    // samples; omit/collapse to auto-loop the whole sample) and returns the
    // chosen loop plus telemetry. Undoable — routes through the same
    // sampler-settings command as manual loop edits.
    method: 'timeline_autoLoopForSelection',
    channels: ['xleth:timeline:autoLoopForSelection'],
    api: { 'timeline.autoLoopForSelection': 'xleth:timeline:autoLoopForSelection' },
    handler: 'Timeline_AutoLoopForSelection',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_addPatternBlock',
    channels: ['xleth:timeline:addPatternBlock'],
    api: { 'timeline.addPatternBlock': 'xleth:timeline:addPatternBlock' },
    handler: 'Timeline_AddPatternBlock',
    returns: 'value',
    binary: null,
  },
  {
    // Batched, but manifest-eligible: the batching lives ENTIRELY in the engine
    // handler and every JS layer is a single-arg pass-through — the same
    // criterion that admitted the FXG.3-d topology ops (docs/rpc-manifest.md).
    // The older *ClipsBatch methods stay hand-written in electron-main/timeline.js
    // only because they predate the manifest.
    method: 'timeline_addPatternBlocksBatch',
    channels: ['xleth:timeline:addPatternBlocksBatch'],
    api: { 'timeline.addPatternBlocksBatch': 'xleth:timeline:addPatternBlocksBatch' },
    handler: 'Timeline_AddPatternBlocksBatch',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_pastePatternBlocksBatch',
    channels: ['xleth:timeline:pastePatternBlocksBatch'],
    api: { 'timeline.pastePatternBlocksBatch': 'xleth:timeline:pastePatternBlocksBatch' },
    handler: 'Timeline_PastePatternBlocksBatch',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_getPatternBlocks',
    channels: ['xleth:timeline:getPatternBlocks'],
    api: { 'timeline.getPatternBlocks': 'xleth:timeline:getPatternBlocks' },
    handler: 'Timeline_GetPatternBlocks',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removePatternBlock',
    channels: ['xleth:timeline:removePatternBlock'],
    api: { 'timeline.removePatternBlock': 'xleth:timeline:removePatternBlock' },
    handler: 'Timeline_RemovePatternBlock',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_movePatternBlock',
    channels: ['xleth:timeline:movePatternBlock'],
    api: { 'timeline.movePatternBlock': 'xleth:timeline:movePatternBlock' },
    handler: 'Timeline_MovePatternBlock',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_resizePatternBlock',
    channels: ['xleth:timeline:resizePatternBlock'],
    api: { 'timeline.resizePatternBlock': 'xleth:timeline:resizePatternBlock' },
    handler: 'Timeline_ResizePatternBlock',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_resizePatternBlockLeft',
    channels: ['xleth:timeline:resizePatternBlockLeft'],
    api: { 'timeline.resizePatternBlockLeft': 'xleth:timeline:resizePatternBlockLeft' },
    handler: 'Timeline_ResizePatternBlockLeft',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPatternBlockLoop',
    channels: ['xleth:timeline:setPatternBlockLoop'],
    api: { 'timeline.setPatternBlockLoop': 'xleth:timeline:setPatternBlockLoop' },
    handler: 'Timeline_SetPatternBlockLoop',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_addNote',
    channels: ['xleth:timeline:addNote'],
    api: { 'timeline.addNote': 'xleth:timeline:addNote' },
    handler: 'Timeline_AddNote',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_removeNote',
    channels: ['xleth:timeline:removeNote'],
    api: { 'timeline.removeNote': 'xleth:timeline:removeNote' },
    handler: 'Timeline_RemoveNote',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_moveNote',
    channels: ['xleth:timeline:moveNote'],
    api: { 'timeline.moveNote': 'xleth:timeline:moveNote' },
    handler: 'Timeline_MoveNote',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_resizeNote',
    channels: ['xleth:timeline:resizeNote'],
    api: { 'timeline.resizeNote': 'xleth:timeline:resizeNote' },
    handler: 'Timeline_ResizeNote',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setNoteVelocity',
    channels: ['xleth:timeline:setNoteVelocity'],
    api: { 'timeline.setNoteVelocity': 'xleth:timeline:setNoteVelocity' },
    handler: 'Timeline_SetNoteVelocity',
    returns: 'void',
    binary: null,
  },
  // ── Sampler audition routing ──
  // Which track's effect rack a previewed note is heard through. A monitoring
  // preference, not a project edit — no undo, not persisted with the project.
  {
    method: 'sampler_getPreviewRouting',
    channels: ['xleth:sampler:getPreviewRouting'],
    api: { 'sampler.getPreviewRouting': 'xleth:sampler:getPreviewRouting' },
    handler: 'Sampler_GetPreviewRouting',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sampler_setPreviewRouting',
    channels: ['xleth:sampler:setPreviewRouting'],
    api: { 'sampler.setPreviewRouting': 'xleth:sampler:setPreviewRouting' },
    handler: 'Sampler_SetPreviewRouting',
    returns: 'void',
    binary: null,
  },
  {
    method: 'sampler_getPreviewRouteTrack',
    channels: ['xleth:sampler:getPreviewRouteTrack'],
    api: { 'sampler.getPreviewRouteTrack': 'xleth:sampler:getPreviewRouteTrack' },
    handler: 'Sampler_GetPreviewRouteTrack',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_previewNoteOff',
    channels: ['xleth:timeline:previewNoteOff'],
    api: { 'timeline.previewNoteOff': 'xleth:timeline:previewNoteOff' },
    handler: 'Timeline_PreviewNoteOff',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_previewAllNotesOff',
    channels: ['xleth:timeline:previewAllNotesOff'],
    api: { 'timeline.previewAllNotesOff': 'xleth:timeline:previewAllNotesOff' },
    handler: 'Timeline_PreviewAllNotesOff',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_startPatternAudition',
    channels: ['xleth:timeline:startPatternAudition'],
    api: { 'timeline.startPatternAudition': 'xleth:timeline:startPatternAudition' },
    handler: 'Timeline_StartPatternAudition',
    returns: 'value',
    binary: null,
  },
  {
    method: 'timeline_stopPatternAudition',
    channels: ['xleth:timeline:stopPatternAudition'],
    api: { 'timeline.stopPatternAudition': 'xleth:timeline:stopPatternAudition' },
    handler: 'Timeline_StopPatternAudition',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_setPatternAuditionLoop',
    channels: ['xleth:timeline:setPatternAuditionLoop'],
    api: { 'timeline.setPatternAuditionLoop': 'xleth:timeline:setPatternAuditionLoop' },
    handler: 'Timeline_SetPatternAuditionLoop',
    returns: 'void',
    binary: null,
  },
  {
    method: 'timeline_getPatternAuditionState',
    channels: ['xleth:timeline:getPatternAuditionState'],
    api: { 'timeline.getPatternAuditionState': 'xleth:timeline:getPatternAuditionState' },
    handler: 'Timeline_GetPatternAuditionState',
    returns: 'value',
    binary: null,
  },
  {
    method: 'fsc_parse',
    channels: ['xleth:fsc:parse'],
    api: { 'fsc.parse': 'xleth:fsc:parse' },
    handler: 'Fsc_Parse',
    returns: 'value',
    binary: null,
  },

  // ── Audio / MixEngine (AUDIT.md S1 slice 5) ──
  // Pure engine pass-throughs from ui/electron-main/audio.js: sample loading,
  // region->sample mapping, peak meters, realtime-diagnostics reset/get,
  // performance telemetry, mixer volume/pan/spread + master volume, and
  // output-device get/set. Each returns shape mirrors the removed hand dispatch
  // line verbatim (setTrackVolume/Pan/Spread/MasterVolume are value: their
  // engine handlers return JsonApi::Value even though semantically undefined).
  // EXCLUDED and left hand-written in audio.js:
  //   * setRealtimeDiagnosticsEnabled — preload (!!enabled) and the main-process
  //     handler (Boolean(enabled)) both coerce the arg; the generic passthrough
  //     wrappers would drop that (arg-fixup disqualifier, autoTrimClip class).
  //   * captureAudioPerformanceReport — its handler injects a userDataPath
  //     outputDir default (../runtimePaths), not a pure engine round-trip.
  // loadSample is the Phase-0 unprefixed export (like getFrameRGBA); its single
  // api path audio.loadSample routes the same worker string. getOutputDevices /
  // setOutputDevice enumerate/select OS devices inside the C++ engine handler,
  // which the migration leaves untouched — the JS side is a plain pass-through.
  // audio_getAudioPerformanceTelemetry: only the prefixed name migrates here; the
  // non-prefixed getAudioPerformanceTelemetry alias stays hand-written (shared
  // bridge wrapper + engine branch, same engine handler, equivalent routing).
  {
    method: 'loadSample',
    channels: ['xleth:audio:loadSample'],
    api: { 'audio.loadSample': 'xleth:audio:loadSample' },
    handler: 'LoadSample',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_mapRegionToSample',
    channels: ['xleth:audio:mapRegionToSample'],
    api: { 'audio.mapRegionToSample': 'xleth:audio:mapRegionToSample' },
    handler: 'Audio_MapRegionToSample',
    returns: 'void',
    binary: null,
  },
  {
    method: 'audio_loadSourceRegion',
    channels: ['xleth:audio:loadSourceRegion'],
    api: { 'audio.loadSourceRegion': 'xleth:audio:loadSourceRegion' },
    handler: 'Audio_LoadSourceRegion',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMasterPeak',
    channels: ['xleth:audio:getMasterPeak'],
    api: { 'audio.getMasterPeak': 'xleth:audio:getMasterPeak' },
    handler: 'Audio_GetMasterPeak',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMasterLoudness',
    channels: ['xleth:audio:getMasterLoudness'],
    api: { 'audio.getMasterLoudness': 'xleth:audio:getMasterLoudness' },
    handler: 'Audio_GetMasterLoudness',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setMasterLoudnessEnabled',
    channels: ['xleth:audio:setMasterLoudnessEnabled'],
    api: { 'audio.setMasterLoudnessEnabled': 'xleth:audio:setMasterLoudnessEnabled' },
    handler: 'Audio_SetMasterLoudnessEnabled',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_resetMasterLoudness',
    channels: ['xleth:audio:resetMasterLoudness'],
    api: { 'audio.resetMasterLoudness': 'xleth:audio:resetMasterLoudness' },
    handler: 'Audio_ResetMasterLoudness',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_resetMasterClip',
    channels: ['xleth:audio:resetMasterClip'],
    api: { 'audio.resetMasterClip': 'xleth:audio:resetMasterClip' },
    handler: 'Audio_ResetMasterClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getTrackPeak',
    channels: ['xleth:audio:getTrackPeak'],
    api: { 'audio.getTrackPeak': 'xleth:audio:getTrackPeak' },
    handler: 'Audio_GetTrackPeak',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getAllPeaks',
    channels: ['xleth:audio:getAllPeaks'],
    api: { 'audio.getAllPeaks': 'xleth:audio:getAllPeaks' },
    handler: 'Audio_GetAllPeaks',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_resetRealtimeDiagnostics',
    channels: ['xleth:audio:resetRealtimeDiagnostics'],
    api: { 'audio.resetRealtimeDiagnostics': 'xleth:audio:resetRealtimeDiagnostics' },
    handler: 'Audio_ResetRealtimeDiagnostics',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getRealtimeDiagnostics',
    channels: ['xleth:audio:getRealtimeDiagnostics'],
    api: { 'audio.getRealtimeDiagnostics': 'xleth:audio:getRealtimeDiagnostics' },
    handler: 'Audio_GetRealtimeDiagnostics',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getAudioPerformanceTelemetry',
    channels: ['xleth:audio:getAudioPerformanceTelemetry'],
    api: { 'audio.getAudioPerformanceTelemetry': 'xleth:audio:getAudioPerformanceTelemetry' },
    handler: 'Audio_GetAudioPerformanceTelemetry',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setTrackVolume',
    channels: ['xleth:audio:setTrackVolume'],
    api: { 'audio.setTrackVolume': 'xleth:audio:setTrackVolume' },
    handler: 'Audio_SetTrackVolume',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setTrackPan',
    channels: ['xleth:audio:setTrackPan'],
    api: { 'audio.setTrackPan': 'xleth:audio:setTrackPan' },
    handler: 'Audio_SetTrackPan',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setTrackSpread',
    channels: ['xleth:audio:setTrackSpread'],
    api: { 'audio.setTrackSpread': 'xleth:audio:setTrackSpread' },
    handler: 'Audio_SetTrackSpread',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setMasterVolume',
    channels: ['xleth:audio:setMasterVolume'],
    api: { 'audio.setMasterVolume': 'xleth:audio:setMasterVolume' },
    handler: 'Audio_SetMasterVolume',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMasterVolume',
    channels: ['xleth:audio:getMasterVolume'],
    api: { 'audio.getMasterVolume': 'xleth:audio:getMasterVolume' },
    handler: 'Audio_GetMasterVolume',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setMetronome',
    channels: ['xleth:audio:setMetronome'],
    api: { 'audio.setMetronome': 'xleth:audio:setMetronome' },
    handler: 'Audio_SetMetronome',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMetronome',
    channels: ['xleth:audio:getMetronome'],
    api: { 'audio.getMetronome': 'xleth:audio:getMetronome' },
    handler: 'Audio_GetMetronome',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getOutputDevices',
    channels: ['xleth:audio:getOutputDevices'],
    api: { 'audio.getOutputDevices': 'xleth:audio:getOutputDevices' },
    handler: 'Audio_GetOutputDevices',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getCurrentOutputDevice',
    channels: ['xleth:audio:getCurrentOutputDevice'],
    api: { 'audio.getCurrentOutputDevice': 'xleth:audio:getCurrentOutputDevice' },
    handler: 'Audio_GetCurrentOutputDevice',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setOutputDevice',
    channels: ['xleth:audio:setOutputDevice'],
    api: { 'audio.setOutputDevice': 'xleth:audio:setOutputDevice' },
    handler: 'Audio_SetOutputDevice',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_rescanDevices',
    channels: ['xleth:audio:rescanDevices'],
    api: { 'audio.rescanDevices': 'xleth:audio:rescanDevices' },
    handler: 'Audio_RescanDevices',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getSupportedSampleRates',
    channels: ['xleth:audio:getSupportedSampleRates'],
    api: { 'audio.getSupportedSampleRates': 'xleth:audio:getSupportedSampleRates' },
    handler: 'Audio_GetSupportedSampleRates',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getDeviceInfo',
    channels: ['xleth:audio:getDeviceInfo'],
    api: { 'audio.getDeviceInfo': 'xleth:audio:getDeviceInfo' },
    handler: 'Audio_GetDeviceInfo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setBufferSize',
    channels: ['xleth:audio:setBufferSize'],
    api: { 'audio.setBufferSize': 'xleth:audio:setBufferSize' },
    handler: 'Audio_SetBufferSize',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setSampleRate',
    channels: ['xleth:audio:setSampleRate'],
    api: { 'audio.setSampleRate': 'xleth:audio:setSampleRate' },
    handler: 'Audio_SetSampleRate',
    returns: 'value',
    binary: null,
  },

  // ── Effects: chain + parameters + EQ/SmartBalance/Waveshaper (AUDIT.md S1 slice 6) ──
  // From ui/electron-main/effects.js. The 8 chain mutations (add/remove/move/
  // bypass, track + master) carry `graph: 'track' | 'master'` — they broadcast
  // xleth:graph:changed after the call resolves (see the field doc above); the
  // rest are plain pass-throughs. Every returns shape mirrors the removed hand
  // dispatch line verbatim (all 28 were `return Handler(info).raw()` = value).
  // EXCLUDED and left hand-written in effects.js:
  //   * setEffectVisualizationEnabled — its main-process handler coerces the
  //     arg (!!enabled); the generic passthrough would drop that (arg-fixup
  //     disqualifier, setRealtimeDiagnosticsEnabled class).
  //   * drainEffectVizFrames — coerces maxBuckets|0 AND returns the dynamics-viz
  //     binary payload ({ frames: ArrayBuffer }); stays fully explicit.
  {
    method: 'audio_addEffect',
    channels: ['xleth:audio:addEffect'],
    api: { 'audio.addEffect': 'xleth:audio:addEffect' },
    handler: 'Audio_AddEffect',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_removeEffect',
    channels: ['xleth:audio:removeEffect'],
    api: { 'audio.removeEffect': 'xleth:audio:removeEffect' },
    handler: 'Audio_RemoveEffect',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_moveEffect',
    channels: ['xleth:audio:moveEffect'],
    api: { 'audio.moveEffect': 'xleth:audio:moveEffect' },
    handler: 'Audio_MoveEffect',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_setEffectBypass',
    channels: ['xleth:audio:setEffectBypass'],
    api: { 'audio.setEffectBypass': 'xleth:audio:setEffectBypass' },
    handler: 'Audio_SetEffectBypass',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_addMasterEffect',
    channels: ['xleth:audio:addMasterEffect'],
    api: { 'audio.addMasterEffect': 'xleth:audio:addMasterEffect' },
    handler: 'Audio_AddMasterEffect',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_removeMasterEffect',
    channels: ['xleth:audio:removeMasterEffect'],
    api: { 'audio.removeMasterEffect': 'xleth:audio:removeMasterEffect' },
    handler: 'Audio_RemoveMasterEffect',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_moveMasterEffect',
    channels: ['xleth:audio:moveMasterEffect'],
    api: { 'audio.moveMasterEffect': 'xleth:audio:moveMasterEffect' },
    handler: 'Audio_MoveMasterEffect',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_setMasterEffectBypass',
    channels: ['xleth:audio:setMasterEffectBypass'],
    api: { 'audio.setMasterEffectBypass': 'xleth:audio:setMasterEffectBypass' },
    handler: 'Audio_SetMasterEffectBypass',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_getEffectChain',
    channels: ['xleth:audio:getEffectChain'],
    api: { 'audio.getEffectChain': 'xleth:audio:getEffectChain' },
    handler: 'Audio_GetEffectChain',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMasterEffectChain',
    channels: ['xleth:audio:getMasterEffectChain'],
    api: { 'audio.getMasterEffectChain': 'xleth:audio:getMasterEffectChain' },
    handler: 'Audio_GetMasterEffectChain',
    returns: 'value',
    binary: null,
  },
  // FX Chain Library. getSnapshot returns the FULL graph serialization (per-node
  // plugin state + bypass) that a save is built from; apply consumes the ORDERED
  // [{pluginId,bypassed,state}] list the library stores, because the snapshot's
  // node array is unordered and slot order lives only in its connections.
  // Apply runs as ONE undoable engine command, and carries graph metadata so the
  // chain refresh broadcast fires exactly as it does for add/remove/move.
  {
    method: 'audio_getEffectChainSnapshot',
    channels: ['xleth:audio:getEffectChainSnapshot'],
    api: { 'audio.getEffectChainSnapshot': 'xleth:audio:getEffectChainSnapshot' },
    handler: 'Audio_GetEffectChainSnapshot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMasterEffectChainSnapshot',
    channels: ['xleth:audio:getMasterEffectChainSnapshot'],
    api: { 'audio.getMasterEffectChainSnapshot': 'xleth:audio:getMasterEffectChainSnapshot' },
    handler: 'Audio_GetMasterEffectChainSnapshot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_applyEffectChainPreset',
    channels: ['xleth:audio:applyEffectChainPreset'],
    api: { 'audio.applyEffectChainPreset': 'xleth:audio:applyEffectChainPreset' },
    handler: 'Audio_ApplyEffectChainPreset',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_applyMasterEffectChainPreset',
    channels: ['xleth:audio:applyMasterEffectChainPreset'],
    api: { 'audio.applyMasterEffectChainPreset': 'xleth:audio:applyMasterEffectChainPreset' },
    handler: 'Audio_ApplyMasterEffectChainPreset',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_getEffectParameters',
    channels: ['xleth:audio:getEffectParameters'],
    api: { 'audio.getEffectParameters': 'xleth:audio:getEffectParameters' },
    handler: 'Audio_GetEffectParameters',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setEffectParameter',
    channels: ['xleth:audio:setEffectParameter'],
    api: { 'audio.setEffectParameter': 'xleth:audio:setEffectParameter' },
    handler: 'Audio_SetEffectParameter',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getEffectMeter',
    channels: ['xleth:audio:getEffectMeter'],
    api: { 'audio.getEffectMeter': 'xleth:audio:getEffectMeter' },
    handler: 'Audio_GetEffectMeter',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqAddBand',
    channels: ['xleth:audio:eqAddBand'],
    api: { 'audio.eqAddBand': 'xleth:audio:eqAddBand' },
    handler: 'Audio_EQ_AddBand',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqRemoveBand',
    channels: ['xleth:audio:eqRemoveBand'],
    api: { 'audio.eqRemoveBand': 'xleth:audio:eqRemoveBand' },
    handler: 'Audio_EQ_RemoveBand',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqSetBandParam',
    channels: ['xleth:audio:eqSetBandParam'],
    api: { 'audio.eqSetBandParam': 'xleth:audio:eqSetBandParam' },
    handler: 'Audio_EQ_SetBandParam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetResponseCurve',
    channels: ['xleth:audio:eqGetResponseCurve'],
    api: { 'audio.eqGetResponseCurve': 'xleth:audio:eqGetResponseCurve' },
    handler: 'Audio_EQ_GetResponseCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetSpectrumData',
    channels: ['xleth:audio:eqGetSpectrumData'],
    api: { 'audio.eqGetSpectrumData': 'xleth:audio:eqGetSpectrumData' },
    handler: 'Audio_EQ_GetSpectrumData',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqSetPreSpectrum',
    channels: ['xleth:audio:eqSetPreSpectrum'],
    api: { 'audio.eqSetPreSpectrum': 'xleth:audio:eqSetPreSpectrum' },
    handler: 'Audio_EQ_SetPreSpectrum',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetBands',
    channels: ['xleth:audio:eqGetBands'],
    api: { 'audio.eqGetBands': 'xleth:audio:eqGetBands' },
    handler: 'Audio_EQ_GetBands',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetBandGR',
    channels: ['xleth:audio:eqGetBandGR'],
    api: { 'audio.eqGetBandGR': 'xleth:audio:eqGetBandGR' },
    handler: 'Audio_EQ_GetBandGR',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqSetGlobalParam',
    channels: ['xleth:audio:eqSetGlobalParam'],
    api: { 'audio.eqSetGlobalParam': 'xleth:audio:eqSetGlobalParam' },
    handler: 'Audio_EQ_SetGlobalParam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetGlobalParams',
    channels: ['xleth:audio:eqGetGlobalParams'],
    api: { 'audio.eqGetGlobalParams': 'xleth:audio:eqGetGlobalParams' },
    handler: 'Audio_EQ_GetGlobalParams',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_eqGetSampleRate',
    channels: ['xleth:audio:eqGetSampleRate'],
    api: { 'audio.eqGetSampleRate': 'xleth:audio:eqGetSampleRate' },
    handler: 'Audio_EQ_GetSampleRate',
    returns: 'value',
    binary: null,
  },

  // ── Xleth Filter slot management ──
  // Mirrors the EQ's five: the per-slot scalar params (cutoff, q, gain, morph,
  // drive, mix, ...) are ordinary APVTS parameters served by the generic
  // audio_getEffectParameters / audio_setEffectParameter pair. What needs its
  // own door is the variable slot COUNT (add/remove, swap-with-last) and the
  // computed response curve, neither of which fits a scalar parameter API.
  {
    method: 'audio_filterAddSlot',
    channels: ['xleth:audio:filterAddSlot'],
    api: { 'audio.filterAddSlot': 'xleth:audio:filterAddSlot' },
    handler: 'Audio_Filter_AddSlot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_filterRemoveSlot',
    channels: ['xleth:audio:filterRemoveSlot'],
    api: { 'audio.filterRemoveSlot': 'xleth:audio:filterRemoveSlot' },
    handler: 'Audio_Filter_RemoveSlot',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_filterSetSlotParam',
    channels: ['xleth:audio:filterSetSlotParam'],
    api: { 'audio.filterSetSlotParam': 'xleth:audio:filterSetSlotParam' },
    handler: 'Audio_Filter_SetSlotParam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_filterGetSlots',
    channels: ['xleth:audio:filterGetSlots'],
    api: { 'audio.filterGetSlots': 'xleth:audio:filterGetSlots' },
    handler: 'Audio_Filter_GetSlots',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_filterGetResponseCurve',
    channels: ['xleth:audio:filterGetResponseCurve'],
    api: { 'audio.filterGetResponseCurve': 'xleth:audio:filterGetResponseCurve' },
    handler: 'Audio_Filter_GetResponseCurve',
    returns: 'value',
    binary: null,
  },
  // The panel's animation frame: effective (post-modulation) knob positions,
  // every modulator lane's live source value and the response curve drawn from
  // those same values, in ONE Float32Array. Polled at frame rate while the
  // filter panel is open and a modulator is running, which is why it is one
  // door and not three.
  {
    method: 'audio_filterGetLiveState',
    channels: ['xleth:audio:filterGetLiveState'],
    api: { 'audio.filterGetLiveState': 'xleth:audio:filterGetLiveState' },
    handler: 'Audio_Filter_GetLiveState',
    returns: 'value',
    binary: null,
  },

  // ── APEX curve state + generic effect latency ──
  // APEX's ~50 scalar parameters need no entries here: they are ordinary APVTS
  // parameters served by audio_getEffectParameters / audio_setEffectParameter.
  // Only the per-band dynamics curve (variable-length node list + per-segment
  // tensions) needs its own door, because it cannot travel through a scalar
  // parameter API. Curve state persists via the effect's existing APVTS state
  // blob — these methods are the live edit path, not a second save path.
  // audio_getEffectLatency is deliberately generic across all stock effects.
  {
    method: 'audio_apexGetCurves',
    channels: ['xleth:audio:apexGetCurves'],
    api: { 'audio.apexGetCurves': 'xleth:audio:apexGetCurves' },
    handler: 'Audio_Apex_GetCurves',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_apexGetBandCurve',
    channels: ['xleth:audio:apexGetBandCurve'],
    api: { 'audio.apexGetBandCurve': 'xleth:audio:apexGetBandCurve' },
    handler: 'Audio_Apex_GetBandCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_apexSetBandCurve',
    channels: ['xleth:audio:apexSetBandCurve'],
    api: { 'audio.apexSetBandCurve': 'xleth:audio:apexSetBandCurve' },
    handler: 'Audio_Apex_SetBandCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_apexResetBandCurve',
    channels: ['xleth:audio:apexResetBandCurve'],
    api: { 'audio.apexResetBandCurve': 'xleth:audio:apexResetBandCurve' },
    handler: 'Audio_Apex_ResetBandCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getEffectLatency',
    channels: ['xleth:audio:getEffectLatency'],
    api: { 'audio.getEffectLatency': 'xleth:audio:getEffectLatency' },
    handler: 'Audio_GetEffectLatency',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_smartBalanceGetDebug',
    channels: ['xleth:audio:smartBalanceGetDebug'],
    api: { 'audio.smartBalanceGetDebug': 'xleth:audio:smartBalanceGetDebug' },
    handler: 'Audio_SmartBalance_GetDebug',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_wsGetCurvePoints',
    channels: ['xleth:audio:wsGetCurvePoints'],
    api: { 'audio.wsGetCurvePoints': 'xleth:audio:wsGetCurvePoints' },
    handler: 'Audio_WS_GetCurvePoints',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_wsSetCurvePoints',
    channels: ['xleth:audio:wsSetCurvePoints'],
    api: { 'audio.wsSetCurvePoints': 'xleth:audio:wsSetCurvePoints' },
    handler: 'Audio_WS_SetCurvePoints',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_wsSetPreset',
    channels: ['xleth:audio:wsSetPreset'],
    api: { 'audio.wsSetPreset': 'xleth:audio:wsSetPreset' },
    handler: 'Audio_WS_SetPreset',
    returns: 'value',
    binary: null,
  },

  // ── Effects graph: wire mutations + graph-owned instances + topology (AUDIT.md S1 slice 7) ──
  // From ui/electron-main/effects-graph.js — the last of the audio/effects/graph
  // trio. The 8 wire mutations (add/remove connection + setWire gain/mute, track +
  // master) carry `graph: 'track' | 'master'`: they broadcast xleth:graph:changed
  // after the call resolves — identical mechanism to effects.js's chain mutations.
  // The other 16 are plain pass-throughs that deliberately do NOT broadcast:
  //   * getGraphTopology / setNodePosition / isGraphLinear (+ master variants) —
  //     topology reads and node-position persistence.
  //   * the FXG.3-b graph-owned effect instances (add/remove/getEngineNodeId) and
  //     the FXG.4-a parameter descriptors (getParameters, get/setParameter value):
  //     graphState persistence, not a chain re-fetch, keeps the renderer in sync, so
  //     they are safeHandler-only by design — plain entries preserve that (no graph:).
  //   * hydrate / syncLinear / sync / adopt (FXG.3-d) — their batch init, topology
  //     rebuild and adoption logic lives entirely in the engine C++ handler; the JS
  //     layers are a single callWorker pass-through, so they migrate like the rest.
  // Every returns shape mirrors the removed hand dispatch line verbatim (all 24 were
  // `return Handler(info).raw()` = value). effects-graph.js has NO exclusions — it is
  // fully migrated by this slice.
  {
    method: 'audio_addConnection',
    channels: ['xleth:audio:addConnection'],
    api: { 'audio.addConnection': 'xleth:audio:addConnection' },
    handler: 'Audio_AddConnection',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_removeConnection',
    channels: ['xleth:audio:removeConnection'],
    api: { 'audio.removeConnection': 'xleth:audio:removeConnection' },
    handler: 'Audio_RemoveConnection',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_setWireGain',
    channels: ['xleth:audio:setWireGain'],
    api: { 'audio.setWireGain': 'xleth:audio:setWireGain' },
    handler: 'Audio_SetWireGain',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_setWireMute',
    channels: ['xleth:audio:setWireMute'],
    api: { 'audio.setWireMute': 'xleth:audio:setWireMute' },
    handler: 'Audio_SetWireMute',
    returns: 'value',
    binary: null,
    graph: 'track',
  },
  {
    method: 'audio_getGraphTopology',
    channels: ['xleth:audio:getGraphTopology'],
    api: { 'audio.getGraphTopology': 'xleth:audio:getGraphTopology' },
    handler: 'Audio_GetGraphTopology',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setNodePosition',
    channels: ['xleth:audio:setNodePosition'],
    api: { 'audio.setNodePosition': 'xleth:audio:setNodePosition' },
    handler: 'Audio_SetNodePosition',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_isGraphLinear',
    channels: ['xleth:audio:isGraphLinear'],
    api: { 'audio.isGraphLinear': 'xleth:audio:isGraphLinear' },
    handler: 'Audio_IsGraphLinear',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_addGraphEffectNode',
    channels: ['xleth:audio:addGraphEffectNode'],
    api: { 'audio.addGraphEffectNode': 'xleth:audio:addGraphEffectNode' },
    handler: 'Audio_AddGraphEffectNode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_removeGraphEffectNode',
    channels: ['xleth:audio:removeGraphEffectNode'],
    api: { 'audio.removeGraphEffectNode': 'xleth:audio:removeGraphEffectNode' },
    handler: 'Audio_RemoveGraphEffectNode',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getGraphEffectEngineNodeId',
    channels: ['xleth:audio:getGraphEffectEngineNodeId'],
    api: { 'audio.getGraphEffectEngineNodeId': 'xleth:audio:getGraphEffectEngineNodeId' },
    handler: 'Audio_GetGraphEffectEngineNodeId',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getGraphEffectParameters',
    channels: ['xleth:audio:getGraphEffectParameters'],
    api: { 'audio.getGraphEffectParameters': 'xleth:audio:getGraphEffectParameters' },
    handler: 'Audio_GetGraphEffectParameters',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getGraphEffectParameterValue',
    channels: ['xleth:audio:getGraphEffectParameterValue'],
    api: { 'audio.getGraphEffectParameterValue': 'xleth:audio:getGraphEffectParameterValue' },
    handler: 'Audio_GetGraphEffectParameterValue',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setGraphEffectParameterNormalized',
    channels: ['xleth:audio:setGraphEffectParameterNormalized'],
    api: { 'audio.setGraphEffectParameterNormalized': 'xleth:audio:setGraphEffectParameterNormalized' },
    handler: 'Audio_SetGraphEffectParameterNormalized',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_hydrateGraphEffectNodes',
    channels: ['xleth:audio:hydrateGraphEffectNodes'],
    api: { 'audio.hydrateGraphEffectNodes': 'xleth:audio:hydrateGraphEffectNodes' },
    handler: 'Audio_HydrateGraphEffectNodes',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_syncLinearGraphTopology',
    channels: ['xleth:audio:syncLinearGraphTopology'],
    api: { 'audio.syncLinearGraphTopology': 'xleth:audio:syncLinearGraphTopology' },
    handler: 'Audio_SyncLinearGraphTopology',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_syncGraphTopology',
    channels: ['xleth:audio:syncGraphTopology'],
    api: { 'audio.syncGraphTopology': 'xleth:audio:syncGraphTopology' },
    handler: 'Audio_SyncGraphTopology',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_adoptGraphEffectNodes',
    channels: ['xleth:audio:adoptGraphEffectNodes'],
    api: { 'audio.adoptGraphEffectNodes': 'xleth:audio:adoptGraphEffectNodes' },
    handler: 'Audio_AdoptGraphEffectNodes',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_addMasterConnection',
    channels: ['xleth:audio:addMasterConnection'],
    api: { 'audio.addMasterConnection': 'xleth:audio:addMasterConnection' },
    handler: 'Audio_AddMasterConnection',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_removeMasterConnection',
    channels: ['xleth:audio:removeMasterConnection'],
    api: { 'audio.removeMasterConnection': 'xleth:audio:removeMasterConnection' },
    handler: 'Audio_RemoveMasterConnection',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_setMasterWireGain',
    channels: ['xleth:audio:setMasterWireGain'],
    api: { 'audio.setMasterWireGain': 'xleth:audio:setMasterWireGain' },
    handler: 'Audio_SetMasterWireGain',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_setMasterWireMute',
    channels: ['xleth:audio:setMasterWireMute'],
    api: { 'audio.setMasterWireMute': 'xleth:audio:setMasterWireMute' },
    handler: 'Audio_SetMasterWireMute',
    returns: 'value',
    binary: null,
    graph: 'master',
  },
  {
    method: 'audio_getMasterGraphTopology',
    channels: ['xleth:audio:getMasterGraphTopology'],
    api: { 'audio.getMasterGraphTopology': 'xleth:audio:getMasterGraphTopology' },
    handler: 'Audio_GetMasterGraphTopology',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setMasterNodePosition',
    channels: ['xleth:audio:setMasterNodePosition'],
    api: { 'audio.setMasterNodePosition': 'xleth:audio:setMasterNodePosition' },
    handler: 'Audio_SetMasterNodePosition',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_isMasterGraphLinear',
    channels: ['xleth:audio:isMasterGraphLinear'],
    api: { 'audio.isMasterGraphLinear': 'xleth:audio:isMasterGraphLinear' },
    handler: 'Audio_IsMasterGraphLinear',
    returns: 'value',
    binary: null,
  },

  // ── VST3 scanner / editor / missing-plugin / crash recovery (AUDIT.md S1) ──
  // Pure engine pass-throughs from ui/electron-main/vst3.js. All dispatch with
  // the value shape (engine returns Handler(info).raw() for every one, including
  // the editor mutations). xleth:dialog:addVstSearchPath owns an Electron
  // dialog, not an engine call, and stays hand-written.
  //
  // P1 scan pipeline (docs/PLUGIN_HOSTING_LOG.md): audio_scanPlugins now takes
  // an options object ({ mode: 'incremental'|'full', retryFailed? }) and the
  // engine owns the search paths, so it is a plain pass-through here too.
  {
    method: 'audio_scanPlugins',
    channels: ['xleth:audio:scanPlugins'],
    api: { 'audio.scanPlugins': 'xleth:audio:scanPlugins' },
    handler: 'Audio_ScanPlugins',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_cancelPluginScan',
    channels: ['xleth:audio:cancelPluginScan'],
    api: { 'audio.cancelPluginScan': 'xleth:audio:cancelPluginScan' },
    handler: 'Audio_CancelPluginScan',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getPluginSearchPaths',
    channels: ['xleth:audio:getPluginSearchPaths'],
    api: { 'audio.getPluginSearchPaths': 'xleth:audio:getPluginSearchPaths' },
    handler: 'Audio_GetPluginSearchPaths',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_setPluginSearchPaths',
    channels: ['xleth:audio:setPluginSearchPaths'],
    api: { 'audio.setPluginSearchPaths': 'xleth:audio:setPluginSearchPaths' },
    handler: 'Audio_SetPluginSearchPaths',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_retryFailedPlugins',
    channels: ['xleth:audio:retryFailedPlugins'],
    api: { 'audio.retryFailedPlugins': 'xleth:audio:retryFailedPlugins' },
    handler: 'Audio_RetryFailedPlugins',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getScanProgress',
    channels: ['xleth:audio:getScanProgress'],
    api: { 'audio.getScanProgress': 'xleth:audio:getScanProgress' },
    handler: 'Audio_GetScanProgress',
    returns: 'value',
    binary: null,
  },
  // The JSON-string plugin-list RPC was removed in P5: its last consumer (a
  // fallback in vstStore) is gone; audio_getPluginLibrary is the plugin list.
  {
    method: 'audio_getFailedPlugins',
    channels: ['xleth:audio:getFailedPlugins'],
    api: { 'audio.getFailedPlugins': 'xleth:audio:getFailedPlugins' },
    handler: 'Audio_GetFailedPlugins',
    returns: 'value',
    binary: null,
  },
  // P4 plugin library model (docs/PLUGIN_HOSTING_LOG.md): structured
  // { entries, failures, quarantined } object — not a JSON string.
  {
    method: 'audio_getPluginLibrary',
    channels: ['xleth:audio:getPluginLibrary'],
    api: { 'audio.getPluginLibrary': 'xleth:audio:getPluginLibrary' },
    handler: 'Audio_GetPluginLibrary',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_openPluginEditor',
    channels: ['xleth:audio:openPluginEditor'],
    api: { 'audio.openPluginEditor': 'xleth:audio:openPluginEditor' },
    handler: 'Audio_OpenPluginEditor',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_closePluginEditor',
    channels: ['xleth:audio:closePluginEditor'],
    api: { 'audio.closePluginEditor': 'xleth:audio:closePluginEditor' },
    handler: 'Audio_ClosePluginEditor',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_closeAllPluginEditors',
    channels: ['xleth:audio:closeAllPluginEditors'],
    api: { 'audio.closeAllPluginEditors': 'xleth:audio:closeAllPluginEditors' },
    handler: 'Audio_CloseAllPluginEditors',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_isPluginEditorOpen',
    channels: ['xleth:audio:isPluginEditorOpen'],
    api: { 'audio.isPluginEditorOpen': 'xleth:audio:isPluginEditorOpen' },
    handler: 'Audio_IsPluginEditorOpen',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getPluginEditorStatus',
    channels: ['xleth:audio:getPluginEditorStatus'],
    api: { 'audio.getPluginEditorStatus': 'xleth:audio:getPluginEditorStatus' },
    handler: 'Audio_GetPluginEditorStatus',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_getMissingPlugins',
    channels: ['xleth:audio:getMissingPlugins'],
    api: { 'audio.getMissingPlugins': 'xleth:audio:getMissingPlugins' },
    handler: 'Audio_GetMissingPlugins',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_retryMissingPlugin',
    channels: ['xleth:audio:retryMissingPlugin'],
    api: { 'audio.retryMissingPlugin': 'xleth:audio:retryMissingPlugin' },
    handler: 'Audio_RetryMissingPlugin',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_removeAllMissing',
    channels: ['xleth:audio:removeAllMissing'],
    api: { 'audio.removeAllMissing': 'xleth:audio:removeAllMissing' },
    handler: 'Audio_RemoveAllMissing',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_resetCrashedPlugin',
    channels: ['xleth:audio:resetCrashedPlugin'],
    api: { 'audio.resetCrashedPlugin': 'xleth:audio:resetCrashedPlugin' },
    handler: 'Audio_ResetCrashedPlugin',
    returns: 'value',
    binary: null,
  },
  // P2 host safety (docs/PLUGIN_HOSTING_LOG.md): the load-crash breadcrumb the
  // previous engine left behind (consumed on read), and the way back out of
  // quarantine.
  {
    method: 'audio_getLastLoadCrash',
    channels: ['xleth:audio:getLastLoadCrash'],
    api: { 'audio.getLastLoadCrash': 'xleth:audio:getLastLoadCrash' },
    handler: 'Audio_GetLastLoadCrash',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_unquarantinePlugin',
    channels: ['xleth:audio:unquarantinePlugin'],
    api: { 'audio.unquarantinePlugin': 'xleth:audio:unquarantinePlugin' },
    handler: 'Audio_UnquarantinePlugin',
    returns: 'value',
    binary: null,
  },

  // ── Export progress/cancel + HW encoders + GPU (AUDIT.md S1) ───────────────
  // Pure engine pass-throughs from ui/electron-main/export.js. audio_exportStart
  // and video_exportStart are NOT here: both kick off a 100ms progress-poll
  // interval after forwarding, a real main-process side effect, so they stay
  // hand-written. The video-export methods live under window.xleth.videoExport.*
  // (not video.*); gpu_getAvailableGpus under window.xleth.gpu.*.
  {
    method: 'audio_exportGetProgress',
    channels: ['xleth:audio:exportGetProgress'],
    api: { 'audio.exportGetProgress': 'xleth:audio:exportGetProgress' },
    handler: 'Audio_ExportGetProgress',
    returns: 'value',
    binary: null,
  },
  {
    method: 'audio_exportCancel',
    channels: ['xleth:audio:exportCancel'],
    api: { 'audio.exportCancel': 'xleth:audio:exportCancel' },
    handler: 'Audio_ExportCancel',
    returns: 'value',
    binary: null,
  },
  {
    method: 'video_exportGetProgress',
    channels: ['xleth:video:exportGetProgress'],
    api: { 'videoExport.exportGetProgress': 'xleth:video:exportGetProgress' },
    handler: 'Video_ExportGetProgress',
    returns: 'value',
    binary: null,
  },
  {
    method: 'video_exportCancel',
    channels: ['xleth:video:exportCancel'],
    api: { 'videoExport.exportCancel': 'xleth:video:exportCancel' },
    handler: 'Video_ExportCancel',
    returns: 'value',
    binary: null,
  },
  {
    method: 'hwenc_getAvailableEncoders',
    channels: ['xleth:video:getAvailableEncoders'],
    api: { 'videoExport.getAvailableEncoders': 'xleth:video:getAvailableEncoders' },
    handler: 'HwEnc_GetAvailableEncoders',
    returns: 'value',
    binary: null,
  },
  {
    method: 'hwenc_getDefaultEncoder',
    channels: ['xleth:video:getDefaultEncoder'],
    api: { 'videoExport.getDefaultEncoder': 'xleth:video:getDefaultEncoder' },
    handler: 'HwEnc_GetDefaultEncoder',
    returns: 'value',
    binary: null,
  },
  {
    method: 'gpu_getAvailableGpus',
    channels: ['xleth:gpu:getAvailableGpus'],
    api: { 'gpu.getAvailableGpus': 'xleth:gpu:getAvailableGpus' },
    handler: 'Gpu_GetAvailableGpus',
    returns: 'value',
    binary: null,
  },
  // ── Automation clips (Phase A) ─────────────────────────────────────────────
  // Engine + model surface consumed by Phase B (timeline UI) and Phase C
  // (on-canvas editing, knob entry, deletion confirmation). Every mutation
  // routes through UndoManager engine-side; queries are plain reads.
  // Tick fields are *Ticks; point values are NORMALIZED [0,1].
  {
    method: 'automation_getLanes',
    channels: ['xleth:automation:getLanes'],
    api: { 'automation.getLanes': 'xleth:automation:getLanes' },
    handler: 'Automation_GetLanes',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_getClips',
    channels: ['xleth:automation:getClips'],
    api: { 'automation.getClips': 'xleth:automation:getClips' },
    handler: 'Automation_GetClips',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_getEnvelopes',
    channels: ['xleth:automation:getEnvelopes'],
    api: { 'automation.getEnvelopes': 'xleth:automation:getEnvelopes' },
    handler: 'Automation_GetEnvelopes',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_addLane',
    channels: ['xleth:automation:addLane'],
    api: { 'automation.addLane': 'xleth:automation:addLane' },
    handler: 'Automation_AddLane',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_removeLane',
    channels: ['xleth:automation:removeLane'],
    api: { 'automation.removeLane': 'xleth:automation:removeLane' },
    handler: 'Automation_RemoveLane',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_addEnvelope',
    channels: ['xleth:automation:addEnvelope'],
    api: { 'automation.addEnvelope': 'xleth:automation:addEnvelope' },
    handler: 'Automation_AddEnvelope',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_addClip',
    channels: ['xleth:automation:addClip'],
    api: { 'automation.addClip': 'xleth:automation:addClip' },
    handler: 'Automation_AddClip',
    returns: 'value',
    binary: null,
  },
  {
    // Placements are resolved ENGINE-side (same-lane overlap is rejected, so each
    // landing tick depends on the ones before it) — see Automation_AddClipsBatch.
    method: 'automation_addClipsBatch',
    channels: ['xleth:automation:addClipsBatch'],
    api: { 'automation.addClipsBatch': 'xleth:automation:addClipsBatch' },
    handler: 'Automation_AddClipsBatch',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_removeClip',
    channels: ['xleth:automation:removeClip'],
    api: { 'automation.removeClip': 'xleth:automation:removeClip' },
    handler: 'Automation_RemoveClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_moveClip',
    channels: ['xleth:automation:moveClip'],
    api: { 'automation.moveClip': 'xleth:automation:moveClip' },
    handler: 'Automation_MoveClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_resizeClip',
    channels: ['xleth:automation:resizeClip'],
    api: { 'automation.resizeClip': 'xleth:automation:resizeClip' },
    handler: 'Automation_ResizeClip',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_resizeClipLeft',
    channels: ['xleth:automation:resizeClipLeft'],
    api: { 'automation.resizeClipLeft': 'xleth:automation:resizeClipLeft' },
    handler: 'Automation_ResizeClipLeft',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_makeClipUnique',
    channels: ['xleth:automation:makeClipUnique'],
    api: { 'automation.makeClipUnique': 'xleth:automation:makeClipUnique' },
    handler: 'Automation_MakeClipUnique',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_addPoint',
    channels: ['xleth:automation:addPoint'],
    api: { 'automation.addPoint': 'xleth:automation:addPoint' },
    handler: 'Automation_AddPoint',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_removePoint',
    channels: ['xleth:automation:removePoint'],
    api: { 'automation.removePoint': 'xleth:automation:removePoint' },
    handler: 'Automation_RemovePoint',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_movePoint',
    channels: ['xleth:automation:movePoint'],
    api: { 'automation.movePoint': 'xleth:automation:movePoint' },
    handler: 'Automation_MovePoint',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_setPointCurve',
    channels: ['xleth:automation:setPointCurve'],
    api: { 'automation.setPointCurve': 'xleth:automation:setPointCurve' },
    handler: 'Automation_SetPointCurve',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_setEnvelopePoints',
    channels: ['xleth:automation:setEnvelopePoints'],
    api: { 'automation.setEnvelopePoints': 'xleth:automation:setEnvelopePoints' },
    handler: 'Automation_SetEnvelopePoints',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_getClipsForEffectInstance',
    channels: ['xleth:automation:getClipsForEffectInstance'],
    api: { 'automation.getClipsForEffectInstance': 'xleth:automation:getClipsForEffectInstance' },
    handler: 'Automation_GetClipsForEffectInstance',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_removeForEffectInstance',
    channels: ['xleth:automation:removeForEffectInstance'],
    api: { 'automation.removeForEffectInstance': 'xleth:automation:removeForEffectInstance' },
    handler: 'Automation_RemoveForEffectInstance',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_getBaseValue',
    channels: ['xleth:automation:getBaseValue'],
    api: { 'automation.getBaseValue': 'xleth:automation:getBaseValue' },
    handler: 'Automation_GetBaseValue',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_setBaseValue',
    channels: ['xleth:automation:setBaseValue'],
    api: { 'automation.setBaseValue': 'xleth:automation:setBaseValue' },
    handler: 'Automation_SetBaseValue',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_evaluateAtTick',
    channels: ['xleth:automation:evaluateAtTick'],
    api: { 'automation.evaluateAtTick': 'xleth:automation:evaluateAtTick' },
    handler: 'Automation_EvaluateAtTick',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_getPlanDiagnostics',
    channels: ['xleth:automation:getPlanDiagnostics'],
    api: { 'automation.getPlanDiagnostics': 'xleth:automation:getPlanDiagnostics' },
    handler: 'Automation_GetPlanDiagnostics',
    returns: 'value',
    binary: null,
  },
  {
    method: 'automation_refreshPlan',
    channels: ['xleth:automation:refreshPlan'],
    api: { 'automation.refreshPlan': 'xleth:automation:refreshPlan' },
    handler: 'Automation_RefreshPlan',
    returns: 'void',
    binary: null,
  },

  // ── Sample Sandbox (SB-2 bridge over SB-1's SandboxCore/SandboxRenderer) ──
  // Every op-stack mutation is undoable (routes through xleth::sandbox's own
  // Command classes); open/close and render/getRenderedBuffer/bake are not —
  // opening a workspace and running its renderer are not content edits.
  {
    method: 'sandbox_open',
    channels: ['xleth:sandbox:open'],
    api: { 'sandbox.open': 'xleth:sandbox:open' },
    handler: 'Sandbox_Open',
    returns: 'value',
    binary: null,
  },
  {
    // Copies a layer WITH its op-stack and mix params. Undoable
    // (DuplicateSandboxLayerCommand) unlike open/close, because unlike them it
    // produces new content rather than just a view onto existing content.
    method: 'sandbox_duplicateLayer',
    channels: ['xleth:sandbox:duplicateLayer'],
    api: { 'sandbox.duplicateLayer': 'xleth:sandbox:duplicateLayer' },
    handler: 'Sandbox_DuplicateLayer',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_close',
    channels: ['xleth:sandbox:close'],
    api: { 'sandbox.close': 'xleth:sandbox:close' },
    handler: 'Sandbox_Close',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_stackAdd',
    channels: ['xleth:sandbox:stackAdd'],
    api: { 'sandbox.stackAdd': 'xleth:sandbox:stackAdd' },
    handler: 'Sandbox_StackAdd',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_stackRemove',
    channels: ['xleth:sandbox:stackRemove'],
    api: { 'sandbox.stackRemove': 'xleth:sandbox:stackRemove' },
    handler: 'Sandbox_StackRemove',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_stackReorder',
    channels: ['xleth:sandbox:stackReorder'],
    api: { 'sandbox.stackReorder': 'xleth:sandbox:stackReorder' },
    handler: 'Sandbox_StackReorder',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_stackSetParam',
    channels: ['xleth:sandbox:stackSetParam'],
    api: { 'sandbox.stackSetParam': 'xleth:sandbox:stackSetParam' },
    handler: 'Sandbox_StackSetParam',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_stackSetBypassed',
    channels: ['xleth:sandbox:stackSetBypassed'],
    api: { 'sandbox.stackSetBypassed': 'xleth:sandbox:stackSetBypassed' },
    handler: 'Sandbox_StackSetBypassed',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_render',
    channels: ['xleth:sandbox:render'],
    api: { 'sandbox.render': 'xleth:sandbox:render' },
    handler: 'Sandbox_Render',
    returns: 'value',
    binary: null,
  },
  {
    // data: interleaved float32 PCM as a real Buffer — see Sandbox_GetRenderedBuffer.
    // No special-case needed in addon-worker.js: the fork uses
    // serialization:'advanced', which preserves Buffer identity across IPC
    // (same reason midi_executeImport's noteData survives unconverted).
    method: 'sandbox_getRenderedBuffer',
    channels: ['xleth:sandbox:getRenderedBuffer'],
    api: { 'sandbox.getRenderedBuffer': 'xleth:sandbox:getRenderedBuffer' },
    handler: 'Sandbox_GetRenderedBuffer',
    returns: 'value',
    binary: 'sandboxBuffer',
  },
  {
    // data: one uint8 token per (frame, bin) — see Sandbox_GetSpectrogram.
    // Same transport as sandbox_getRenderedBuffer: fork uses
    // serialization:'advanced', Buffer identity survives unconverted.
    method: 'sandbox_getSpectrogram',
    channels: ['xleth:sandbox:getSpectrogram'],
    api: { 'sandbox.getSpectrogram': 'xleth:sandbox:getSpectrogram' },
    handler: 'Sandbox_GetSpectrogram',
    returns: 'value',
    binary: 'sandboxBuffer',
  },
  {
    // frames: interleaved (f0Hz, confidence) float32 pairs, one pair per
    // analysis hop — see Sandbox_GetPitchTrack. Same transport as
    // sandbox_getRenderedBuffer/sandbox_getSpectrogram: fork uses
    // serialization:'advanced', Buffer identity survives unconverted.
    method: 'sandbox_getPitchTrack',
    channels: ['xleth:sandbox:getPitchTrack'],
    api: { 'sandbox.getPitchTrack': 'xleth:sandbox:getPitchTrack' },
    handler: 'Sandbox_GetPitchTrack',
    returns: 'value',
    binary: 'sandboxBuffer',
  },
  {
    method: 'sandbox_bake',
    channels: ['xleth:sandbox:bake'],
    api: { 'sandbox.bake': 'xleth:sandbox:bake' },
    handler: 'Sandbox_Bake',
    returns: 'value',
    binary: null,
  },
  {
    // Captures a range of the layer's published render into the session-local
    // clipboard store (SB-4). Not undoable — see Sandbox_CopySelection. CUT is
    // this call followed by sandbox_stackAdd({type:'cut', ...}) on the same
    // range; PASTE and INSERT SILENCE are both sandbox_stackAdd({type:'paste'})
    // — no dedicated bridge calls needed for either.
    method: 'sandbox_copySelection',
    channels: ['xleth:sandbox:copySelection'],
    api: { 'sandbox.copySelection': 'xleth:sandbox:copySelection' },
    handler: 'Sandbox_CopySelection',
    returns: 'value',
    binary: null,
  },

  // ── Sample Sandbox layering + bake (SB-5) ──────────────────────────────────
  // Layer mix params (gain/pan/offset/mute/solo) live OUTSIDE the op-stack, so
  // none of these three dirty a layer's render. Composite render/bake mix every
  // layer's own published render by those params — see SandboxRenderer::
  // renderComposite. sandbox_bakeComposite is undoable (BakeSandboxCompositeCommand);
  // sandbox_renderComposite is not, same reasoning as sandbox_render.
  {
    method: 'sandbox_setLayerMix',
    channels: ['xleth:sandbox:setLayerMix'],
    api: { 'sandbox.setLayerMix': 'xleth:sandbox:setLayerMix' },
    handler: 'Sandbox_SetLayerMix',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_setLayerMuted',
    channels: ['xleth:sandbox:setLayerMuted'],
    api: { 'sandbox.setLayerMuted': 'xleth:sandbox:setLayerMuted' },
    handler: 'Sandbox_SetLayerMuted',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_setLayerSoloed',
    channels: ['xleth:sandbox:setLayerSoloed'],
    api: { 'sandbox.setLayerSoloed': 'xleth:sandbox:setLayerSoloed' },
    handler: 'Sandbox_SetLayerSoloed',
    returns: 'value',
    binary: null,
  },
  {
    // data: interleaved float32 PCM as a real Buffer — same transport as
    // sandbox_getRenderedBuffer.
    method: 'sandbox_renderComposite',
    channels: ['xleth:sandbox:renderComposite'],
    api: { 'sandbox.renderComposite': 'xleth:sandbox:renderComposite' },
    handler: 'Sandbox_RenderComposite',
    returns: 'value',
    binary: 'sandboxBuffer',
  },
  {
    method: 'sandbox_bakeComposite',
    channels: ['xleth:sandbox:bakeComposite'],
    api: { 'sandbox.bakeComposite': 'xleth:sandbox:bakeComposite' },
    handler: 'Sandbox_BakeComposite',
    returns: 'value',
    binary: null,
  },
  {
    // SPC selection's COPY TO NEW LAYER — see Sandbox_ExtractSelection's own
    // comment (XlethEngineService.cpp) for why this reuses
    // BakeSandboxCompositeCommand rather than a new command type.
    method: 'sandbox_extractSelection',
    channels: ['xleth:sandbox:extractSelection'],
    api: { 'sandbox.extractSelection': 'xleth:sandbox:extractSelection' },
    handler: 'Sandbox_ExtractSelection',
    returns: 'value',
    binary: null,
  },

  // ── Sample Sandbox swap-in / workspace / history (SB-6) ────────────────────
  // sandbox_swapIn is undoable (SwapSandboxSampleCommand). sandbox_undo /
  // sandbox_redo drive the ONE shared UndoManager — the Sandbox has no second
  // stack — but refuse when the entry on top is not a sandbox edit, so the
  // panel's Undo button can never undo a timeline clip move. getWorkspace /
  // getHistory are pure reads.
  {
    method: 'sandbox_swapIn',
    channels: ['xleth:sandbox:swapIn'],
    api: { 'sandbox.swapIn': 'xleth:sandbox:swapIn' },
    handler: 'Sandbox_SwapIn',
    returns: 'value',
    binary: null,
  },
  {
    // Returns SandboxCore::toJson() as a JSON STRING (same convention as
    // automation_getPlanDiagnostics) — the caller JSON.parses it.
    method: 'sandbox_getWorkspace',
    channels: ['xleth:sandbox:getWorkspace'],
    api: { 'sandbox.getWorkspace': 'xleth:sandbox:getWorkspace' },
    handler: 'Sandbox_GetWorkspace',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_undo',
    channels: ['xleth:sandbox:undo'],
    api: { 'sandbox.undo': 'xleth:sandbox:undo' },
    handler: 'Sandbox_Undo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_redo',
    channels: ['xleth:sandbox:redo'],
    api: { 'sandbox.redo': 'xleth:sandbox:redo' },
    handler: 'Sandbox_Redo',
    returns: 'value',
    binary: null,
  },
  {
    method: 'sandbox_getHistory',
    channels: ['xleth:sandbox:getHistory'],
    api: { 'sandbox.getHistory': 'xleth:sandbox:getHistory' },
    handler: 'Sandbox_GetHistory',
    returns: 'value',
    binary: null,
  },

];

// Binary kinds addon-worker.js knows how to transport. A manifest entry with
// any other value is a wiring mistake, caught by validateManifest().
const KNOWN_BINARY_KINDS = new Set(['frame', 'midiImport', 'sandboxBuffer']);

// Graph-broadcast keys rpc-registry.js knows how to map to a key function
// (electron-main/effects.js's trackKey / masterKey). The field is optional —
// absent or null means plain pass-through, no broadcast.
const KNOWN_GRAPH_KEYS = new Set(['track', 'master']);

function validateManifest() {
  const methods = new Set();
  const channels = new Set();
  const apiPaths = new Set();
  for (const m of METHODS) {
    if (!m.method || typeof m.method !== 'string')
      throw new Error(`rpc-manifest: entry with missing method name`);
    if (methods.has(m.method))
      throw new Error(`rpc-manifest: duplicate method '${m.method}'`);
    methods.add(m.method);
    if (!Array.isArray(m.channels) || m.channels.length === 0)
      throw new Error(`rpc-manifest: '${m.method}' has no channels`);
    for (const ch of m.channels) {
      if (channels.has(ch))
        throw new Error(`rpc-manifest: duplicate channel '${ch}'`);
      channels.add(ch);
    }
    if (!m.api || typeof m.api !== 'object')
      throw new Error(`rpc-manifest: '${m.method}' has no api map`);
    for (const [apiPath, ch] of Object.entries(m.api)) {
      if (apiPaths.has(apiPath))
        throw new Error(`rpc-manifest: duplicate api path '${apiPath}'`);
      apiPaths.add(apiPath);
      if (!m.channels.includes(ch))
        throw new Error(
          `rpc-manifest: api '${apiPath}' targets '${ch}' which is not a channel of '${m.method}'`);
    }
    if (!m.handler || typeof m.handler !== 'string')
      throw new Error(`rpc-manifest: '${m.method}' has no engine handler symbol`);
    if (m.returns !== 'value' && m.returns !== 'void')
      throw new Error(`rpc-manifest: '${m.method}' returns must be 'value' or 'void'`);
    if (m.binary !== null && !KNOWN_BINARY_KINDS.has(m.binary))
      throw new Error(`rpc-manifest: '${m.method}' has unknown binary kind '${m.binary}'`);
    if (m.graph !== undefined && m.graph !== null && !KNOWN_GRAPH_KEYS.has(m.graph))
      throw new Error(`rpc-manifest: '${m.method}' has unknown graph key '${m.graph}'`);
  }
  return true;
}

// Build window.xleth.* wrappers from the manifest. `target` is the object
// literal preload.js just created; nested namespaces (timeline, video, …)
// already exist there, but are created on demand so a manifest entry can
// introduce a new namespace without touching preload.js.
function attachRpcWrappers(target, invoke) {
  for (const m of METHODS) {
    for (const [apiPath, channel] of Object.entries(m.api)) {
      const parts = apiPath.split('.');
      let obj = target;
      for (let i = 0; i < parts.length - 1; i++) {
        if (!obj[parts[i]]) obj[parts[i]] = {};
        obj = obj[parts[i]];
      }
      obj[parts[parts.length - 1]] = (...args) => invoke(channel, ...args);
    }
  }
}

module.exports = { METHODS, validateManifest, attachRpcWrappers };
