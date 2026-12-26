#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <nlohmann/json.hpp>

#include "audio/LatencyChangeSignal.h"
#include "audio/SourceTransformCapability.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

// ─── XlethEffectBase ────────────────────────────────────────────────────────
// Base class for all Xleth real-time insert effects.  Extends AudioProcessor
// so instances can be hosted inside a juce::AudioProcessorGraph.
//
// Features
//   APVTS   : subclass passes its ParameterLayout to the constructor; the base
//             builds the AudioProcessorValueTreeState before audio starts.
//   Smoothing: three types (Linear 20 ms, Multiplicative 30 ms, OnePole 50-100 ms).
//             Subclass calls registerSmoothedParam() from its constructor; the base
//             resolves raw-value pointers in prepareToPlay and drives smoothers
//             per block.  Subclass calls getNextSmoothedValue() per sample inside
//             processEffect().
//   Metering : 8 atomic float slots.  Subclass calls writeMeterValue() from the
//             audio thread; N-API calls readMeterValue() / getMeterAsJSON() from
//             the main thread.
//   Bypass   : 5 ms linear crossfade (wet ↔ dry).  processEffect() is always
//             called so internal state (including smoothers) stays consistent.
//   Serialization: getStateInformation / setStateInformation backed by APVTS XML.

class XlethEffectBase : public juce::AudioProcessor
{
public:
    // ── Smoothing type ──────────────────────────────────────────────────────
    enum class SmoothType { Linear, Multiplicative, OnePole };

private:
    // Forward-declared here (private, matching its full definition further
    // below) so SmoothedHandle can hold a pointer to it before it's complete.
    struct SmoothedEntry;
public:
    // ── Constructor ─────────────────────────────────────────────────────────
    // Subclass builds the parameter layout in a static factory function and
    // passes it here so the APVTS member is initialised in the MIL with *this
    // already pointing to a valid AudioProcessor.  Empty default layout keeps
    // all existing stubs that call XlethEffectBase("pluginId") compiling as-is.
    // `withSidechainInput` adds a SECOND, optional stereo input bus ("Sidechain")
    // that is DISABLED by default — so the effect's channel layout, latency, and
    // graph wiring are byte-identical to a plain stereo effect until the bus is
    // explicitly enabled (Prompt 5A: only the stock compressor declares it, and
    // only when a sidechain route targets that exact instance). Every other stock
    // effect passes `withSidechainInput == false` and is completely unaffected.
    explicit XlethEffectBase(
            const std::string& pluginId,
            juce::AudioProcessorValueTreeState::ParameterLayout layout = {},
            bool withSidechainInput = false)
        : AudioProcessor(makeBusesProperties(withSidechainInput))
        , pluginId_(pluginId)
        , apvts_(*this, nullptr, "State", std::move(layout))
    {}

    ~XlethEffectBase() override = default;

    // ── Bypass control (main thread writes, audio thread reads) ─────────────
    void setBypassed(bool b)
    {
        bypassed_.store(b, std::memory_order_relaxed);
        onBypassChanged(b);
    }
    bool isBypassed()  const { return bypassed_.load(std::memory_order_relaxed); }

    const std::string& getPluginId() const { return pluginId_; }

    // ── [PDCNotify] Latency-change notification ────────────────────────────
    // HIDES juce::AudioProcessor::setLatencySamples, which is non-virtual. Every
    // stock effect publishes latency with an unqualified setLatencySamples(...)
    // call from its own member functions, so name lookup lands here first and no
    // subclass needed editing. Same value, same JUCE publish; the only addition is
    // that an ACTUAL change raises the owning graph's LatencyChangeSignal, so the
    // chain's PDC is recomputed even when the change did not come through an
    // AudioGraph owner path (see LatencyChangeSignal.h).
    //
    // Threads: called from non-realtime paths only (prepare/release, state
    // restore, onParameterValueChanged, onBypassChanged, band edits) - on the
    // RPC thread or MixEngine's applier thread. The addition is a shared_ptr
    // atomic load plus raise() (atomics only): no lock the audio thread takes, no
    // allocation, no logging.
    void setLatencySamples(int newLatency)
    {
        const int before = juce::AudioProcessor::getLatencySamples();
        juce::AudioProcessor::setLatencySamples(newLatency);
        if (juce::AudioProcessor::getLatencySamples() == before)
            return;

        latencyChangeNotifyCount_.fetch_add(1, std::memory_order_relaxed);
        if (auto signal = latencyChangeSignal_.load(std::memory_order_acquire))
            signal->raise();
    }

    // Owner side. AudioGraph attaches its signal while it computes PDC (so every
    // node it accounts for is subscribed) and detaches on destroy(). Idempotent.
    void attachLatencyChangeSignal(
        const std::shared_ptr<xleth::audio::LatencyChangeSignal>& signal)
    {
        if (latencyChangeSignal_.load(std::memory_order_acquire) != signal)
            latencyChangeSignal_.store(signal, std::memory_order_release);
    }

    void detachLatencyChangeSignal()
    {
        latencyChangeSignal_.store(nullptr, std::memory_order_release);
    }

    // Diagnostics/tests: number of published latency CHANGES since construction.
    std::uint64_t getLatencyChangeNotifyCount() const noexcept
    {
        return latencyChangeNotifyCount_.load(std::memory_order_relaxed);
    }

