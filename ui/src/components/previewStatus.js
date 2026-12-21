// Why the preview shows no picture, in the user's words. Pure: VideoPreview feeds it
// the project as getTracks / getGridLayout / getSources / getRegions /
// getAllPatterns / getPatternBlocks / getClips return it, plus the missing media
// from project.validateMedia and the transport.
//
// The kinds, most serious first:
//   failure     the preview surface did not open (the engine draws nowhere)
//   no-media    the project has no media with a picture
//   not-placed  some tracks play picture, but none is in the video
//   unused      there is picture media, but no track plays it and nothing is in the video
//   hidden      every layer in the video is turned off
//   missing     every visible layer's media is missing on disk
//   gap         (stopped only) nothing in the video plays at the playhead
// null means a picture is expected.
//
// A gap while playing is normal (notes start and stop), so it is only reported
// while stopped, where a black frame looks like a fault.

/** Whether a track's picture is off. Mute hides both sound and picture. */
export function trackPictureHidden(track) {
  return !!track?.muted || !!track?.videoHidden
}

function pictureRegionIds(sources, regions) {
  const pictureSources = new Set((sources ?? []).filter((s) => s && s.hasVideo !== false).map((s) => s.id))
  const out = new Set()
  for (const r of regions ?? []) if (r && pictureSources.has(r.sourceId)) out.add(r.id)
  return out
}

/** The events (clips and blocks) that can put a picture on each track. */
function pictureEventsByTrack({ clips, blocks, patterns }, pictureRegions) {
  const patternById = new Map((patterns ?? []).map((p) => [p.id, p]))
  const byTrack = new Map()
  const add = (trackId, ev) => {
    if (!byTrack.has(trackId)) byTrack.set(trackId, [])
    byTrack.get(trackId).push(ev)
  }
  for (const c of clips ?? []) {
    if (pictureRegions.has(c.regionId)) add(c.trackId, { kind: 'clip', clip: c })
  }
  for (const b of blocks ?? []) {
    const p = patternById.get(b.patternId)
    if (p && pictureRegions.has(p.regionId) && (p.notes?.length ?? 0) > 0) add(b.trackId, { kind: 'block', block: b, pattern: p })
  }
  return byTrack
}

// Where `tick` falls inside a block's pattern, or null outside the block.
function blockLocalTick(block, pattern, tick) {
  if (tick < block.positionTicks || tick >= block.positionTicks + block.durationTicks) return null
  const local = tick - block.positionTicks + (block.offsetTicks ?? 0)
  const len = pattern.lengthTicks ?? 0
  return block.loopEnabled && len > 0 ? local % len : local
}

function eventPlaysAt(ev, tick) {
  if (ev.kind === 'clip') return tick >= ev.clip.positionTicks && tick < ev.clip.positionTicks + ev.clip.durationTicks
  const local = blockLocalTick(ev.block, ev.pattern, tick)
  if (local == null) return false
  return ev.pattern.notes.some((n) => local >= n.positionTicks && local < n.positionTicks + n.durationTicks)
}

function eventStartsBefore(ev, tick) {
  if (ev.kind === 'clip') return ev.clip.positionTicks <= tick
  const first = Math.min(...ev.pattern.notes.map((n) => n.positionTicks))
  return ev.block.positionTicks + Math.max(0, first - (ev.block.offsetTicks ?? 0)) <= tick
}

// The first tick after `tick` where the event shows a picture, or Infinity.
function nextStart(ev, tick) {
  if (ev.kind === 'clip') return ev.clip.positionTicks > tick ? ev.clip.positionTicks : Infinity
  const { block, pattern } = ev
  const end = block.positionTicks + block.durationTicks
  const len = pattern.lengthTicks ?? 0
  const offset = block.offsetTicks ?? 0
  const from = Math.max(tick + 1, block.positionTicks)
  let best = Infinity
  for (const n of pattern.notes) {
    // Absolute start of this note's first repeat at or after `from`.
    let at = block.positionTicks + n.positionTicks - offset
    if (block.loopEnabled && len > 0) {
      if (at < from) at += Math.ceil((from - at) / len) * len
    } else if (at < from) continue
    if (at < end && at < best) best = at
  }
  return best
}

