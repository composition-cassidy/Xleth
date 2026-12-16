#pragma once

#include "audio/FlangusDsp.h"
#include "audio/XlethEffectBase.h"
#include "audio/viz/DynamicsVizCollector.h"
#include "audio/viz/DynamicsVizFrame.h"

#include <algorithm>
#include <cmath>
#include <memory>

// ─── UniFlangeEffect ──────────────────────────────────────────────────────────
// Stacked flanger running the Flangus+ engine (FlangusDsp.h): per channel, one
// delay line read by `order` modulated taps per side, a parabolic LFO on a
// 32-bit phase counter, the SPREAD per-voice table, CROSS between the sides,
// and the measured automatic wet turn-down. The model was fitted to black-box
// recordings; see the Flangus+ README for what is measured and what is guessed.
//
// Parameters (APVTS-backed, percent units so existing projects and presets
// keep loading; each maps onto the engine's own slider range):
//   order   1-8      voices per side
//   depth   0-100 %  sweep width, 0.45 .. 50 ms
//   speed   0-100 %  sweep slope (peak pitch bend), 0.03 .. 4 %
//   delay   0-100 %  base delay, 0 .. 100 ms
//   spread  0-100 %  fans each voice's delay, rate and start phase
//   cross   -100..100 %  each side adds cross * (j / order) of the other side's tap
//   dry     -100..100 %  (11^x - 1) / 10 law, negative inverts; 100 % = unity
//   wet     -100..100 %  same law
//   mode    {0 = linear tap read (the original), 1 = cubic}
//
// The Flangus+ extras (feedback, wave shape, per-voice level/pan, wet EQ,
// compressor ...) stay at their original-sound defaults: nothing exposes them.
//
// pluginId: "uniflange"
//
// Metering slots: 0 / 1 -- L / R wet peak (the wet signal as heard, after the
// Wet level). The scope's dry/wet traces use the same tap.

class UniFlangeEffect : public XlethEffectBase
{
public:
    UniFlangeEffect() : XlethEffectBase("uniflange", createLayout())
    {
        // Glide base-delay and width changes so automation does not click.
        dsp_.smooth = 20;
    }

    void prepareEffect(double sampleRate, int /*maxBlockSize*/) override
    {
        for (int i = 0; i < kNumParams; ++i)
            raw_[i] = apvts_.getRawParameterValue(kIds[i]);

        // Load the current values first so the engine starts at them rather than gliding in from its defaults.
        pullParams();
        dsp_.setSampleRate(sampleRate);

        vizSampleClock_ = 0;
        vizAccum_.reset();
    }

    void resetEffect() override
    {
        dsp_.reset();
        vizSampleClock_ = 0;
        vizAccum_.reset();
    }

    // Longest tap: base delay up to ~113 ms plus a 50 ms sweep.
    double getTailLengthSeconds() const override { return 0.17; }

    // ── Visualization (dry/wet waveform preview, opt-in per instance) ───────
    void setVisualizationEnabled(bool enabled) override;
    std::uint32_t getVisualizationType() const override
    {
        return xleth::viz::kVizTypeUniFlange;
    }
    std::uint32_t getVisualizationSchemaVersion() const override
    {
        return xleth::viz::kDynamicsVizSchemaVersion;
    }
    std::size_t drainVizFrames(std::uint8_t* out, std::size_t maxBytes) override
    {
        if (!vizCollector_)
            return 0;
        return vizCollector_->drain(out, maxBytes);
    }

    void processEffect(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midi*/) override
    {
        pullParams();
        dsp_.update();

        const int   numSamples = buffer.getNumSamples();
        const bool  stereo     = buffer.getNumChannels() > 1;
        float*      chL        = buffer.getWritePointer(0);
        float*      chR        = stereo ? buffer.getWritePointer(1) : nullptr;
        const float dryG       = FlangusDSP::level(dsp_.dry);
        auto* const vizCol     = vizActive_.load(std::memory_order_acquire);

        float peakL = 0.0f, peakR = 0.0f;

        // Chunked so the input can be kept apart from the output: the dry tap
        // and the wet-as-heard tap both need the original samples. Mono
        // buffers run the right side into a throwaway block.
        constexpr int kChunk = 256;
        float inL[kChunk], inR[kChunk], spareR[kChunk];
        for (int off = 0; off < numSamples; off += kChunk)
        {
            const int m = std::min(kChunk, numSamples - off);
            std::copy(chL + off, chL + off + m, inL);
            std::copy((stereo ? chR : chL) + off, (stereo ? chR : chL) + off + m, inR);
            float* outL = chL + off;
            float* outR = stereo ? chR + off : spareR;
            dsp_.process(inL, inR, outL, outR, m);

            for (int i = 0; i < m; ++i)
            {
                const float wetL = outL[i] - dryG * inL[i];
                const float wetR = outR[i] - dryG * inR[i];
                peakL = std::max(peakL, std::abs(wetL));
                peakR = std::max(peakR, std::abs(wetR));

                if (vizCol)
                {
                    vizAccum_.observe(0.5f * (inL[i] + inR[i]), 0.5f * (wetL + wetR));
                    ++vizSampleClock_;
                    vizAccum_.advance(vizSampleClock_, *vizCol);
                }
            }
        }

        writeMeterValue(0, peakL);
        writeMeterValue(1, stereo ? peakR : peakL);
    }

private:
    static constexpr int kMaxOrder = 8;