    // ── External sidechain capability (Prompt 5A) ───────────────────────────
    // Internal truth used by the engine to decide which stock effects may have a
    // sidechain key bus enabled when a route targets them. Only the stock
    // compressor overrides this; every other stock effect stays false, so they
    // never receive a second input bus (no behavior change).
    virtual bool supportsExternalSidechain() const { return false; }

    // ── Source transform capability (Pitch Shifter Clip mode) ───────────────
    // Runtime-discovered, NEVER persisted — mirrors supportsExternalSidechain().
    // An effect that wants the audio feeding its TRACK re-rendered offline
    // (rather than processing it in processEffect) describes that render here.
    // MixEngine walks every chain on the message thread, asks each node, and
    // publishes a per-track table (see SourceTransformTable.h).
    //
    // provideSourceTransform: fill `out` from current parameter state and
    // return true ONLY when the transform is active. A false return means "no
    // transform", whatever was written into `out`. MESSAGE THREAD.
    virtual bool provideSourceTransform(xleth::SourceTransform& /*out*/) const { return false; }

    // Monotonic counter that advances whenever anything provideSourceTransform
    // reads may have changed. The engine re-queries a node only when this moves
    // (or the node set/order/bypass changed), so an effect that overrides
    // provideSourceTransform MUST override this too. Readable from any thread.
    virtual std::uint64_t sourceTransformEpoch() const { return 0; }

    // The dry/wet blend a source-transform provider asks for over the NEXT
    // `numSamples` samples, as the smoothed value at the block start and the
    // value the smoother will reach at its end (it moves linearly in between
    // for a Linear smoother). Returns false for an effect that is not a
    // source-transform provider.
    //
    // AUDIO THREAD, read-only, allocation- and lock-free. Called by MixEngine's
    // clip loop, which runs BEFORE the chain processes this block, so it sees
    // the target the previous block pushed: at most one block of lag, and the
    // smoother itself is never advanced here.
    virtual bool sourceTransformMixRamp(int /*numSamples*/, float& /*start*/, float& /*end*/) const noexcept
    {
        return false;
    }

    // True iff this effect declared the optional second input bus at construction.
    bool hasSidechainInputBus() const { return getBusCount(true) > 1; }

    // True iff the optional sidechain input bus is currently enabled (has > 0
    // channels). Audio thread may read this; it is only mutated on the main
    // thread under the chains lock via setSidechainInputEnabled().
    bool isSidechainInputEnabled() const
    {
        const auto* bus = getBusCount(true) > 1 ? getBus(true, 1) : nullptr;
        return bus != nullptr && bus->isEnabled() && bus->getNumberOfChannels() > 0;
    }

    // Main-thread only: enable/disable the optional sidechain input bus. Returns
    // true iff the layout actually changed (so the caller can re-prepare the
    // graph exactly once). No-op (returns false) for effects without the bus.
    // The graph MUST be re-prepared after a true return — the new channel layout
    // is not live until prepareToPlay runs again.
    bool setSidechainInputEnabled(bool enabled)
    {
        if (getBusCount(true) < 2) return false;
        auto* bus = getBus(true, 1);
        if (bus == nullptr) return false;
        const bool cur = bus->isEnabled() && bus->getNumberOfChannels() > 0;
        if (cur == enabled) return false;

        auto layout = getBusesLayout();
        if (layout.inputBuses.size() < 2) return false;
        layout.inputBuses.getReference(1) = enabled
            ? juce::AudioChannelSet::stereo()
            : juce::AudioChannelSet::disabled();
        if (!setBusesLayout(layout)) return false;
        return true;
    }

    struct RealtimeTimingContext
    {
        bool enabled = false;
        int trackId = 0;
        void* userData = nullptr;
        void (*recordPlugin)(void*, const char*, int, int, std::uint64_t) = nullptr;
        void (*recordSection)(void*, const char*, const char*, int, int, std::uint64_t) = nullptr;
        void (*recordEvent)(void*, const char*, const char*, int, int) = nullptr;
    };

    void setHostNodeId(int nodeId) noexcept
    {
        hostNodeId_.store(nodeId, std::memory_order_relaxed);
    }

    int getHostNodeId() const noexcept
    {
        return hostNodeId_.load(std::memory_order_relaxed);
    }

    static void setRealtimeTimingContext(const RealtimeTimingContext& context) noexcept
    {
        sRealtimeTimingContext_ = context;
    }

    static RealtimeTimingContext getRealtimeTimingContext() noexcept
    {
        return sRealtimeTimingContext_;
    }

    // ── Global BPM (written by MixEngine once per block, read by any effect) ──
    static void setGlobalBPM(double bpm) { sBPM_.store(bpm, std::memory_order_relaxed); }

    // ── Global transport position (written by MixEngine once per block, read by
    //    any effect) ──────────────────────────────────────────────────────────
    // Absolute render position in samples at the START of the current block, the
    // same value the FX-graph LFO evaluates from (MixEngine::processBlock's
    // `bufStart`). Lets an in-effect free-running LFO derive its phase without any
    // per-effect plumbing — it is a single value shared by every effect this
    // block, exactly like the BPM above. Only meaningful during playback (chains
    // are not processed while stopped).
    static void setGlobalTransportPositionSamples(int64_t pos)
    {
        sTransportPos_.store(pos, std::memory_order_relaxed);
    }

