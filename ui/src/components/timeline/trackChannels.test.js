import { describe, expect, it } from 'vitest'
import { channelFlags, toggleChannel, trackChannels } from './trackChannels.js'

describe('track sound and picture switches', () => {
  it('reads the stored flags of existing projects', () => {
    expect(trackChannels({})).toEqual({ audio: true, video: true })
    expect(trackChannels({ muted: true })).toEqual({ audio: false, video: false })
    expect(trackChannels({ visualOnly: true })).toEqual({ audio: false, video: true })
    expect(trackChannels({ videoHidden: true })).toEqual({ audio: true, video: false })
  })

  it('each switch changes only its own channel', () => {
    expect(toggleChannel({}, 'audio')).toEqual({ muted: false, visualOnly: true, videoHidden: false })
    expect(toggleChannel({}, 'video')).toEqual({ muted: false, visualOnly: false, videoHidden: true })
    expect(toggleChannel({ visualOnly: true }, 'audio')).toEqual({ muted: false, visualOnly: false, videoHidden: false })
    expect(toggleChannel({ videoHidden: true }, 'video')).toEqual({ muted: false, visualOnly: false, videoHidden: false })
  })

  it('both off is a plain mute, and a muted track comes back one channel at a time', () => {
    expect(toggleChannel({ visualOnly: true }, 'video')).toEqual({ muted: true, visualOnly: false, videoHidden: false })
    expect(toggleChannel({ videoHidden: true }, 'audio')).toEqual({ muted: true, visualOnly: false, videoHidden: false })
    expect(toggleChannel({ muted: true }, 'audio')).toEqual({ muted: false, visualOnly: false, videoHidden: true })
    expect(toggleChannel({ muted: true }, 'video')).toEqual({ muted: false, visualOnly: true, videoHidden: false })
    expect(channelFlags(false, false).muted).toBe(true)
  })
})
