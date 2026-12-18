// Which PanCrop the viewer's PanCrop tool edits, from the Inspector selection.
// Pure: no React, no IPC.
//
//   a clip                 that clip's own PanCrop
//   a pattern block        the source it plays, on its track (every note)
//   a track                Pattern track: the first source it plays;
//                          Clip track: the clip under the playhead, else its first
// Returns { target, trackId, label, clip?, region, source } or { reason }.

const byStart = (a, b) => (a.positionTicks ?? 0) - (b.positionTicks ?? 0)

export function panCropTarget(selection, { tracks = [], clips = [], blocks = [], patterns = [], regions = [], sources = [] } = {}, tick = 0) {
  if (!selection) return { reason: 'Select a layer, a clip or a pattern block to frame it' }
  const regionOf = (id) => regions.find((r) => r.id === id) ?? null
  const sourceOf = (region) => (region ? sources.find((s) => s.id === region.sourceId) ?? null : null)
  const trackOf = (id) => tracks.find((t) => t.id === id) ?? null

  const forClip = (clip) => {
    const region = regionOf(clip.regionId)
    const source = sourceOf(region)
    if (!source || source.hasVideo === false) return { reason: 'This clip has no picture to frame' }
    return {
      target: { kind: 'clip', clipId: clip.id }, trackId: clip.trackId, clip, region, source,
      label: `${region?.name || 'Clip'} · this event only`,
    }
  }
  const forSource = (trackId, regionId) => {
    const region = regionOf(regionId)
    const source = sourceOf(region)
    if (!source || source.hasVideo === false) return { reason: 'This source has no picture to frame' }
    return {
      target: { kind: 'source', trackId, regionId }, trackId, region, source,
      label: `${trackOf(trackId)?.name ?? 'Pattern track'} · ${region.name || 'source'} · every note`,
    }
  }

  if (selection.kind === 'clip') {
    const clip = clips.find((c) => c.id === selection.clipId)
    return clip ? forClip(clip) : { reason: 'Loading…' }
  }
  if (selection.kind === 'blocks' && Number.isInteger(selection.regionId) && selection.regionId >= 0) {
    return forSource(selection.trackId, selection.regionId)
  }
  if (selection.kind === 'track') {
    const track = trackOf(selection.trackId)
    if (!track) return { reason: 'Loading…' }
    if (track.type === 'Pattern') {
      const srcId = track.cloneOf >= 0 ? track.cloneOf : track.id
      for (const b of blocks.filter((x) => x.trackId === srcId).sort(byStart)) {
        const p = patterns.find((x) => x.id === b.patternId)
        if (p && Number.isInteger(p.regionId) && p.regionId >= 0) return forSource(srcId, p.regionId)
      }
      return { reason: 'This layer plays no pattern yet, so there is nothing to frame' }
    }
    const mine = clips.filter((c) => c.trackId === track.id).sort(byStart)
    const under = mine.find((c) => tick >= (c.positionTicks ?? 0) && tick < (c.positionTicks ?? 0) + (c.durationTicks ?? 0))
    const clip = under ?? mine[0]
    return clip ? forClip(clip) : { reason: 'This layer has no clips yet, so there is nothing to frame' }
  }
  return { reason: 'Select one layer, clip or pattern block to frame it' }
}