    // ── Per-track modulation gate (audio thread, set before this effect's
    //    processBlock by MixEngine's per-track loop) ────────────────────────────
    // Default no-op. Effects with a note/clip-triggered modulator (the Xleth
    // Filter's per-slot Envelope) override this to receive the gate window that
    // governs the current block for their track. Passed as plain scalars so the
    // base and the effect-chain plumbing carry no dependency on xleth::envmod:
    //   valid            — a gate governs this block (else the envelope is at rest)
    //   gateStartSample  — absolute sample the governing gate opened
    //   gateEndSample    — absolute sample it closes (>= a held note's query point
    //                      while still open; the effect re-derives the ResolvedGate)
    // Same audio thread, same block as processEffect (delivery happens immediately
    // before the chain's processBlock), so no atomics are required by the override.
    virtual void applyModulationGate(bool /*valid*/, int64_t /*gateStartSample*/,
                                     int64_t /*gateEndSample*/) {}

    // ── Per-block MidiBuffer (set by AudioGraph before graph_->processBlock) ──
    // Audio-thread only.  Bypasses APG MIDI routing (no MIDI connections exist
    // in the graph); effects read onset events from this pointer instead.
    static void setCurrentMidiBuffer(juce::MidiBuffer* buf) { sCurrentMidi_ = buf; }

    // ── Every track's MidiBuffer this block (set by MixEngine) ──────────────
    // The per-track onset buffers above are filled for ALL tracks before any chain
    // runs, so an effect can read another track's notes for the same block (the
    // Szkrezh "Keys" source). MixEngine publishes the table right after filling the
    // buffers and clears it when the block ends; outside that window
    // findTrackMidi() returns nullptr. Audio thread only, never stored.
    struct TrackMidiRef
    {
        int                     trackId = 0;
        const juce::MidiBuffer* midi    = nullptr;
    };

    static void setTrackMidiDirectory(const TrackMidiRef* refs, int count) noexcept
    {
        sTrackMidiRefs_  = refs;
        sTrackMidiCount_ = refs != nullptr ? count : 0;
    }

    static const juce::MidiBuffer* findTrackMidi(int trackId) noexcept
    {
        for (int i = 0; i < sTrackMidiCount_; ++i)
            if (sTrackMidiRefs_[i].trackId == trackId)
                return sTrackMidiRefs_[i].midi;
        return nullptr;
    }

    // ── Tail hold (audio thread) ────────────────────────────────────────────
    // MixEngine stops running a track's chain once its content has ended and the
    // chain output has stayed under -60 dB for 50 ms. An effect whose output can be
    // silent for longer than that while it still holds material it WILL play (a
    // granular echo whose next grain has not reached the audio yet) raises this
    // during processEffect; MixEngine clears it before the chain runs and reads it
    // after, and a raised flag counts that block as not silent. The drain's 30 s
    // hard cap still applies.
    static void raiseTailHold() noexcept { sTailHold_ = true; }
    static bool takeTailHold() noexcept
    {
        const bool held = sTailHold_;
        sTailHold_ = false;
        return held;
    }

    // ── Smoothing registration ───────────────────────────────────────────────
    // Call from the subclass constructor (after the base constructor has run).
    // Pointers are resolved and smoothers initialised in prepareToPlay().
    void registerSmoothedParam(const std::string& paramId, SmoothType type, float rampMs)
    {
        SmoothedEntry e;
        e.type   = type;
        e.rampMs = rampMs;
        smoothedParams_.emplace(paramId, std::move(e));
    }

    // ── Metering (audio thread writes, main thread reads) ────────────────────
    static constexpr int kNumMeterSlots = 8;

    // Audio thread: write an output level to a slot (0–7).
    void writeMeterValue(int slot, float value)
    {
        if (slot >= 0 && slot < kNumMeterSlots)
            meterSlots_[slot].store(value, std::memory_order_relaxed);
    }

    // Main thread: read a meter slot.
    float readMeterValue(int slot) const
    {
        if (slot >= 0 && slot < kNumMeterSlots)
            return meterSlots_[slot].load(std::memory_order_relaxed);
        return 0.0f;
    }

    // ── Parameter helpers (main-thread only) ────────────────────────────────

    // Returns JSON array: [{id, name, min, max, default, value, unit}, ...]
    std::string getParametersAsJSON() const
    {
        nlohmann::json arr = nlohmann::json::array();
        for (auto* param : getParameters())
        {
            auto* rp = dynamic_cast<juce::RangedAudioParameter*>(param);
            if (!rp) continue;
            const auto& range = rp->getNormalisableRange();
            nlohmann::json p;
            p["id"]      = rp->paramID.toStdString();
            p["name"]    = rp->getName(256).toStdString();
            p["min"]     = range.start;
            p["max"]     = range.end;
            p["default"] = rp->convertFrom0to1(rp->getDefaultValue());
            p["value"]   = rp->convertFrom0to1(rp->getValue());
            p["unit"]    = rp->getLabel().toStdString();
            arr.push_back(std::move(p));
        }
        return arr.dump();
    }

