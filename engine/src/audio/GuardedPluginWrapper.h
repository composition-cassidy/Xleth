#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "audio/LatencyChangeSignal.h"
#include "audio/SidechainCapability.h"
#include "audio/clap/ClapLatencyObserver.h"

#include <atomic>
#include <memory>
#include <string>

class NamedAudioRing;

// ─── GuardedPluginWrapper ───────────────────────────────────────────────────
// Transparent juce::AudioProcessor wrapper that intercepts processBlock (and
// reset/release/prepare during recovery) behind a Structured Exception Handler.
// Used for EVERY third-party plugin node in AudioGraph, whatever its format
// (VST3, and VST2 since P3): AudioGraph::createEffect wraps any instance the
// registry's format manager creates. Stock XlethEffectBase processors are NOT
// wrapped — we want their crashes to surface immediately.
//
// On first SEH exception inside processBlock:
//   • crashed_ is set (atomic)
//   • subsequent processBlock calls return immediately (passthrough: the APG
//     render sequence leaves the input audio in the buffer, so a no-op equals
//     dry signal)
//   • no other call reaches the plugin either, not even its destructor (it is
//     leaked): it may have died holding a lock, and waiting on that lock froze
//     the whole engine on the next seek
//   • getChainState() exposes "crashed": true so the UI can display a badge
//
// Recovery:
//   Call resetCrashed() from the main thread.  It attempts releaseResources +
//   prepareToPlay + reset inside a guard.  If that succeeds, clears crashed_.
//   If the reset itself faults, the node stays bypassed permanently.
//
// Latency:
//   Non-realtime owner paths call refreshReportedLatency() after prepare,
//   state restore, parameter/program changes, or crash recovery. processBlock()
//   never publishes host-visible latency or marks graph/PDC state dirty.
//   P6: one exception for CLAP. A CLAP plugin changes latency through
//   host->request_restart(), which the CLAP host services on the main-thread
//   tick - outside every owner path. The CLAP instance then calls
//   clapLatencyChangedOutsideOwnerPaths() (main thread, after the restart,
//   never from processBlock/prepareToPlay), which runs the same
//   refreshReportedLatency() and raises the owning graph's LatencyChangeSignal
//   so MixEngine's applier thread recomputes PDC.

