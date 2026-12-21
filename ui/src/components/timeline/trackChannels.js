// A normal track's sound and picture as two switches (the speaker and the eye in its header),
// over the three flags a project stores:
//   muted        both off (and what solo writes on the other tracks)
//   visualOnly   sound off, picture on
//   videoHidden  picture off, sound on
// Clones keep their own single Hide video switch (their mute hides only the picture).

export function trackChannels(track) {
  return {
    audio: !track?.muted && !track?.visualOnly,
    video: !track?.muted && !track?.videoHidden,
  }
}

/** The flags for a wanted pair of switches. Both off is stored as a plain mute. */
export function channelFlags(audio, video) {
  if (!audio && !video) return { muted: true, visualOnly: false, videoHidden: false }
  return { muted: false, visualOnly: !audio, videoHidden: !video }
}

/** Flip one switch ('audio' or 'video'), leaving the other as it is. */
export function toggleChannel(track, which) {
  const c = trackChannels(track)
  c[which] = !c[which]
  return channelFlags(c.audio, c.video)
}