    // ── Automation binding (main thread resolves, audio thread writes) ──────
    //
    // Resolves a stable APVTS paramID to the two things an automation plan needs
    // to drive it from the audio callback:
    //
    //   raw    the std::atomic<float> this effect's own DSP reads. It is the SAME
    //          pointer initSmoothers() caches and updateSmootherTargets() reads
    //          once per block, so storing into it from the audio thread is both
    //          realtime-safe (a relaxed atomic store — no allocation, no lock, no
    //          message-thread notification) AND automatically ramped for every
    //          parameter the effect registered with registerSmoothedParam().
    //          That is where automation's "no zipper noise" comes from: the
    //          effect's existing per-parameter smoother, not a second ramp
    //          bolted on top of it.
    //
    //   param  kept only for its normalisable range. convertFrom0to1() is pure
    //          arithmetic on that range, so calling it per block is fine.
    //
    // Deliberately NOT setValueNotifyingHost(): that path notifies listeners and
    // calls onParameterValueChanged(), neither of which is realtime-safe. The
    // one consequence is that a LATENCY-AFFECTING parameter (compressor
    // lookahead, limiter style, EQ band type/enable — the only things any
    // onParameterValueChanged override reacts to) automates its VALUE but does
    // not re-run PDC. Automating those is pathological anyway, and the
    // alternative — a graph rebuild from the audio callback — is not an option.
    //
    // Returns false when paramId is unknown. MAIN THREAD ONLY.
    bool resolveAutomationParameter(const std::string& paramId,
                                    std::atomic<float>*& rawOut,
                                    juce::RangedAudioParameter*& paramOut)
    {
        rawOut   = nullptr;
        paramOut = nullptr;
        auto* param = apvts_.getParameter(juce::String(paramId));
        if (param == nullptr) return false;
        auto* rp = dynamic_cast<juce::RangedAudioParameter*>(param);
        if (rp == nullptr) return false;
        auto* raw = apvts_.getRawParameterValue(juce::String(paramId));
        if (raw == nullptr) return false;
        rawOut   = raw;
        paramOut = rp;
        return true;
    }

    float getParameterValue(const std::string& paramId) const
    {
        auto* param = apvts_.getParameter(juce::String(paramId));
        if (!param) return 0.0f;
        auto* rp = dynamic_cast<juce::RangedAudioParameter*>(param);
        return rp ? rp->convertFrom0to1(rp->getValue()) : 0.0f;
    }

    // Set a parameter by ID (denormalised value).  Returns false if not found.
    bool setParameterValue(const std::string& paramId, float value)
    {
        auto* param = apvts_.getParameter(juce::String(paramId));
        if (!param) return false;
        auto* rp = dynamic_cast<juce::RangedAudioParameter*>(param);
        if (!rp) return false;
        param->setValueNotifyingHost(rp->convertTo0to1(value));
        onParameterValueChanged(paramId, value);
        return true;
    }

    // Returns JSON array of kNumMeterSlots floats: [slot0, slot1, ..., slot7]
    std::string getMeterAsJSON() const
    {
        nlohmann::json arr = nlohmann::json::array();
        for (int i = 0; i < kNumMeterSlots; ++i)
            arr.push_back(meterSlots_[i].load(std::memory_order_relaxed));
        return arr.dump();
    }

    // ── Visualization (dynamics, optional, opt-in per instance) ─────────────
    // Default behavior: no-op. Effects with a meaningful visualization payload
    // (Compressor today; later Limiter / Transient / Overdone) override these.
    //
    // Enable/disable allocates / tears down the per-instance ring on the main
    // thread; the audio thread checks an atomic pointer per block (zero cost
    // when disabled). Called from the bridge/UI when the editor opens/closes.
    virtual void setVisualizationEnabled(bool /*enabled*/) {}

    // Visualization type tag (see engine/src/audio/viz/DynamicsVizFrame.h).
    // Default: kVizTypeUnknown (= 0). Compressor returns kVizTypeCompressor.
    virtual std::uint32_t getVisualizationType() const { return 0u; }

    // Schema version of the bucket layout this effect emits. Default 0 means
    // "no visualization"; concrete effects return kDynamicsVizSchemaVersion.
    virtual std::uint32_t getVisualizationSchemaVersion() const { return 0u; }

    // Main-thread drain. Copies up to `maxBytes` of complete visualization
    // buckets to `out`. Returns the number of bytes written. Default: 0.
    virtual std::size_t drainVizFrames(std::uint8_t* /*out*/, std::size_t /*maxBytes*/)
    {
        return 0;
    }

    // ── AudioProcessor overrides ─────────────────────────────────────────────

    void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override
    {
        bypassRampPerSample_ = 1.0f / static_cast<float>(sampleRate * 0.005);
        dryBuffer_.setSize(2, maximumExpectedSamplesPerBlock, false, true, true);
        initSmoothers(sampleRate);
        prepareEffect(sampleRate, maximumExpectedSamplesPerBlock);
    }

