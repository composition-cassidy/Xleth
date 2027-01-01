// One plain line per interface term, shared by every hint that names one. The same table,
// for people, is GLOSSARY.md at the repo root: change both together.

export const GLOSSARY = {
  panCrop: 'PanCrop: how the source picture is framed inside its layer (fit, zoom, centre, rotation) and how solid it is. Moves the picture, not the layer',
  trackMotion: 'Track Motion: where the layer itself sits and moves on the canvas. Moves the layer, not the picture inside it',
  hitCurve: 'Hit curve: PanCrop motion that restarts on every note of this sample, such as a punch-in on each hit',
  followNudgeOwn: 'Follow plays the hit curve as is, Nudge adds this note\'s own keys on top, Own uses only its keys',
}

/** The glossary line for a term, then what this place adds ("… · Edits here change one clip"). */
export function termHint(term, more) {
  const line = GLOSSARY[term] ?? ''
  return more ? `${line}. ${more}` : line
}
