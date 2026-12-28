#include "render/MasterFxRenderer.h"

#include "render/GridCompositor.h"

#include <algorithm>
#include <cmath>

namespace xleth {

namespace {

constexpr double kPi = 3.14159265358979323846;

// The modes of shaders/MasterFx.hlsl. 0 is a crossfade; only the effects
// masterFxTypeAllowed accepts ever get here.
int shaderModeFor(SnapshotTransition::Type type)
{
    switch (type) {
        case SnapshotTransition::Type::Zoom:         return 4;
        case SnapshotTransition::Type::OutThenIn:    return 6;
        case SnapshotTransition::Type::Pixelate:     return 8;
        case SnapshotTransition::Type::Glitch:       return 9;
        case SnapshotTransition::Type::BlurThrough:  return 10;
        case SnapshotTransition::Type::Displacement: return 11;
        default:                                     return 0;
    }
}

} // namespace

std::vector<ResolvedMasterFx> resolveMasterFx(const std::vector<MasterFx>& list, double tick)
{
    std::vector<ResolvedMasterFx> out;
    for (const MasterFx& fx : list) {
        if (!fx.enabled) continue;
        const float intensity = masterFxIntensityAt(fx, tick);
        if (intensity <= 1e-4f) continue;
        ResolvedMasterFx r{ fx.params, intensity };
        // Held at one Intensity the glitch would freeze, so it also steps every
        // 1/32 note. From the tick alone: preview and export draw the same frame.
        if (r.params.type == SnapshotTransition::Type::Glitch)
            r.params.effectSeed += static_cast<int>(std::fmod(std::floor(std::max(tick, 0.0) / 120.0), 1024.0));
        out.push_back(r);
    }
    return out;
}

void renderMasterFx(const std::vector<ResolvedMasterFx>& fx, GridCompositor& compositor)
{
    if (fx.empty()) return;
    RTPool::RTPair& pair = compositor.acquireMasterFxTargets();
    ID3D11ShaderResourceView* frame = compositor.getRenderTargetSRV();
    if (!pair.rtvA || !pair.srvA || !frame) return;
    for (const ResolvedMasterFx& r : fx) {
        const SnapshotTransition& p = r.params;
        // The picture blended with itself. Every allowed effect is at full
        // strength at progress 0.5, so that is Intensity 1.
        compositor.masterFxPass(frame, frame,
                                shaderModeFor(p.type), r.intensity * 0.5f,
                                static_cast<float>(p.geomAngleDeg * kPi / 180.0),
                                p.zoomAmount,
                                p.pixelateMaxBlockPx,
                                p.glitchIntensity, p.glitchBlockPx,
                                p.blurRadiusPx,
                                p.displacementAmount, p.displacementScale,
                                p.effectSeed, pair.rtvA.Get());
        // Back into the readback target (a crossfade at progress 0 is a copy).
        compositor.masterFxPass(pair.srvA.Get(), pair.srvA.Get(), 0, 0.0f);
    }
}

} // namespace xleth