    void releaseResources() override
    {
        dryBuffer_.setSize(0, 0);
        releaseEffect();
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*apgMidi*/) override
    {
        struct TimingScope
        {
            RealtimeTimingContext context;
            const char* pluginId = "";
            int nodeId = -1;
            std::chrono::steady_clock::time_point start;

            TimingScope(RealtimeTimingContext c, const char* id, int node)
                : context(c), pluginId(id), nodeId(node)
            {
                if (context.enabled && context.recordPlugin != nullptr)
                    start = std::chrono::steady_clock::now();
            }

            ~TimingScope()
            {
                if (!context.enabled || context.recordPlugin == nullptr)
                    return;

                const auto end = std::chrono::steady_clock::now();
                const auto elapsed =
                    std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count();
                context.recordPlugin(context.userData,
                                     pluginId,
                                     context.trackId,
                                     nodeId,
                                     static_cast<std::uint64_t>(
                                         std::max<std::int64_t>(0, elapsed)));
            }
        };

        TimingScope timingScope(sRealtimeTimingContext_,
                                pluginId_.c_str(),
                                hostNodeId_.load(std::memory_order_relaxed));

        juce::ScopedNoDenormals noDenormals;
        const int  numSamples = buffer.getNumSamples();
        const int  numCh      = buffer.getNumChannels();
        const bool wantBypass = bypassed_.load(std::memory_order_relaxed);

        // Resolve the MidiBuffer set by AudioGraph (bypasses APG MIDI routing).
        juce::MidiBuffer emptyFallback;
        juce::MidiBuffer& midi = sCurrentMidi_ ? *sCurrentMidi_ : emptyFallback;

        // Pull latest APVTS values into smoothers once per block (not per sample)
        updateSmootherTargets();

        const bool useAlignedBypassDry = usesLatencyAlignedBypassDry();
        const int dryChannels = std::min(numCh, dryBuffer_.getNumChannels());

        // Fast path: fully wet, not transitioning → just process
        if (!wantBypass && bypassMix_ <= 0.0f)
        {
            processEffect(buffer, midi);
            return;
        }

        // Fast path: fully dry, not transitioning → pass through but keep
        // smoothers in sync so ramps are correct when bypass is lifted
        if (wantBypass && bypassMix_ >= 1.0f)
        {
            if (useAlignedBypassDry)
            {
                for (int ch = 0; ch < dryChannels; ++ch)
                    dryBuffer_.copyFrom(ch, 0, buffer, ch, 0, numSamples);

                processEffect(buffer, midi);

                (void) copyLatencyAlignedBypassDry(dryBuffer_, numSamples);

                for (int ch = 0; ch < dryChannels; ++ch)
                    buffer.copyFrom(ch, 0, dryBuffer_, ch, 0, numSamples);
                return;
            }

            advanceSmoothers(numSamples);
            return;
        }

        // Crossfade path: save dry, process wet, blend per sample
        for (int ch = 0; ch < dryChannels; ++ch)
            dryBuffer_.copyFrom(ch, 0, buffer, ch, 0, numSamples);

        processEffect(buffer, midi);

        if (useAlignedBypassDry)
            (void) copyLatencyAlignedBypassDry(dryBuffer_, numSamples);

        const float target = wantBypass ? 1.0f : 0.0f;
        for (int s = 0; s < numSamples; ++s)
        {
            if (bypassMix_ < target)
                bypassMix_ = std::min(bypassMix_ + bypassRampPerSample_, target);
            else if (bypassMix_ > target)
                bypassMix_ = std::max(bypassMix_ - bypassRampPerSample_, target);

            for (int ch = 0; ch < dryChannels; ++ch)
            {
                const float wet = buffer.getSample(ch, s);
                const float dry = dryBuffer_.getSample(ch, s);
                buffer.setSample(ch, s, dry * bypassMix_ + wet * (1.0f - bypassMix_));
            }
        }
    }

    // ── Subclass interface ────────────────────────────────────────────────────
    virtual void processEffect(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) = 0;
    virtual void prepareEffect(double sampleRate, int maxBlockSize)
        { juce::ignoreUnused(sampleRate, maxBlockSize); }
    virtual void releaseEffect() {}
    virtual void resetEffect()   {}
    virtual bool usesLatencyAlignedBypassDry() const { return false; }
    virtual bool copyLatencyAlignedBypassDry(juce::AudioBuffer<float>& dest, int numSamples)
    {
        juce::ignoreUnused(dest, numSamples);
        return false;
    }
    virtual void onBypassChanged(bool /*bypassed*/) {}
    virtual void onParameterValueChanged(const std::string& /*paramId*/, float /*value*/) {}

    static bool isRealtimeTimingEnabled() noexcept
    {
        return sRealtimeTimingContext_.enabled;
    }