/**
 * @returns {null | { kind: string, title: string, detail: string, trackIds?: number[], nextTick?: number|null, missing?: string[] }}
 */
export function previewStatus({
  mode, tracks = [], layout, sources = [], regions = [], patterns = [], blocks = [], clips = [],
  missing = [], playheadTick = 0, playing = false,
}) {
  if (mode === 'no-shm' || mode === 'shm-error') {
    return {
      kind: 'failure',
      title: 'Preview unavailable',
      detail: 'The video engine could not open its picture. Sound and editing still work; restart XLETH to try again.',
    }
  }

  const pictureRegions = pictureRegionIds(sources, regions)
  const events = pictureEventsByTrack({ clips, blocks, patterns }, pictureRegions)
  const trackById = new Map(tracks.map((t) => [t.id, t]))
  const placedIds = (layout?.fullscreenLayers ?? []).map((l) => l.trackId).filter((id) => trackById.has(id))

  if (placedIds.length === 0) {
    if (pictureRegions.size === 0 && !(sources ?? []).some((s) => s && s.hasVideo !== false)) {
      return {
        kind: 'no-media',
        title: 'Nothing to show yet',
        detail: 'Import a video in Media, mark samples from it, then play them from a track.',
      }
    }
    const waiting = tracks.filter((t) => !(t.cloneOf >= 0) && events.has(t.id)).map((t) => t.id)
    if (waiting.length > 0) {
      return {
        kind: 'not-placed',
        title: 'Nothing is in the video yet',
        detail: `${waiting.length === 1 ? '1 track plays' : `${waiting.length} tracks play`} picture, but a track only shows once it is a layer.`,
        trackIds: waiting,
      }
    }
    return {
      kind: 'unused',
      title: 'Nothing is in the video yet',
      detail: 'No track plays a sample with picture. Put one in a pattern or as a clip, then add its track to the video.',
    }
  }

  const visible = placedIds.filter((id) => !trackPictureHidden(trackById.get(id)))
  if (visible.length === 0) {
    return {
      kind: 'hidden',
      title: placedIds.length === 1 ? 'The only layer is hidden' : `All ${placedIds.length} layers are hidden`,
      detail: 'Their pictures are switched off. Click the eye on a track to show it again.',
      trackIds: placedIds,
    }
  }

  const missingSources = new Set(missing.filter((m) => m && m.found === false && m.sourceId >= 0).map((m) => m.sourceId))
  if (missingSources.size > 0) {
    const regionSource = new Map(regions.map((r) => [r.id, r.sourceId]))
    const patternRegion = new Map(patterns.map((p) => [p.id, p.regionId]))
    const sourceOf = (ev) => regionSource.get(ev.kind === 'clip' ? ev.clip.regionId : patternRegion.get(ev.block.patternId))
    const withMedia = visible.filter((id) => events.has(id))
    const allMissing = withMedia.length > 0
      && withMedia.every((id) => events.get(id).every((ev) => missingSources.has(sourceOf(ev))))
    if (allMissing) {
      const names = missing.filter((m) => m.found === false && m.sourceId >= 0).map((m) => m.displayName || m.filePath).filter(Boolean)
      return {
        kind: 'missing',
        title: 'The video files are missing',
        detail: 'These layers play media that is not on disk any more. Relink it in Media.',
        missing: [...new Set(names)],
      }
    }
  }

  if (playing) return null
  for (const id of visible) {
    const evs = events.get(id) ?? []
    const t = trackById.get(id)
    if (evs.some((ev) => eventPlaysAt(ev, playheadTick))) return null
    if (t?.videoHoldLastFrame && evs.some((ev) => eventStartsBefore(ev, playheadTick))) return null
  }
  let nextTick = Infinity
  for (const id of visible) {
    for (const ev of events.get(id) ?? []) nextTick = Math.min(nextTick, nextStart(ev, playheadTick))
  }
  return {
    kind: 'gap',
    title: 'Nothing plays at the playhead',
    detail: 'No layer in the video has a note or clip here.',
    nextTick: Number.isFinite(nextTick) ? nextTick : null,
  }
}
