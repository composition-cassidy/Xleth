#pragma once

// ─── ClapLatencyObserver (P6) ────────────────────────────────────────────────
// JUCE-free. A CLAP plugin may change its latency outside every owner path: it
// calls host->request_restart(), and the host re-activates it on the main-thread
// tick. GuardedPluginWrapper implements this to run its non-RT
// refreshReportedLatency() and raise the graph's LatencyChangeSignal.
//
// Called on the main thread only, after the restart finished, and only when the
// reported latency actually changed. Never from processBlock or prepareToPlay
// (the wrapper's own prepareToPlay already refreshes).

namespace xleth::clap {

class LatencyObserver
{
public:
    virtual ~LatencyObserver() = default;
    virtual void clapLatencyChangedOutsideOwnerPaths() = 0;
};

} // namespace xleth::clap