    static std::uint64_t realtimeNowNs() noexcept
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
    }

    void recordRealtimeSection(const char* sectionId, std::uint64_t elapsedNs) const noexcept
    {
        const auto context = sRealtimeTimingContext_;
        if (context.enabled && context.recordSection != nullptr)
        {
            context.recordSection(context.userData,
                                  pluginId_.c_str(),
                                  sectionId,
                                  context.trackId,
                                  hostNodeId_.load(std::memory_order_relaxed),
                                  elapsedNs);
        }
    }

    void recordRealtimeEvent(const char* eventId) const noexcept
    {
        const auto context = sRealtimeTimingContext_;
        if (context.enabled && context.recordEvent != nullptr)
        {
            context.recordEvent(context.userData,
                                pluginId_.c_str(),
                                eventId,
                                context.trackId,
                                hostNodeId_.load(std::memory_order_relaxed));
        }
    }

    // ── Smoothed value accessors (audio thread only) ──────────────────────────

    // Advance the named smoother by one sample and return its value.
    // Call once per sample inside processEffect's inner loop.
    // Returns 1.0 if paramId was never registered (safe no-op default).
    float getNextSmoothedValue(const std::string& paramId)
    {
        auto it = smoothedParams_.find(paramId);
        if (it == smoothedParams_.end()) return 1.0f;
        return it->second.advance();
    }

    // Read the current smoothed value without advancing (block-level snapshot).
    float getSmoothedValue(const std::string& paramId) const
    {
        auto it = smoothedParams_.find(paramId);
        if (it == smoothedParams_.end()) return 1.0f;
        return it->second.current();
    }

    // ── Handle-based smoother access (audio thread only, RT-safe) ────────────
    // resolveSmoothed() below does the std::string construction + unordered_map
    // hash/find ONCE. Call it from prepareEffect() (which runs after the base
    // class has resolved every registered param's atomic pointer in
    // prepareToPlay — see initSmoothers()) and keep the returned handle as a
    // member. handle.next()/.current() then do zero hashing and zero string
    // construction per sample — a raw pointer dereference into map-stable
    // storage (registerSmoothedParam() only runs from the subclass
    // constructor, before any handle is ever resolved, so no further
    // insertions can invalidate the pointer). The string API above keeps
    // working unchanged for cold/rarely-called paths.
    class SmoothedHandle
    {
    public:
        SmoothedHandle() = default;

        // Advance by one sample, return its value. Mirrors
        // getNextSmoothedValue(); same 1.0f fallback for an unresolved handle.
        float next();

        // Read without advancing. Mirrors getSmoothedValue().
        float current() const;

        // Non-mutating projection of the value numSamples samples from now —
        // does NOT advance the real smoother. Used to hoist per-sample
        // transcendental coefficient math (exp/pow) to block rate: read the
        // block-start value via current(), the projected block-end value via
        // peekAfter(numSamplesInBlock), derive the (expensive) coefficient at
        // each endpoint, then linearly interpolate the *coefficient* per
        // sample — no per-sample transcendental call, no discontinuity at the
        // next block's start (whose block-start value is exactly this call's
        // result once skip() below is applied).
        float peekAfter(int numSamples) const;

        // Advance by numSamples in one call, discarding intermediate values.
        // For a param whose per-sample value is never consumed directly
        // (only a derived coefficient computed via peekAfter() is), this
        // keeps the smoother's ramp position correct without paying for
        // numSamples individual advances.
        void skip(int numSamples);

        bool isValid() const { return entry_ != nullptr; }

    private:
        friend class XlethEffectBase;
        explicit SmoothedHandle(SmoothedEntry* e) noexcept : entry_(e) {}
        SmoothedEntry* entry_ = nullptr;
    };

    // Resolve a registered param id to a handle. Call once (e.g. from
    // prepareEffect()), not per sample — this is the only place the string
    // hash/lookup still happens on the handle-based path.
    SmoothedHandle resolveSmoothed(const std::string& paramId)
    {
        auto it = smoothedParams_.find(paramId);
        return SmoothedHandle(it == smoothedParams_.end() ? nullptr : &it->second);
    }

    // ── Boilerplate AudioProcessor overrides (headless — no GUI) ─────────────
    const juce::String getName() const override { return juce::String(pluginId_); }

    double getTailLengthSeconds() const override { return 0.0; }
    bool   acceptsMidi()  const override { return false; }
    bool   producesMidi() const override { return false; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }

    int  getNumPrograms()    override { return 1; }
    int  getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    // ── Serialization (APVTS XML round-trip) ─────────────────────────────────
    void getStateInformation(juce::MemoryBlock& dest) override
    {
        auto xml = apvts_.copyState().createXml();
        if (xml) copyXmlToBinary(*xml, dest);
    }

    void setStateInformation(const void* data, int sizeInBytes) override
    {
        auto xml = getXmlFromBinary(data, sizeInBytes);
        if (xml && xml->hasTagName(apvts_.state.getType()))
            apvts_.replaceState(stateFromXml(*xml));
    }

    // Saved state is project or preset data. NaN passes every clamp and ends up as
    // a table index, so such a value is dropped and the parameter keeps its own.
    static juce::ValueTree stateFromXml(const juce::XmlElement& xml)
    {
        auto tree = juce::ValueTree::fromXml(xml);
        for (int i = tree.getNumChildren(); --i >= 0;)
        {
            const auto child = tree.getChild(i);
            if (child.hasType("PARAM") && !std::isfinite(static_cast<float>(child.getProperty("value"))))
                tree.removeChild(i, nullptr);
        }
        return tree;
    }

    void reset() override
    {
        resetBypassRamp();
        resetEffect();
    }

    // The audio-thread reset. Live playback calls this in the SAME block that
    // clears the PDC compensation delay lines (seek, loop wrap, play after an
    // audition), so the effect's pipeline restarts in step with the delay that
    // compensates it on every other track. Deferred to the worker instead, the
    // reset lands blocks late: the effect plays pre-jump audio out of its
    // pipeline, then throws away the post-jump audio it absorbed meanwhile.
    //
    // Must be realtime safe: no allocation, no lock, bounded time. Return false
    // to decline (nothing reset); the chain's worker then resets this effect
    // off the audio thread, late. Default: reset(). Every stock effect's reset
    // is a state clear, and test_effect_audio_thread_reset holds each one to it.
    virtual bool resetOnAudioThread() noexcept
    {
        reset();
        return true;
    }

    // Set by AudioGraph when resetOnAudioThread() declined; the worker's
    // deferred pass takes it and resets this effect.
    void markDeferredReset() noexcept { deferredReset_.store(true, std::memory_order_release); }
    bool takeDeferredReset() noexcept { return deferredReset_.exchange(false, std::memory_order_acq_rel); }

    // The expensive half of a two-phase reset. Live playback resets a chain
    // under EffectChainManager's realtime claim, and the chain renders silence
    // for as long as that takes; this runs first, OFF the audio thread and
    // WITHOUT the claim, so processBlock may be running concurrently. Build
    // here whatever reset() would otherwise build inline, touching nothing
    // processBlock touches, and leave reset() a cheap swap. Default: nothing.
    virtual void primeDeferredReset() {}

