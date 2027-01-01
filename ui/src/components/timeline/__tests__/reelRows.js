// Motion view's Reel rows, in the shape the lane painter and hit test read.
import { buildMotionRows } from '../../../motion/rowRegistry.js'

export function reelRowsLayout({ tracks, reel, collapsed = new Set() }) {
  const rows = buildMotionRows({ tracks, expanded: new Set(), providers: [], reel, reelCollapsed: collapsed })
    .rows.filter((r) => r.kind === 'reel')
  return {
    getReelLaneRows: () => rows,
    reelRowAtY: (y) => rows.find((r) => y >= r.y && y < r.y + r.height) ?? null,
  }
}
