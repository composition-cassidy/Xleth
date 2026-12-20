import { readFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { describe, expect, it } from 'vitest'

// The Inspector, Layers, Devices, Mixer and Piano Roll each hold their own copy of
// the track list and refresh it on 'timeline-tracks-changed'. A track edit made in
// the arrangement that skips the event leaves them on the old track (the rename bug:
// the Inspector kept "Track 1" after the header and the mixer said "BASS").
const src = readFileSync(fileURLToPath(new URL('../TimelineView.jsx', import.meta.url)), 'utf8').replace(/\r\n/g, '\n')
const body = (name) => {
  const start = src.indexOf(`const ${name} = useCallback(`)
  expect(start, name).toBeGreaterThan(-1)
  return src.slice(start, src.indexOf('\n  }, [', start))
}

describe('arrangement track edits reach every panel', () => {
  it('fetchTracks reloads and then announces', () => {
    const fn = body('fetchTracks')
    expect(fn).toMatch(/await loadTracks\(\)\s+announceTracks\(\)/)
    expect(body('announceTracks')).toContain("new Event('timeline-tracks-changed')")
  })

  it('a rename announces itself', () => {
    expect(body('handleRename')).toContain('announceTracks()')
  })

  it("the arrangement's own listener skips its echo and never re-announces", () => {
    const listener = src.slice(src.indexOf('const onTracksChanged = (e) => {'), src.indexOf('const onRegionAudioLoaded'))
    expect(listener).toMatch(/if \(selfTracksNotifyRef\.current \|\| selfHistoryRef\.current\) return/)
    expect(listener).not.toContain('fetchTracks()')
  })

  it.each(['handleMute', 'handleSolo', 'handlePearl', 'handleVisualOnly', 'handleSetTrackColor', 'handleRemove'])(
    '%s goes through fetchTracks', (name) => {
      expect(body(name)).toContain('await fetchTracks()')
    })
})