protected:
    // Exposed so subclass can attach listeners or access params directly.
    juce::AudioProcessorValueTreeState apvts_;

    static double getGlobalBPM() { return sBPM_.load(std::memory_order_relaxed); }

    static int64_t getGlobalTransportPositionSamples()
    {
        return sTransportPos_.load(std::memory_order_relaxed);
    }

    // What reset() does besides resetEffect(): snap the bypass crossfade to
    // the current bypass state. For a resetOnAudioThread() override.
    void resetBypassRamp() noexcept
    {
        bypassMix_ = bypassed_.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    }

private:
    std::atomic<bool> deferredReset_ { false };

    // [PDCNotify] Owner's signal (null until an AudioGraph accounts for this
    // node). Shared so a raise() after the graph is gone is still safe.
    std::atomic<std::shared_ptr<xleth::audio::LatencyChangeSignal>> latencyChangeSignal_;
    std::atomic<std::uint64_t> latencyChangeNotifyCount_ { 0 };

    // ── Bus construction ──────────────────────────────────────────────────────
    // All Xleth effects are stereo-in / stereo-out. When `withSidechainInput` is
    // set, a SECOND stereo input bus ("Sidechain") is declared but left DISABLED
    // by default, so the realtime layout is identical to a plain stereo effect
    // until the engine enables it on demand (Prompt 5A).
    static BusesProperties makeBusesProperties(bool withSidechainInput)
    {
        auto props = BusesProperties()
            .withInput ("Input",  juce::AudioChannelSet::stereo(), true)
            .withOutput("Output", juce::AudioChannelSet::stereo(), true);
        if (withSidechainInput)
            props = props.withInput("Sidechain", juce::AudioChannelSet::stereo(), false);
        return props;
    }

    // ── Per-parameter smoother state ──────────────────────────────────────────
    struct SmoothedEntry
    {
        SmoothType          type    = SmoothType::Linear;
        float               rampMs  = 20.0f;
        std::atomic<float>* paramPtr = nullptr; // set in prepareToPlay

        // One of these is active depending on type (both stored — small cost)
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>          linear;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative>  multi;

        // OnePole state (1-pole IIR: y = α·x + (1-α)·y)
        float onePoleState  = 0.0f;
        float onePoleAlpha  = 0.0f;
        float onePoleTarget = 0.0f;

        void prepare(double sampleRate, float initVal)
        {
            switch (type)
            {
                case SmoothType::Linear:
                    linear.reset(sampleRate, static_cast<double>(rampMs) / 1000.0);
                    linear.setCurrentAndTargetValue(initVal);
                    break;

                case SmoothType::Multiplicative:
                {
                    const float safeInit = std::max(initVal, 1e-6f);
                    multi.reset(sampleRate, static_cast<double>(rampMs) / 1000.0);
                    multi.setCurrentAndTargetValue(safeInit);
                    break;
                }

                case SmoothType::OnePole:
                    onePoleAlpha  = 1.0f - std::exp(
                        -1.0f / (static_cast<float>(rampMs) / 1000.0f
                                 * static_cast<float>(sampleRate)));
                    onePoleState  = initVal;
                    onePoleTarget = initVal;
                    break;
            }
        }

        void setTarget(float target)
        {
            switch (type)
            {
                case SmoothType::Linear:
                    linear.setTargetValue(target);
                    break;
                case SmoothType::Multiplicative:
                    multi.setTargetValue(std::max(target, 1e-6f));
                    break;
                case SmoothType::OnePole:
                    onePoleTarget = target;
                    break;
            }
        }

        // Advance by one sample, return current value.
        float advance()
        {
            switch (type)
            {
                case SmoothType::Linear:         return linear.getNextValue();
                case SmoothType::Multiplicative: return multi.getNextValue();
                case SmoothType::OnePole:
                    onePoleState = onePoleAlpha * onePoleTarget
                                 + (1.0f - onePoleAlpha) * onePoleState;
                    return onePoleState;
            }
            return onePoleState; // unreachable
        }

        // Read current value without advancing.
        float current() const
        {
            switch (type)
            {
                case SmoothType::Linear:         return linear.getCurrentValue();
                case SmoothType::Multiplicative: return multi.getCurrentValue();
                case SmoothType::OnePole:        return onePoleState;
            }
            return onePoleState; // unreachable
        }

        // Advance by n samples in one shot (used when fully bypassed).
        void skip(int n)
        {
            if (n <= 0) return;
            switch (type)
            {
                case SmoothType::Linear:         linear.skip(n); break;
                case SmoothType::Multiplicative: multi.skip(n);  break;
                case SmoothType::OnePole:
                    // Closed-form: state approaches target with decay (1-α)^n
                    onePoleState = onePoleTarget
                                 + (onePoleState - onePoleTarget)
                                 * std::pow(1.0f - onePoleAlpha, static_cast<float>(n));
                    break;
            }
        }

        // Non-mutating projection of the value n samples ahead: copies the
        // (small, value-type) smoother state and skips the copy, leaving the
        // real smoother untouched. See SmoothedHandle::peekAfter().
        float peekAfter(int n) const
        {
            if (n <= 0) return current();
            switch (type)
            {
                case SmoothType::Linear:
                {
                    auto copy = linear;
                    copy.skip(n);
                    return copy.getCurrentValue();
                }
                case SmoothType::Multiplicative:
                {
                    auto copy = multi;
                    copy.skip(n);
                    return copy.getCurrentValue();
                }
                case SmoothType::OnePole:
                    return onePoleTarget
                         + (onePoleState - onePoleTarget)
                         * std::pow(1.0f - onePoleAlpha, static_cast<float>(n));
            }
            return current(); // unreachable
        }
    };

    // ── Smoother lifecycle helpers ────────────────────────────────────────────

    void initSmoothers(double sampleRate)
    {
        for (auto& [id, entry] : smoothedParams_)
        {
            entry.paramPtr  = apvts_.getRawParameterValue(id);
            const float init = entry.paramPtr
                             ? entry.paramPtr->load(std::memory_order_relaxed)
                             : 1.0f;
            entry.prepare(sampleRate, init);
        }
    }

    // Update smoother targets from APVTS atomics — called once per block.
    void updateSmootherTargets()
    {
        for (auto& [id, entry] : smoothedParams_)
            if (entry.paramPtr)
                entry.setTarget(entry.paramPtr->load(std::memory_order_relaxed));
    }

    // Advance all smoothers by numSamples without producing output (fully bypassed).
    void advanceSmoothers(int numSamples)
    {
        for (auto& [id, entry] : smoothedParams_)
            entry.skip(numSamples);
    }

    // ── Global BPM (static, shared across all effect instances) ────────────
    static inline std::atomic<double> sBPM_{140.0};

    // ── Global transport position in samples (static, shared) ──────────────
    static inline std::atomic<int64_t> sTransportPos_{0};

    // ── Per-block MidiBuffer pointer (audio-thread only, single-threaded) ──
    static inline juce::MidiBuffer* sCurrentMidi_ = nullptr;
    static inline thread_local RealtimeTimingContext sRealtimeTimingContext_ {};

    // ── Per-block track MIDI table and tail-hold flag (audio thread) ──────────
    static inline thread_local const TrackMidiRef* sTrackMidiRefs_  = nullptr;
    static inline thread_local int                 sTrackMidiCount_ = 0;
    static inline thread_local bool                sTailHold_       = false;

    // ── Data members ─────────────────────────────────────────────────────────
    std::string       pluginId_;
    std::atomic<bool> bypassed_{false};
    std::atomic<int>  hostNodeId_{-1};
    float             bypassMix_           = 0.0f; // 0 = fully wet, 1 = fully dry
    float             bypassRampPerSample_ = 0.0f;
    juce::AudioBuffer<float> dryBuffer_;

    std::unordered_map<std::string, SmoothedEntry> smoothedParams_;

    // Zero-initialised via aggregate init (std::atomic is not copyable, but
    // array aggregate init with {} is fine in C++17/20).
    std::atomic<float> meterSlots_[kNumMeterSlots] {};
};

// ─── SmoothedHandle out-of-line definitions ─────────────────────────────────
// Placed after XlethEffectBase's closing brace: SmoothedHandle is declared
// (public) at a point where SmoothedEntry is only forward-declared, so these
// bodies — which dereference entry_ — must wait until SmoothedEntry's full
// definition above is in scope, which it is by here.
inline float XlethEffectBase::SmoothedHandle::next()
{
    return entry_ ? entry_->advance() : 1.0f;
}

inline float XlethEffectBase::SmoothedHandle::current() const
{
    return entry_ ? entry_->current() : 1.0f;
}

inline float XlethEffectBase::SmoothedHandle::peekAfter(int numSamples) const
{
    return entry_ ? entry_->peekAfter(numSamples) : 1.0f;
}

inline void XlethEffectBase::SmoothedHandle::skip(int numSamples)
{
    if (entry_) entry_->skip(numSamples);
}