class GuardedPluginWrapper : public juce::AudioProcessor,
                             private xleth::clap::LatencyObserver
{
public:
    explicit GuardedPluginWrapper(std::unique_ptr<juce::AudioProcessor> inner);
    ~GuardedPluginWrapper() override;

    // ── juce::AudioProcessor overrides ──────────────────────────────────
    const juce::String getName() const override
    {
        // Prefer the live value when the plugin is healthy — some VST3s initialise
        // their name lazily and the constructor-cached value may be empty.
        if (inner_ && !crashed_.load(std::memory_order_acquire))
        {
            const auto n = inner_->getName();
            if (n.isNotEmpty()) return n;
        }
        return cachedName_.isNotEmpty() ? cachedName_ : juce::String("GuardedWrapper");
    }

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void reset() override;

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;

    // Bus-layout negotiation is forwarded to the inner plugin (SEH-guarded). The
    // wrapper mirrors the inner's bus structure, so the APG sizes the process
    // buffer for the real (main + optional sidechain) channel count and JUCE's
    // own bus-buffer math inside the inner lines up without manual marshaling.
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;

    bool   acceptsMidi()          const override { return inner_ && inner_->acceptsMidi(); }
    bool   producesMidi()         const override { return inner_ && inner_->producesMidi(); }
    bool   isMidiEffect()         const override { return inner_ && inner_->isMidiEffect(); }
    double getTailLengthSeconds() const override { return inner_ ? inner_->getTailLengthSeconds() : 0.0; }

    bool hasEditor() const override              { return inner_ && inner_->hasEditor(); }
    juce::AudioProcessorEditor* createEditor() override;

    int  getNumPrograms() override                             { return inner_ ? inner_->getNumPrograms() : 1; }
    int  getCurrentProgram() override                          { return inner_ ? inner_->getCurrentProgram() : 0; }
    void setCurrentProgram(int index) override;
    const juce::String getProgramName(int index) override      { return inner_ ? inner_->getProgramName(index) : juce::String(); }
    void changeProgramName(int index, const juce::String& newName) override;

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorParameter* getBypassParameter() const override
    {
        return inner_ ? inner_->getBypassParameter() : nullptr;
    }

    // ── Wrapper-specific API (main thread) ──────────────────────────────
    juce::AudioProcessor*       getInner()       noexcept { return inner_.get(); }
    const juce::AudioProcessor* getInner() const noexcept { return inner_.get(); }

    bool isCrashed() const noexcept { return crashed_.load(std::memory_order_acquire); }

    // Plugin crashes since the engine started. The UI polls it to know when to warn.
    static std::uint32_t crashCount() noexcept { return crashCount_.load(std::memory_order_relaxed); }

    // ── Sidechain capability (session-only, never persisted) ────────────
    // Probed once at construction (SEH-guarded). `supported` means the inner
    // plugin accepted an aux input bus layout that can carry a sidechain key;
    // `channels` is the detected key channel count (1 or 2); `enabled` tracks
    // whether the key bus is currently active. See SidechainCapability.h.
    const xleth::SidechainCapability& getSidechainCapability() const noexcept { return capability_; }

    // True iff the optional sidechain input bus (bus 1) is currently enabled
    // with > 0 channels. Audio thread may read this; only mutated on the main
    // thread under the chains lock via setSidechainInputEnabled().
    bool isSidechainInputEnabled() const;

    // Main-thread only: enable/disable the wrapper's sidechain input bus to the
    // probed key channel set (and propagate the layout to the inner on the next
    // prepareToPlay). Returns true iff the wrapper layout actually changed (so
    // the caller can re-prepare the graph exactly once). No-op (returns false)
    // for unsupported plugins or when the bus is already in the desired state.
    bool setSidechainInputEnabled(bool enabled);

    // Attempt to recover a crashed plugin.  Returns true if the plugin is
    // now healthy (crashed_ cleared), false if the reset itself faulted
    // (plugin permanently bypassed) or the wrapper has no inner.
    bool resetCrashed();

    // Poll the wrapped plugin's reported latency from a non-audio thread and
    // publish it via setLatencySamples only when it actually changed. Returns
    // true when a new latency was published and owners should refresh PDC.
    bool refreshReportedLatency();

    // Third-party parameter owner route. The value is normalized [0, 1], and
    // paramId may be an integer index, "#<index>", or a JUCE parameter ID/name.
    bool setWrappedParameterValue(const std::string& paramId, float normalizedValue);
    bool setWrappedBypass(bool bypassed);
    bool setWrappedCurrentProgram(int index);

    int getReportedProcessorLatencySamples() const noexcept
    {
        return juce::AudioProcessor::getLatencySamples();
    }

    std::uint64_t getNonRealtimeLatencyRefreshCount() const noexcept
    {
        return nonRealtimeLatencyRefreshCount_.load(std::memory_order_acquire);
    }

    std::uint64_t getLatencyChangePublishCount() const noexcept
    {
        return latencyChangePublishCount_.load(std::memory_order_acquire);
    }

    std::uint64_t getProcessBlockLatencyPublishCount() const noexcept
    {
        return processBlockLatencyPublishCount_.load(std::memory_order_acquire);
    }

    std::uint64_t getPendingLatencyChangeFlagCount() const noexcept
    {
        return pendingLatencyChangeFlagCount_.load(std::memory_order_acquire);
    }

    std::uint64_t getStaleLatencyDetectedCount() const noexcept
    {
        return staleLatencyDetectedCount_.load(std::memory_order_acquire);
    }

    bool hasPendingLatencyChangeFlag() const noexcept
    {
        return pendingLatencyMayHaveChanged_.load(std::memory_order_acquire);
    }

    void setHostNodeId(int nodeId) noexcept
    {
        hostNodeId_.store(nodeId, std::memory_order_relaxed);
    }

    // [PDCNotify] (P6) The owning graph's signal, subscribed from computePDC the
    // same way stock effects are. Raised after a latency change the inner
    // reported outside the owner paths (see "Latency" above).
    void attachLatencyChangeSignal(const std::shared_ptr<xleth::audio::LatencyChangeSignal>& signal)
    {
        latencyChangeSignal_.store(signal, std::memory_order_release);
    }
    void detachLatencyChangeSignal()
    {
        latencyChangeSignal_.store(nullptr, std::memory_order_release);
    }

    // ── Audio streaming to editor-host (message thread only) ───────────────
    // When an out-of-process editor is open, a copy of the post-processBlock
    // audio is pushed into a named shared-memory ring so the editor-process
    // plugin instance's analyzers can stay in sync. See NamedAudioRing.h.
    //
    // PRECONDITION: both methods must be called on the message thread (the
    // thread that owns MixEngine::vstEditorCoordinators_). They must not race
    // with each other; rapid toggling is safe only if serialised by the caller.
    // enableAudioStream must not be called again before disableAudioStream.
    void enableAudioStream (const std::string& shmName,
                            int                streamSampleRate,
                            int                streamBlockSize);
    void disableAudioStream();

private:
    std::unique_ptr<juce::AudioProcessor> inner_;

    // ── Bus mirroring / sidechain capability ────────────────────────────
    // Build the wrapper's BusesProperties from the inner plugin's declared bus
    // structure (called from the ctor initializer list, before inner_ is moved).
    // Main input/output are forced stereo (the audible-path default); any
    // additional inner buses are mirrored DISABLED-by-default so the wrapper
    // starts byte-equivalent to today's stereo-only wrapper until a sidechain
    // route enables the key bus.
    static juce::AudioProcessor::BusesProperties
        makeMirroredBusesProperties(juce::AudioProcessor* inner);

    // Probe whether the inner plugin can expose a usable sidechain input bus.
    // SEH-guarded. Establishes a stereo main layout, tries a stereo then mono
    // aux input bus, and ALWAYS leaves the inner at stereo-main + sidechain
    // DISABLED (never enabled by default for runtime use). Session-only result.
    static xleth::SidechainCapability probeInnerSidechain(juce::AudioProcessor* inner);

    xleth::SidechainCapability capability_{};
    // The channel set used when the sidechain bus is enabled (stereo or mono,
    // from the probe). disabled() when unsupported.
    juce::AudioChannelSet sidechainKeySet_{ juce::AudioChannelSet::disabled() };

    // Cached so we can log safely after a crash (avoid re-entering the plugin).
    juce::String cachedName_;

    std::atomic<bool> crashed_{false};
    static inline std::atomic<std::uint32_t> crashCount_{0};
    void markCrashed() noexcept
    {
        if (!crashed_.exchange(true, std::memory_order_acq_rel))
            crashCount_.fetch_add(1, std::memory_order_relaxed);
    }

    // Last state the plugin gave or was given: what a save writes once it crashed.
    juce::MemoryBlock lastState_;

    std::atomic<std::uint64_t> nonRealtimeLatencyRefreshCount_{0};
    std::atomic<std::uint64_t> latencyChangePublishCount_{0};
    std::atomic<std::uint64_t> processBlockLatencyPublishCount_{0};
    std::atomic<std::uint64_t> pendingLatencyChangeFlagCount_{0};
    std::atomic<std::uint64_t> staleLatencyDetectedCount_{0};
    std::atomic<bool> pendingLatencyMayHaveChanged_{false};
    std::atomic<bool> ownerBypassed_{false};
    std::atomic<int> preservedActiveLatencySamples_{0};
    std::atomic<int> hostNodeId_{-1};

    // ── Audio stream to editor-host (see enable/disableAudioStream) ────────
    // hasOpenEditor_: audio-thread-safe gate. Set to true AFTER the ring is
    // constructed (release); cleared to false BEFORE the ring is destroyed,
    // followed by a sleep that drains any in-flight audio callback.
    // audioStreamRing_: mutated only from the message thread. The audio thread
    // reads .get() as a raw pointer, safe under the release/acquire discipline
    // described in NamedAudioRing.h and enableAudioStream/disableAudioStream.
    std::atomic<bool>                 hasOpenEditor_{false};
    std::unique_ptr<NamedAudioRing>   audioStreamRing_;
    int                               streamSampleRate_ = 44100;
    int                               streamBlockSize_  = 512;

    bool syncBypassStateFromInner();

    // xleth::clap::LatencyObserver (P6), main thread.
    void clapLatencyChangedOutsideOwnerPaths() override;

    std::atomic<std::shared_ptr<xleth::audio::LatencyChangeSignal>> latencyChangeSignal_;
};
