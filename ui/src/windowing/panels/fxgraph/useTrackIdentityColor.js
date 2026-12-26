import useTrackList from '../../../useTrackList.js'
import useTrackIdentityColors from '../../../components/inspector/useTrackIdentityColors.js'

// The identity colour of one track, resolved the way the arrangement and the Devices chain
// resolve it (the same palette, the same auto colour), so the FX Graph header wears the
// colour the track has everywhere else. undefined for no track or one with no colour yet.
export default function useTrackIdentityColor(trackId) {
  const colors = useTrackIdentityColors(useTrackList())
  return typeof trackId === 'number' ? colors[trackId] : undefined
}
