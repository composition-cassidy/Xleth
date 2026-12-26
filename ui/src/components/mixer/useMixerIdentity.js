import useTrackList from '../../useTrackList.js'
import useTrackIdentityColors from '../inspector/useTrackIdentityColors.js'

/**
 * { [trackId]: '#RRGGBB' } for the mixer strips: the same identity colour the
 * arrangement lane, the device chain and the layer list use. The mixer store does
 * not carry colour fields, so the timeline's own track list is read (and kept
 * fresh on timeline-tracks-changed), as DeviceChain does.
 */
export default function useMixerIdentity() {
  return useTrackIdentityColors(useTrackList())
}