    enum { kOrder, kDepth, kSpeed, kDelay, kSpread, kCross, kDry, kWet, kMode, kNumParams };
    static constexpr const char* kIds[kNumParams] =
        { "order", "depth", "speed", "delay", "spread", "cross", "dry", "wet", "mode" };

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        using Apf = juce::AudioParameterFloat;
        using Pid = juce::ParameterID;
        using Nar = juce::NormalisableRange<float>;

        return {
            std::make_unique<Apf>(Pid{"order",  1}, "Order",
                Nar{1.0f,    8.0f,   1.0f, 1.0f}, 4.0f,   ""),
            std::make_unique<Apf>(Pid{"depth",  1}, "Depth",
                Nar{0.0f,    100.0f, 0.0f, 1.0f}, 50.0f,  "%"),
            std::make_unique<Apf>(Pid{"speed",  1}, "Speed",
                Nar{0.0f,    100.0f, 0.0f, 1.0f}, 50.0f,  "%"),
            std::make_unique<Apf>(Pid{"delay",  1}, "Delay",
                Nar{0.0f,    100.0f, 0.0f, 1.0f}, 0.0f,   "%"),
            std::make_unique<Apf>(Pid{"spread", 1}, "Spread",
                Nar{0.0f,    100.0f, 0.0f, 1.0f}, 100.0f, "%"),
            std::make_unique<Apf>(Pid{"cross",  1}, "Cross",
                Nar{-100.0f, 100.0f, 0.0f, 1.0f}, 0.0f,   "%"),
            std::make_unique<Apf>(Pid{"dry",    1}, "Dry",
                Nar{-100.0f, 100.0f, 0.0f, 1.0f}, 0.0f,   "%"),
            std::make_unique<Apf>(Pid{"wet",    1}, "Wet",
                Nar{-100.0f, 100.0f, 0.0f, 1.0f}, 100.0f, "%"),
            // 0 = linear tap read (measured Flangus behaviour), 1 = cubic.
            std::make_unique<Apf>(Pid{"mode",   1}, "Mode",
                Nar{0.0f,    1.0f,   1.0f, 1.0f}, 0.0f,   ""),
        };
    }

    // Percent -> the engine's raw slider ranges (1024 for depth/speed, 128 otherwise).
    void pullParams()
    {
        const auto p = [this](int i) { return raw_[i]->load(std::memory_order_relaxed); };
        dsp_.order  = std::clamp(static_cast<int>(std::lround(p(kOrder))), 1, kMaxOrder);
        dsp_.depth  = p(kDepth)  * 10.24;
        dsp_.speed  = p(kSpeed)  * 10.24;
        dsp_.delay  = p(kDelay)  * 1.28;
        dsp_.spread = p(kSpread) * 1.28;
        dsp_.cross  = p(kCross)  * 1.28;
        dsp_.dry    = p(kDry)    * 1.28;
        dsp_.wet    = p(kWet)    * 1.28;
        dsp_.interp = p(kMode) >= 0.5f ? 1 : 0;
    }

    FlangusDSP dsp_;
    std::atomic<float>* raw_[kNumParams] = {};

    // ── Dry/wet waveform visualization (opt-in, main-thread enable/disable) ──
    std::unique_ptr<xleth::viz::DynamicsVizCollector<xleth::viz::UniFlangeBucket>>
        vizCollector_;
    std::atomic<xleth::viz::DynamicsVizCollector<xleth::viz::UniFlangeBucket>*>
        vizActive_{nullptr};
    xleth::viz::UniFlangeBucketAccumulator vizAccum_;
    std::uint64_t vizSampleClock_ = 0;
};

inline void UniFlangeEffect::setVisualizationEnabled(bool enabled)
{
    if (enabled)
    {
        if (!vizCollector_)
        {
            vizCollector_ = std::make_unique<
                xleth::viz::DynamicsVizCollector<xleth::viz::UniFlangeBucket>>(
                    xleth::viz::kDynamicsVizBucketSize,
                    xleth::viz::kDynamicsVizRingDepth,
                    xleth::viz::kVizTypeUniFlange);
        }
        vizActive_.store(vizCollector_.get(), std::memory_order_release);
    }
    else
    {
        vizActive_.store(nullptr, std::memory_order_release);
    }
}
