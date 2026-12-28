#pragma once

// ---------------------------------------------------------------------------
// MasterFxRenderer — draws the master video channel (MasterFx): effects over
// the whole finished picture. The live preview (XlethSvcVideoThread.cpp) and
// the export (OfflineRenderer.cpp) both call it, once per composited frame, so
// they draw the same frame.
// ---------------------------------------------------------------------------

#include <vector>

#include "model/TimelineTypes.h"   // MasterFx, SnapshotTransition

class GridCompositor;

namespace xleth {

// One effect that draws on this frame: its settings and its Intensity here.
struct ResolvedMasterFx {
    SnapshotTransition params;
    float              intensity = 0.0f;   // (0, 1]
};

// The effects that draw at `tick`, in order. Plain data: nothing aliases the
// model afterwards. Empty (no allocation) for a project without any.
std::vector<ResolvedMasterFx> resolveMasterFx(const std::vector<MasterFx>& list, double tick);

// Draw them over the finished frame in the compositor's readback target. Call
// once per composited frame, after everything else is drawn and before readback.
void renderMasterFx(const std::vector<ResolvedMasterFx>& fx, GridCompositor& compositor);

} // namespace xleth
