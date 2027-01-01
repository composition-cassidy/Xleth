// test_mix.cpp — Phase 1 self-verification for multi-track MixEngine.
// Build: see engine/CMakeLists.txt target "test_mix"
// Run:   test_mix.exe
// Pass:  prints "ALL TESTS PASSED" and exits 0
// Fail:  prints "FAILED: <reason>" and exits 1

#include "audio/MixEngine.h"
#include "render/RenderClock.h"
#include <sstream>
#include "audio/SlotBakeCache.h"
#include "audio/TrackMixer.h"
#include "audio/XlethEQEffect.h"
#include "HardwareTier.h"
#include "model/Timeline.h"
#include "SampleBank.h"
#include "Transport.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <avrt.h>
#endif

// ─── Test harness ────────────────────────────────────────────────────────────

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg)                                                 \
    do {                                                                 \
        if (cond) {                                                      \
            ++g_passed;                                                  \
        } else {                                                         \
            std::cerr << "  FAIL [" << __LINE__ << "] " << msg << "\n";  \
            ++g_failed;                                                  \
        }                                                                \
    } while (0)

#define CHECK_NEAR(a, b, tol, msg) \
    CHECK(std::abs(static_cast<double>(a) - static_cast<double>(b)) < (tol), msg)

// ─── Utility: generate a synthetic WAV file ──────────────────────────────────
// Creates a mono WAV with a sine wave burst at the given frequency.

static juce::File generateWav(const juce::File& dir, const juce::String& name,
                               double sampleRate, int numSamples, float freq, float amplitude)
{
    juce::AudioBuffer<float> buf(1, numSamples);
    float* data = buf.getWritePointer(0);
    for (int i = 0; i < numSamples; ++i)
    {
        const double t = static_cast<double>(i) / sampleRate;
        data[i] = amplitude * static_cast<float>(std::sin(2.0 * juce::MathConstants<double>::pi * freq * t));
    }

    juce::File file = dir.getChildFile(name + ".wav");
    file.deleteFile();

    auto outStream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
    if (outStream == nullptr) return {};

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(outStream.get(), sampleRate, 1, 16, {}, 0));
    if (writer == nullptr) return {};
    outStream.release(); // writer takes ownership

    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset(); // flush + close

    return file;
}

static juce::File generateImpulseWav(const juce::File& dir, const juce::String& name,
                                     double sampleRate, int numSamples,
                                     int impulseIndex, float amplitude)
{
    juce::AudioBuffer<float> buf(1, numSamples);
    buf.clear();

    if (impulseIndex >= 0 && impulseIndex < numSamples)
        buf.setSample(0, impulseIndex, amplitude);

    juce::File file = dir.getChildFile(name + ".wav");
    file.deleteFile();

    auto outStream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
    if (outStream == nullptr) return {};

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(outStream.get(), sampleRate, 1, 16, {}, 0));
    if (writer == nullptr) return {};
    outStream.release();

    writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    writer.reset();

    return file;
}

static juce::File makeTempTestDir(const juce::String& prefix)
{
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile(prefix + "_" + juce::String::toHexString(
                       static_cast<juce::int64>(juce::Time::currentTimeMillis())));
    dir.createDirectory();
    return dir;
}

static int findPeakIndex(const juce::AudioBuffer<float>& buf, int channel)
{
    int peakIndex = 0;
    float peakValue = -1.0f;
    const int numSamples = buf.getNumSamples();
    for (int i = 0; i < numSamples; ++i)
    {
        const float value = std::abs(buf.getSample(channel, i));
        if (value > peakValue)
        {
            peakValue = value;
            peakIndex = i;
        }
    }
    return peakIndex;
}

static float maxAbsInRange(const juce::AudioBuffer<float>& buf, int channel,
                           int startSample, int numSamples)
{
    if (numSamples <= 0 || startSample >= buf.getNumSamples())
        return 0.0f;

    const int clampedStart = std::max(0, startSample);
    const int clampedEnd = std::min(buf.getNumSamples(), clampedStart + numSamples);
    float peak = 0.0f;
    for (int i = clampedStart; i < clampedEnd; ++i)
        peak = std::max(peak, std::abs(buf.getSample(channel, i)));
    return peak;
}

struct PdcTapPeakStats
{
    bool seen = false;
    int64_t peakSample = -1;
    float peak = 0.0f;
    int declaredLatencySamples = 0;
    int compensationDelaySamples = 0;
};

struct PdcTrackTapStats
{
    PdcTapPeakStats pre;
    PdcTapPeakStats post;
};

class PdcTapPeakCollector final : public MixEngine::DiagnosticTapSink
{
public:
    PdcTapPeakCollector(std::initializer_list<int> trackIds,
                        int64_t captureStart,
                        int64_t captureEnd)
        : captureStart_(captureStart), captureEnd_(captureEnd)
    {
        for (int trackId : trackIds)
            stats_.emplace(trackId, PdcTrackTapStats{});
    }

    bool wantsTrack(int trackId) const override
    {
        return stats_.find(trackId) != stats_.end();
    }

    void capture(const MixEngine::DiagnosticTapBlock& block) override
    {
        if (block.buffer == nullptr
            || (block.point != MixEngine::DiagnosticTapPoint::PrePdcTrack
                && block.point != MixEngine::DiagnosticTapPoint::PostPdcTrack))
            return;

        auto it = stats_.find(block.trackId);
        if (it == stats_.end())
            return;

        const int64_t blockStart = block.transportStartSample;
        const int64_t blockEnd = blockStart + block.numSamples;
        const int64_t overlapStart = std::max(blockStart, captureStart_);
        const int64_t overlapEnd = std::min(blockEnd, captureEnd_);
        if (overlapStart >= overlapEnd)
            return;

        auto& stats = block.point == MixEngine::DiagnosticTapPoint::PrePdcTrack
            ? it->second.pre
            : it->second.post;

        stats.seen = true;
        stats.declaredLatencySamples = block.declaredLatencySamples;
        stats.compensationDelaySamples = block.compensationDelaySamples;

        const int localStart = static_cast<int>(overlapStart - blockStart);
        const int localEnd = static_cast<int>(overlapEnd - blockStart);
        for (int sample = localStart; sample < localEnd; ++sample)
        {
            float value = std::abs(block.buffer->getSample(0, sample));
            if (block.buffer->getNumChannels() > 1)
                value = std::max(value, std::abs(block.buffer->getSample(1, sample)));

            if (value > stats.peak)
            {
                stats.peak = value;
                stats.peakSample = blockStart + sample;
            }
        }
    }

    const PdcTrackTapStats* statsFor(int trackId) const
    {
        auto it = stats_.find(trackId);
        return it != stats_.end() ? &it->second : nullptr;
    }

private:
    int64_t captureStart_ = 0;
    int64_t captureEnd_ = 0;
    std::unordered_map<int, PdcTrackTapStats> stats_;
};

static bool allSamplesFinite(const juce::AudioBuffer<float>& buf)
{
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            if (!std::isfinite(buf.getSample(ch, i)))
                return false;
        }
    }
    return true;
}

static double sampleToBeats(int64_t sample, double sampleRate, double bpm)
{
    return (static_cast<double>(sample) * bpm) / (60.0 * sampleRate);
}

static void addTwoTrackImpulseClips(Timeline& timeline, int64_t clipStartSample,
                                    double sampleRate, double bpm,
                                    int& dryTrackId, int& wetTrackId,
                                    int& dryRegionId, int& wetRegionId)
{
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    dryTrackId = timeline.addTrack(dryTrack);
    wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    dryRegionId = timeline.addRegion(dryRegion);
    wetRegionId = timeline.addRegion(wetRegion);

    const double clipBeat = sampleToBeats(clipStartSample, sampleRate, bpm);
    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(clipBeat);
    dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);
}

static juce::AudioBuffer<float> renderTrimmedRange(MixEngine& engine, Transport& transport,
                                                   int64_t startSample, int64_t endSample,
                                                   double sampleRate, double bpm,
                                                   int blockSize = 512)
{
    const auto latencySnapshot = engine.getLatencyCompensationSnapshot();
    const int64_t requestedDuration = endSample - startSample;
    const int64_t totalPrerollSamples =
        static_cast<int64_t>(latencySnapshot.maxAudibleTrackLatencySamples)
        + static_cast<int64_t>(latencySnapshot.masterInsertLatencySamples);
    const int64_t historyPreroll = std::min(startSample, totalPrerollSamples);
    const int64_t renderStart = startSample - historyPreroll;
    const int64_t totalDiscard = historyPreroll + totalPrerollSamples;
    const int64_t renderSamplesNeeded = requestedDuration + totalDiscard;
    const int64_t renderEnd = renderStart + renderSamplesNeeded;

    juce::AudioBuffer<float> output(2, static_cast<int>(requestedDuration));
    output.clear();

    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    transport.seekToSample(renderStart);
    transport.play();

    int64_t currentSample = renderStart;
    int64_t writtenSamples = 0;
    int64_t discardSamples = totalDiscard;

    while (currentSample < renderEnd && writtenSamples < requestedDuration)
    {
        const int thisBlockSize = static_cast<int>(
            std::min<int64_t>(blockSize, renderEnd - currentSample));

        juce::AudioBuffer<float> block(2, thisBlockSize);
        block.clear();
        engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
        engine.processBlock(block, thisBlockSize, transport);

        const int discardThisBlock = static_cast<int>(
            std::min<int64_t>(discardSamples, thisBlockSize));
        discardSamples -= discardThisBlock;

        int keepSamples = thisBlockSize - discardThisBlock;
        if (keepSamples > 0)
        {
            keepSamples = static_cast<int>(std::min<int64_t>(
                keepSamples, requestedDuration - writtenSamples));
            for (int ch = 0; ch < 2; ++ch)
                output.copyFrom(ch, static_cast<int>(writtenSamples),
                                block, ch, discardThisBlock, keepSamples);
            writtenSamples += keepSamples;
        }

        transport.advance(thisBlockSize);
        currentSample += thisBlockSize;
    }

    transport.pause();
    return output;
}

static int64_t getLivePresentationLatencyForDiagnostics(const MixEngine& engine,
                                                        int64_t deviceOutputLatencySamples = 0)
{
    const auto latencySnapshot = engine.getLatencyCompensationSnapshot();
    return std::max<int64_t>(0, latencySnapshot.maxAudibleTrackLatencySamples)
        + std::max<int64_t>(0, latencySnapshot.masterInsertLatencySamples)
        + std::max<int64_t>(0, deviceOutputLatencySamples);
}

static int64_t getLivePresentationSampleForDiagnostics(const MixEngine& engine,
                                                       const Transport& transport,
                                                       int64_t deviceOutputLatencySamples = 0)
{
    return std::max<int64_t>(
        0,
        transport.getPositionSamples()
            - getLivePresentationLatencyForDiagnostics(engine, deviceOutputLatencySamples));
}

static juce::AudioBuffer<float> renderRawLivePreview(MixEngine& engine,
                                                     Transport& transport,
                                                     int64_t requestedStart,
                                                     int outputSamples,
                                                     double sampleRate,
                                                     double bpm,
                                                     int blockSize = 512)
{
    const int64_t presentationLatency =
        getLivePresentationLatencyForDiagnostics(engine);

    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    transport.seekToSample(requestedStart);
    transport.play();

    CHECK(transport.getRenderPositionSamples() == requestedStart,
          "live render clock should start at the raw requested project sample");
    CHECK(transport.getPositionSamples() == requestedStart,
          "transport position should remain raw musical time for live playback");
    CHECK(!transport.isPresentationPrerolling(),
          "Transport should not own presentation latency state");
    CHECK(transport.getPresentationLatencySamples() == 0,
          "Transport should not report live presentation latency");
    CHECK(getLivePresentationSampleForDiagnostics(engine, transport)
              == std::max<int64_t>(0, requestedStart - presentationLatency),
          "live presentation sample should lag raw transport without shifting transport");

    juce::AudioBuffer<float> output(2, outputSamples);
    output.clear();

    int written = 0;
    while (written < outputSamples)
    {
        const int n = std::min(blockSize, outputSamples - written);
        juce::AudioBuffer<float> block(2, n);
        block.clear();
        engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
        engine.processBlock(block, n, transport);

        for (int ch = 0; ch < 2; ++ch)
            output.copyFrom(ch, written, block, ch, 0, n);

        transport.advance(n);
        written += n;
    }

    CHECK(transport.getRenderPositionSamples() == transport.getPositionSamples(),
          "render position should remain the same raw transport clock");
    CHECK(transport.getPositionSamples() == requestedStart + outputSamples,
          "live playback should advance raw transport by rendered samples");
    CHECK(getLivePresentationSampleForDiagnostics(engine, transport)
              == std::max<int64_t>(0,
                                    requestedStart + outputSamples
                                        - presentationLatency),
          "presentation timing should be derived separately from raw transport");

    transport.pause();
    return output;
}

// ─── Utility: offline render ─────────────────────────────────────────────────
// Renders the timeline through MixEngine into a stereo buffer.

static juce::AudioBuffer<float> offlineRender(MixEngine& engine, Transport& transport,
                                               int totalSamples, int blockSize = 512)
{
    juce::AudioBuffer<float> output(2, totalSamples);
    output.clear();

    transport.seekToSample(0);
    transport.play();

    int pos = 0;
    while (pos < totalSamples)
    {
        const int n = std::min(blockSize, totalSamples - pos);

        // Create a view into the output buffer at the current write position
        juce::AudioBuffer<float> block(2, n);
        block.clear();

        engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
        engine.processBlock(block, n, transport);

        // Copy block into output at position
        for (int ch = 0; ch < 2; ++ch)
            output.copyFrom(ch, pos, block, ch, 0, n);

        transport.advance(n);
        pos += n;
    }

    transport.pause();
    return output;
}

static void renderMeterBlock(MixEngine& engine, Transport& transport, int blockSize = 512)
{
    juce::AudioBuffer<float> block(2, blockSize);
    block.clear();

    transport.seekToSample(0);
    transport.play();
    engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
    engine.processBlock(block, blockSize, transport);
    transport.pause();
}

static void configureHighQualityResonanceSuppressor(MixEngine& engine, int trackId, int nodeId,
                                                    int quality, float mixPct, bool delta,
                                                    float depthPct = 0.0f)
{
    CHECK(engine.setEffectParameter(trackId, nodeId, "processing_mode", 1.0f),
          "RS processing_mode should switch to High Quality");
    CHECK(engine.setEffectParameter(trackId, nodeId, "quality", static_cast<float>(quality)),
          "RS quality should be settable");
    CHECK(engine.setEffectParameter(trackId, nodeId, "depth", depthPct),
          "RS depth should be settable");
    CHECK(engine.setEffectParameter(trackId, nodeId, "mix", mixPct),
          "RS mix should be settable");
    CHECK(engine.setEffectParameter(trackId, nodeId, "delta", delta ? 1.0f : 0.0f),
          "RS delta should be settable");
}

// ─── Utility: compute RMS ────────────────────────────────────────────────────

static float computeRMS(const juce::AudioBuffer<float>& buf, int channel,
                         int startSample = 0, int numSamples = -1)
{
    if (numSamples < 0) numSamples = buf.getNumSamples() - startSample;
    if (numSamples <= 0) return 0.0f;

    return buf.getRMSLevel(channel, startSample, numSamples);
}

// ─── Test 1: Basic multi-track rendering ─────────────────────────────────────

static void testBasicRendering()
{
    std::cout << "[1] Basic multi-track rendering\n";

    const double bpm        = 140.0;
    const double sampleRate = 44100.0;

    // ── Setup timeline ───────────────────────────────────────────────────────
    Timeline timeline(bpm, sampleRate);

    // 3 tracks: Kick (vol=1, pan=0), Snare (vol=0.8, pan=-0.5), HiHat (vol=0.6, pan=0.5)
    TrackInfo kickTrack;  kickTrack.name  = "Kick";  kickTrack.volume = 1.0f; kickTrack.pan = 0.0f;
    TrackInfo snareTrack; snareTrack.name = "Snare"; snareTrack.volume = 0.8f; snareTrack.pan = -0.5f;
    TrackInfo hihatTrack; hihatTrack.name = "HiHat"; hihatTrack.volume = 0.6f; hihatTrack.pan = 0.5f;

    int kickId  = timeline.addTrack(kickTrack);
    int snareId = timeline.addTrack(snareTrack);
    int hihatId = timeline.addTrack(hihatTrack);

    // ── Create regions ───────────────────────────────────────────────────────
    SampleRegion kickRegion;  kickRegion.name  = "Kick";  kickRegion.label = SampleLabel::Kick;
    SampleRegion snareRegion; snareRegion.name = "Snare"; snareRegion.label = SampleLabel::Snare;
    SampleRegion hihatRegion; hihatRegion.name = "HiHat"; hihatRegion.label = SampleLabel::HiHat;

    int kickRegId  = timeline.addRegion(kickRegion);
    int snareRegId = timeline.addRegion(snareRegion);
    int hihatRegId = timeline.addRegion(hihatRegion);

    // ── Add clips ────────────────────────────────────────────────────────────
    // Kick on beats 1, 2, 3, 4 (of 4 bars = beats 0..15)
    // Beat duration at 140 BPM = 60/140 ≈ 0.4286s
    const auto beatDur = TickTime::fromBeats(1);

    // Kick: every beat for 4 bars = beats 0-15
    for (int beat = 0; beat < 16; ++beat)
    {
        Clip c; c.trackId = kickId; c.regionId = kickRegId;
        c.position = TickTime::fromBeats(beat); c.duration = beatDur;
        timeline.addClip(c);
    }

    // Snare: beats 2, 4 of each bar → beats 1, 3, 5, 7, 9, 11, 13, 15
    for (int bar = 0; bar < 4; ++bar)
    {
        for (int beat : {1, 3}) // 0-indexed within bar
        {
            Clip c; c.trackId = snareId; c.regionId = snareRegId;
            c.position = TickTime::fromBeats(bar * 4 + beat); c.duration = beatDur;
            timeline.addClip(c);
        }
    }

    // HiHat: every 8th note for 4 bars = 32 clips
    const auto eighthDur = TickTime::from16th(2); // 8th = 2 sixteenths
    for (int eighth = 0; eighth < 32; ++eighth)
    {
        Clip c; c.trackId = hihatId; c.regionId = hihatRegId;
        c.position = TickTime::from16th(eighth * 2); c.duration = eighthDur;
        timeline.addClip(c);
    }

    // ── Generate synthetic WAV files ─────────────────────────────────────────
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("xleth_test_mix");
    tempDir.createDirectory();

    // Short samples: ~50ms each
    const int sampleLen = static_cast<int>(sampleRate * 0.05);
    auto kickWav  = generateWav(tempDir, "kick",  sampleRate, sampleLen, 60.0f, 0.5f);
    auto snareWav = generateWav(tempDir, "snare", sampleRate, sampleLen, 200.0f, 0.5f);
    auto hihatWav = generateWav(tempDir, "hihat", sampleRate, sampleLen, 8000.0f, 0.3f);

    CHECK(kickWav.existsAsFile(),  "kick WAV generated");
    CHECK(snareWav.existsAsFile(), "snare WAV generated");
    CHECK(hihatWav.existsAsFile(), "hihat WAV generated");

    // ── Load samples ─────────────────────────────────────────────────────────
    SampleBank bank;
    int kickSampleId  = bank.loadSample(kickWav,  sampleRate);
    int snareSampleId = bank.loadSample(snareWav, sampleRate);
    int hihatSampleId = bank.loadSample(hihatWav, sampleRate);

    CHECK(kickSampleId >= 0,  "kick loaded into SampleBank");
    CHECK(snareSampleId >= 0, "snare loaded into SampleBank");
    CHECK(hihatSampleId >= 0, "hihat loaded into SampleBank");

    // ── Configure MixEngine ──────────────────────────────────────────────────
    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(kickRegId,  kickSampleId);
    engine.mapRegionToSample(snareRegId, snareSampleId);
    engine.mapRegionToSample(hihatRegId, hihatSampleId);

    // ── Offline render 4 bars ────────────────────────────────────────────────
    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    // 4 bars at 140 BPM = 16 beats = 16 * (60/140) seconds
    const double durationSec = 16.0 * (60.0 / bpm);
    const int totalSamples = static_cast<int>(durationSec * sampleRate);

    auto output = offlineRender(engine, transport, totalSamples);

    // ── Verify: not silent ───────────────────────────────────────────────────
    float rmsL = computeRMS(output, 0);
    float rmsR = computeRMS(output, 1);
    std::cout << "    RMS L=" << rmsL << " R=" << rmsR << "\n";
    CHECK(rmsL > 0.001f, "output L is not silent (RMS > 0.001)");
    CHECK(rmsR > 0.001f, "output R is not silent (RMS > 0.001)");

    // ── Verify: no clipping (peak <= 1.0) ────────────────────────────────────
    float peakL = output.getMagnitude(0, 0, totalSamples);
    float peakR = output.getMagnitude(1, 0, totalSamples);
    std::cout << "    Peak L=" << peakL << " R=" << peakR << "\n";
    CHECK(peakL <= 1.0f, "output L not clipping (peak <= 1.0)");
    CHECK(peakR <= 1.0f, "output R not clipping (peak <= 1.0)");

    // ── Verify: panning ──────────────────────────────────────────────────────
    // Snare is panned left (pan=-0.5) → snare content should be louder in L
    // HiHat is panned right (pan=0.5) → hihat content should be louder in R
    // We can verify by rendering only the snare track (mute others) and checking L>R.

    // Mute kick and hihat to isolate snare
    timeline.getTrackMutable(kickId)->muted  = true;
    timeline.getTrackMutable(hihatId)->muted = true;
    timeline.getTrackMutable(snareId)->muted = false;

    auto snareOnly = offlineRender(engine, transport, totalSamples);
    float snareRmsL = computeRMS(snareOnly, 0);
    float snareRmsR = computeRMS(snareOnly, 1);
    std::cout << "    Snare (pan=-0.5): RMS L=" << snareRmsL << " R=" << snareRmsR << "\n";
    CHECK(snareRmsL > snareRmsR, "snare panned left: L > R");

    // Isolate hihat
    timeline.getTrackMutable(snareId)->muted = true;
    timeline.getTrackMutable(hihatId)->muted = false;

    auto hihatOnly = offlineRender(engine, transport, totalSamples);
    float hihatRmsL = computeRMS(hihatOnly, 0);
    float hihatRmsR = computeRMS(hihatOnly, 1);
    std::cout << "    HiHat (pan=0.5): RMS L=" << hihatRmsL << " R=" << hihatRmsR << "\n";
    CHECK(hihatRmsR > hihatRmsL, "hihat panned right: R > L");

    // Restore for subsequent tests
    timeline.getTrackMutable(kickId)->muted  = false;
    timeline.getTrackMutable(snareId)->muted = false;
    timeline.getTrackMutable(hihatId)->muted = false;

    // ── Cleanup ──────────────────────────────────────────────────────────────
    tempDir.deleteRecursively();
}

// ─── Test 2: Mute ────────────────────────────────────────────────────────────
// Mute kick → kick beats should be silent (only snare + hihat audible).

static void testMute()
{
    std::cout << "[2] Mute test\n";

    const double bpm = 140.0;
    const double sampleRate = 44100.0;

    Timeline timeline(bpm, sampleRate);

    TrackInfo kickTrack;  kickTrack.name  = "Kick";  kickTrack.volume = 1.0f; kickTrack.pan = 0.0f;
    TrackInfo snareTrack; snareTrack.name = "Snare"; snareTrack.volume = 0.8f; snareTrack.pan = 0.0f;
    int kickId  = timeline.addTrack(kickTrack);
    int snareId = timeline.addTrack(snareTrack);

    SampleRegion kickRegion;  kickRegion.name = "Kick";  kickRegion.label = SampleLabel::Kick;
    SampleRegion snareRegion; snareRegion.name = "Snare"; snareRegion.label = SampleLabel::Snare;
    int kickRegId  = timeline.addRegion(kickRegion);
    int snareRegId = timeline.addRegion(snareRegion);

    const auto beatDur = TickTime::fromBeats(1);

    // Kick on beat 0 only, Snare on beat 2 only
    { Clip c; c.trackId = kickId; c.regionId = kickRegId;
      c.position = TickTime::fromBeats(0); c.duration = beatDur; timeline.addClip(c); }
    { Clip c; c.trackId = snareId; c.regionId = snareRegId;
      c.position = TickTime::fromBeats(2); c.duration = beatDur; timeline.addClip(c); }

    // Generate + load samples
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("xleth_test_mute");
    tempDir.createDirectory();
    const int sampleLen = static_cast<int>(sampleRate * 0.05);
    auto kickWav  = generateWav(tempDir, "kick",  sampleRate, sampleLen, 60.0f, 0.5f);
    auto snareWav = generateWav(tempDir, "snare", sampleRate, sampleLen, 200.0f, 0.5f);

    SampleBank bank;
    int kickSampleId  = bank.loadSample(kickWav, sampleRate);
    int snareSampleId = bank.loadSample(snareWav, sampleRate);

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(kickRegId, kickSampleId);
    engine.mapRegionToSample(snareRegId, snareSampleId);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    const int totalSamples = static_cast<int>(4.0 * (60.0 / bpm) * sampleRate); // 4 beats

    // Mute kick
    timeline.getTrackMutable(kickId)->muted = true;

    auto output = offlineRender(engine, transport, totalSamples);

    // Beat 0 region (kick is muted) — should be silent
    const int beatSamples = static_cast<int>((60.0 / bpm) * sampleRate);
    float kickRegionRms = computeRMS(output, 0, 0, std::min(sampleLen, beatSamples));
    std::cout << "    Kick region RMS (muted): " << kickRegionRms << "\n";
    CHECK(kickRegionRms < 0.001f, "muted kick is silent");

    // Beat 2 region (snare is NOT muted) — should have audio
    int snareStart = 2 * beatSamples;
    float snareRegionRms = computeRMS(output, 0, snareStart, std::min(sampleLen, beatSamples));
    std::cout << "    Snare region RMS (unmuted): " << snareRegionRms << "\n";
    CHECK(snareRegionRms > 0.001f, "unmuted snare is audible");

    // The speaker off with the picture on (visualOnly) silences a CLIP track as well;
    // only pattern tracks used to honour it, through their sampler.
    timeline.getTrackMutable(kickId)->muted = false;
    timeline.getTrackMutable(kickId)->visualOnly = true;
    auto visualOnlyOut = offlineRender(engine, transport, totalSamples);
    const float kickVisualOnlyRms = computeRMS(visualOnlyOut, 0, 0, std::min(sampleLen, beatSamples));
    std::cout << "    Kick region RMS (sound off, picture on): " << kickVisualOnlyRms << "\n";
    CHECK(kickVisualOnlyRms < 0.001f, "visual-only kick clip track is silent");
    CHECK(computeRMS(visualOnlyOut, 0, snareStart, std::min(sampleLen, beatSamples)) > 0.001f,
          "snare still audible beside a visual-only track");

    tempDir.deleteRecursively();
}

// ─── Test 3: Solo ────────────────────────────────────────────────────────────
// Solo snare → only snare audible.

static void testSolo()
{
    std::cout << "[3] Solo test\n";

    const double bpm = 140.0;
    const double sampleRate = 44100.0;

    Timeline timeline(bpm, sampleRate);

    TrackInfo kickTrack;  kickTrack.name = "Kick";  kickTrack.volume = 1.0f; kickTrack.pan = 0.0f;
    TrackInfo snareTrack; snareTrack.name = "Snare"; snareTrack.volume = 0.8f; snareTrack.pan = 0.0f;
    int kickId  = timeline.addTrack(kickTrack);
    int snareId = timeline.addTrack(snareTrack);

    SampleRegion kickRegion;  kickRegion.name = "Kick";  kickRegion.label = SampleLabel::Kick;
    SampleRegion snareRegion; snareRegion.name = "Snare"; snareRegion.label = SampleLabel::Snare;
    int kickRegId  = timeline.addRegion(kickRegion);
    int snareRegId = timeline.addRegion(snareRegion);

    const auto beatDur = TickTime::fromBeats(1);

    // Kick on beat 0, Snare on beat 2
    { Clip c; c.trackId = kickId; c.regionId = kickRegId;
      c.position = TickTime::fromBeats(0); c.duration = beatDur; timeline.addClip(c); }
    { Clip c; c.trackId = snareId; c.regionId = snareRegId;
      c.position = TickTime::fromBeats(2); c.duration = beatDur; timeline.addClip(c); }

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("xleth_test_solo");
    tempDir.createDirectory();
    const int sampleLen = static_cast<int>(sampleRate * 0.05);
    auto kickWav  = generateWav(tempDir, "kick",  sampleRate, sampleLen, 60.0f, 0.5f);
    auto snareWav = generateWav(tempDir, "snare", sampleRate, sampleLen, 200.0f, 0.5f);

    SampleBank bank;
    int kickSampleId  = bank.loadSample(kickWav, sampleRate);
    int snareSampleId = bank.loadSample(snareWav, sampleRate);

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(kickRegId, kickSampleId);
    engine.mapRegionToSample(snareRegId, snareSampleId);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    const int totalSamples = static_cast<int>(4.0 * (60.0 / bpm) * sampleRate);

    // Solo snare
    timeline.getTrackMutable(snareId)->solo = true;

    auto output = offlineRender(engine, transport, totalSamples);

    // Kick region (not soloed) — should be silent
    const int beatSamples = static_cast<int>((60.0 / bpm) * sampleRate);
    float kickRegionRms = computeRMS(output, 0, 0, std::min(sampleLen, beatSamples));
    std::cout << "    Kick region RMS (not soloed): " << kickRegionRms << "\n";
    CHECK(kickRegionRms < 0.001f, "non-soloed kick is silent");

    // Snare region (soloed) — should have audio
    int snareStart = 2 * beatSamples;
    float snareRegionRms = computeRMS(output, 0, snareStart, std::min(sampleLen, beatSamples));
    std::cout << "    Snare region RMS (soloed): " << snareRegionRms << "\n";
    CHECK(snareRegionRms > 0.001f, "soloed snare is audible");

    tempDir.deleteRecursively();
}

// ─── Test 4: Constant-power pan law verification ─────────────────────────────

static void testPanLaw()
{
    std::cout << "[4] Constant-power pan law\n";

    // Center pan (0) → L and R should be equal, each ≈ 0.707 (-3 dB)
    {
        juce::AudioBuffer<float> buf(2, 100);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 100; ++i)
                buf.setSample(ch, i, 1.0f);

        TrackMixer::applyPan(buf, 0.0f);
        float l = std::abs(buf.getSample(0, 50));
        float r = std::abs(buf.getSample(1, 50));
        CHECK_NEAR(l, r, 0.001, "center pan: L == R");
        CHECK_NEAR(l, std::cos(juce::MathConstants<float>::pi * 0.25f), 0.001,
                   "center pan: gain ≈ 0.707");
    }

    // Hard left (pan=-1) → L=1, R=0
    {
        juce::AudioBuffer<float> buf(2, 100);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 100; ++i)
                buf.setSample(ch, i, 1.0f);

        TrackMixer::applyPan(buf, -1.0f);
        float l = std::abs(buf.getSample(0, 50));
        float r = std::abs(buf.getSample(1, 50));
        CHECK_NEAR(l, 1.0f, 0.001, "hard left: L ≈ 1.0");
        CHECK_NEAR(r, 0.0f, 0.001, "hard left: R ≈ 0.0");
    }

    // Hard right (pan=+1) → L=0, R=1
    {
        juce::AudioBuffer<float> buf(2, 100);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 100; ++i)
                buf.setSample(ch, i, 1.0f);

        TrackMixer::applyPan(buf, 1.0f);
        float l = std::abs(buf.getSample(0, 50));
        float r = std::abs(buf.getSample(1, 50));
        CHECK_NEAR(l, 0.0f, 0.001, "hard right: L ≈ 0.0");
        CHECK_NEAR(r, 1.0f, 0.001, "hard right: R ≈ 1.0");
    }
}

// ─── Test 5: Peak meters ─────────────────────────────────────────────────────

static void testPeakMeters()
{
    std::cout << "[5] Peak meters\n";

    const double bpm = 140.0;
    const double sampleRate = 44100.0;

    Timeline timeline(bpm, sampleRate);

    TrackInfo track; track.name = "Test"; track.volume = 1.0f; track.pan = 0.0f;
    int trackId = timeline.addTrack(track);

    SampleRegion region; region.name = "Test"; region.label = SampleLabel::Custom;
    int regionId = timeline.addRegion(region);

    { Clip c; c.trackId = trackId; c.regionId = regionId;
      c.position = TickTime::fromBeats(0); c.duration = TickTime::fromBeats(1);
      timeline.addClip(c); }

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("xleth_test_peaks");
    tempDir.createDirectory();
    const int sampleLen = static_cast<int>(sampleRate * 0.05);
    auto wav = generateWav(tempDir, "test", sampleRate, sampleLen, 440.0f, 0.7f);

    SampleBank bank;
    int sampleId = bank.loadSample(wav, sampleRate);

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    transport.seekToSample(0);
    transport.play();

    juce::AudioBuffer<float> block(2, 512);
    block.clear();
    engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
    engine.processBlock(block, 512, transport);

    float masterL = engine.getMasterPeakL();
    float masterR = engine.getMasterPeakR();
    std::cout << "    Master peaks: L=" << masterL << " R=" << masterR << "\n";
    CHECK(masterL > 0.0f, "master peak L > 0 during playback");
    CHECK(masterR > 0.0f, "master peak R > 0 during playback");
    CHECK(engine.getMasterClippedSamples() == 0, "nothing clipped at unity");

    // Pushed 4x over: the output is still clamped to 0 dBFS, but the meter reads
    // the level before the clamp and the clamped samples are counted.
    engine.setMasterVolume(4.0f);
    block.clear();
    engine.processBlock(block, 512, transport);
    const float overPeak = engine.getMasterPeakL();
    std::cout << "    Over: peak=" << overPeak << " clipped=" << engine.getMasterClippedSamples()
              << " clipPeak=" << engine.getMasterClipPeak() << "\n";
    CHECK(block.getMagnitude(0, 512) <= 1.0f, "output is still clamped to 0 dBFS");
    CHECK(overPeak > 1.0f, "master peak reads the level before the clamp");
    CHECK(engine.getMasterClippedSamples() > 0, "clamped samples are counted");
    CHECK(std::abs(engine.getMasterClipPeak() - std::max(overPeak, engine.getMasterPeakR())) < 1.0e-6f,
          "clip peak is the highest pre-clamp level");
    engine.resetMasterClip();
    CHECK(engine.getMasterClippedSamples() == 0 && engine.getMasterClipPeak() == 0.0f, "reset clears the clip count");

    transport.pause();
    tempDir.deleteRecursively();
}

static void testTrackSlotSync()
{
    std::cout << "[5b] Track slot sync\n";

    const double bpm = 120.0;
    const double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    Timeline timeline(bpm, sampleRate);

    TrackInfo trackA; trackA.name = "TrackA";
    TrackInfo trackB; trackB.name = "TrackB";
    TrackInfo trackC; trackC.name = "TrackC";

    const int trackAId = timeline.addTrack(trackA);
    const int trackBId = timeline.addTrack(trackB);
    const int trackCId = timeline.addTrack(trackC);

    SampleRegion regionA; regionA.name = "RegionA"; regionA.label = SampleLabel::Custom;
    SampleRegion regionB; regionB.name = "RegionB"; regionB.label = SampleLabel::Custom;
    SampleRegion regionC; regionC.name = "RegionC"; regionC.label = SampleLabel::Custom;

    const int regionAId = timeline.addRegion(regionA);
    const int regionBId = timeline.addRegion(regionB);
    const int regionCId = timeline.addRegion(regionC);

    const auto clipDur = TickTime::fromBeats(1);
    Clip clipA; clipA.trackId = trackAId; clipA.regionId = regionAId; clipA.position = TickTime::fromBeats(0); clipA.duration = clipDur;
    Clip clipB; clipB.trackId = trackBId; clipB.regionId = regionBId; clipB.position = TickTime::fromBeats(0); clipB.duration = clipDur;
    Clip clipC; clipC.trackId = trackCId; clipC.regionId = regionCId; clipC.position = TickTime::fromBeats(0); clipC.duration = clipDur;
    const int clipAId = timeline.addClip(clipA);
    const int clipBId = timeline.addClip(clipB);
    const int clipCId = timeline.addClip(clipC);
    CHECK(clipAId >= 0, "track A clip created");
    CHECK(clipBId >= 0, "track B clip created");
    CHECK(clipCId >= 0, "track C clip created");

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("xleth_test_track_slot_sync");
    tempDir.createDirectory();
    const int sampleLen = static_cast<int>(sampleRate * 0.05);
    auto wavA = generateWav(tempDir, "track_a", sampleRate, sampleLen, 220.0f, 0.6f);
    auto wavB = generateWav(tempDir, "track_b", sampleRate, sampleLen, 330.0f, 0.6f);
    auto wavC = generateWav(tempDir, "track_c", sampleRate, sampleLen, 440.0f, 0.6f);

    SampleBank bank;
    const int sampleAId = bank.loadSample(wavA, sampleRate);
    const int sampleBId = bank.loadSample(wavB, sampleRate);
    const int sampleCId = bank.loadSample(wavC, sampleRate);
    CHECK(sampleAId >= 0, "track A sample loaded");
    CHECK(sampleBId >= 0, "track B sample loaded");
    CHECK(sampleCId >= 0, "track C sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionAId, sampleAId);
    engine.mapRegionToSample(regionBId, sampleBId);
    engine.mapRegionToSample(regionCId, sampleCId);
    engine.syncTrackSlotsFromTimeline(false);
    engine.prepare(sampleRate, blockSize);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    renderMeterBlock(engine, transport, blockSize);
    const float initialPeakC = std::max(engine.getTrackPeakL(trackCId), engine.getTrackPeakR(trackCId));
    CHECK(initialPeakC > 0.0f, "highest-id audible track reports nonzero peak before topology changes");

    CHECK(timeline.removeClip(clipAId), "track A clip removed before track deletion");
    CHECK(timeline.removeTrack(trackAId), "track A removed");
    engine.syncTrackSlotsFromTimeline(false);

    renderMeterBlock(engine, transport, blockSize);
    const float peakCAfterRemove = std::max(engine.getTrackPeakL(trackCId), engine.getTrackPeakR(trackCId));
    CHECK(peakCAfterRemove > 0.0f, "surviving higher-id track reports nonzero peak after earlier track removal");
    CHECK(engine.getTrackPeakL(trackAId) == 0.0f, "removed track peak L reads zero");
    CHECK(engine.getTrackPeakR(trackAId) == 0.0f, "removed track peak R reads zero");

    TrackInfo trackD; trackD.name = "TrackD";
    const int trackDId = timeline.addTrack(trackD);
    SampleRegion regionD; regionD.name = "RegionD"; regionD.label = SampleLabel::Custom;
    const int regionDId = timeline.addRegion(regionD);
    Clip clipD; clipD.trackId = trackDId; clipD.regionId = regionDId; clipD.position = TickTime::fromBeats(0); clipD.duration = clipDur;
    const int clipDId = timeline.addClip(clipD);
    CHECK(clipDId >= 0, "new track clip created after live add");

    auto wavD = generateWav(tempDir, "track_d", sampleRate, sampleLen, 550.0f, 0.6f);
    const int sampleDId = bank.loadSample(wavD, sampleRate);
    CHECK(sampleDId >= 0, "new track sample loaded after live add");
    engine.mapRegionToSample(regionDId, sampleDId);
    engine.syncTrackSlotsFromTimeline(false);

    renderMeterBlock(engine, transport, blockSize);
    const float peakD = std::max(engine.getTrackPeakL(trackDId), engine.getTrackPeakR(trackDId));
    CHECK(peakD > 0.0f, "newly added audible track reports nonzero peak after slot resync");

    tempDir.deleteRecursively();
}

// ─── Test 6: Debug logging ───────────────────────────────────────────────────

static void testDebugLog()
{
    std::cout << "[6] Debug log queue\n";

    MixDebugLog log(16);

    // Push entries
    MixDebugEntry entry;
    entry.type = MixDebugEntry::ActiveClips;
    std::snprintf(entry.message, sizeof(entry.message), "test message %d", 42);
    CHECK(log.push(entry), "push succeeds");

    // Pop entry
    MixDebugEntry popped;
    CHECK(log.pop(popped), "pop succeeds");
    CHECK(popped.type == MixDebugEntry::ActiveClips, "type preserved");
    CHECK(std::string(popped.message) == "test message 42", "message preserved");

    // Pop from empty returns false
    CHECK(!log.pop(popped), "pop from empty returns false");
}

// ─── Test: stopped pattern playback never enters the audition bus ────────

static void testPatternStopDoesNotLeakPlaybackSamplers()
{
    std::cout << "[pattern stop] playback samplers stay silent after transport pause\n";

    const double bpm = 120.0;
    const double sampleRate = 44100.0;
    constexpr int blockSize = 512;

    Timeline timeline(bpm, sampleRate);

    TrackInfo track;
    track.name = "Muted Pattern";
    track.type = TrackInfo::Type::Pattern;
    track.muted = true;
    const int trackId = timeline.addTrack(track);

    SampleRegion region;
    region.name = "Sustained Tone";
    region.modulation.envs[0].release.ms = 250.0f;  // amp release (ENV 1 is the VCA)
    const int regionId = timeline.addRegion(region);

    Pattern pattern;
    pattern.name = "Stop Regression";
    pattern.regionId = regionId;
    pattern.length = TickTime::fromBeats(4.0);
    const int patternId = timeline.addPattern(pattern);

    PatternBlock patternBlock;
    patternBlock.trackId = trackId;
    patternBlock.patternId = patternId;
    patternBlock.position = TickTime::fromBeats(0.0);
    patternBlock.duration = TickTime::fromBeats(4.0);
    CHECK(timeline.addPatternBlock(patternBlock) >= 0,
          "pattern block should be created for stop regression");

    const juce::File tempDir = makeTempTestDir("xleth_pattern_stop_test");
    const juce::File wav = generateWav(
        tempDir, "sustained_tone", sampleRate,
        static_cast<int>(sampleRate), 440.0f, 0.6f);

    SampleBank bank;
    const int sampleId = bank.loadSample(wav, sampleRate);
    CHECK(sampleId >= 0, "pattern stop regression sample should load");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);
    engine.rebuildAllSamplers();
    engine.prepare(sampleRate, blockSize);

    Sampler* playbackSampler = engine.getSamplerPtr(trackId, regionId);
    CHECK(playbackSampler != nullptr, "pattern playback sampler should exist");
    if (playbackSampler == nullptr)
    {
        tempDir.deleteRecursively();
        return;
    }

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    // Model an in-flight pattern voice on a muted track. The playing block is
    // silent because it passes through normal mute routing. The next callback
    // after pause used to sum the releasing sampler straight to master.
    playbackSampler->noteOn(60, 1.0f);
    transport.play();

    juce::AudioBuffer<float> block(2, blockSize);
    block.clear();
    engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
    engine.processBlock(block, blockSize, transport);
    CHECK(block.getMagnitude(0, 0, blockSize) < 1.0e-6f,
          "muted pattern track should be silent while playing");
    transport.advance(blockSize);

    transport.pause();
    block.clear();
    engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
    engine.processBlock(block, blockSize, transport);
    CHECK(block.getMagnitude(0, 0, blockSize) < 1.0e-6f,
          "first stopped block must not leak playback samplers around mute/effects");

    // Dedicated piano-roll auditioning remains available while stopped.
    engine.ensurePreviewSampler(regionId);
    Sampler* previewSampler = engine.getPreviewSamplerPtr(regionId);
    CHECK(previewSampler != nullptr, "dedicated preview sampler should exist");
    if (previewSampler != nullptr)
    {
        previewSampler->noteOn(60, 1.0f);
        block.clear();
        engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
        engine.processBlock(block, blockSize, transport);
        CHECK(block.getMagnitude(0, 0, blockSize) > 1.0e-3f,
              "dedicated note preview should remain audible while stopped");
    }

    tempDir.deleteRecursively();
}

// ─── Test: export settles PREP slot bakes ────────────────────────────────────
// Regression for "exports differ depending on whether undo / Play happened
// first". buildSamplerForRegion loads a PREP slot with its RAW audio and queues
// the bake; only drainSlotBakes() (pumped by the sampler editor's poll) swaps
// the bake in. A rebuildAllSamplers() after the bake landed finds it resident
// and loads it directly. So a freshly loaded project played PREP slots raw in
// an export, and the same project after any rebuild played them baked.
// settleSlotBakes() — what both export starts now call — must leave the
// samplers in exactly the state a post-bake rebuild produces.

static void testSettleSlotBakesMatchesRebuiltSamplers()
{
    std::cout << "[slot PREP] settleSlotBakes publishes the bake a rebuild would load\n";

    const double sampleRate = 44100.0;
    const int renderLen = 22050;

    Timeline timeline(120.0, sampleRate);

    TrackInfo track;
    track.name = "PREP Pattern";
    track.type = TrackInfo::Type::Pattern;
    const int trackId = timeline.addTrack(track);

    SampleRegion region;
    region.name = "Shifted Slot";
    region.slot(0).prepAlgorithm  = 2;       // StretchMethod::Rubber
    region.slot(0).prepStretch    = 1.5f;
    region.slot(0).prepShiftCents = 700.0f;
    const int regionId = timeline.addRegion(region);

    Pattern pattern;
    pattern.name = "PREP";
    pattern.regionId = regionId;
    pattern.length = TickTime::fromBeats(4.0);
    const int patternId = timeline.addPattern(pattern);

    PatternBlock block;
    block.trackId = trackId;
    block.patternId = patternId;
    block.position = TickTime::fromBeats(0.0);
    block.duration = TickTime::fromBeats(4.0);
    CHECK(timeline.addPatternBlock(block) >= 0, "PREP pattern block should be created");

    const juce::File tempDir = makeTempTestDir("xleth_slot_prep_settle_test");
    const int rawLen = static_cast<int>(sampleRate);
    const juce::File wav = generateWav(tempDir, "prep_tone", sampleRate, rawLen, 220.0f, 0.5f);

    SampleBank bank;
    const int sampleId = bank.loadSample(wav, sampleRate);
    CHECK(sampleId >= 0, "PREP sample should load");

    auto render = [&](MixEngine& engine) {
        juce::AudioBuffer<float> out(2, renderLen);
        out.clear();
        Sampler* s = engine.getSamplerPtr(trackId, regionId);
        CHECK(s != nullptr, "PREP playback sampler should exist");
        if (s == nullptr) return out;
        s->noteOn(60, 1.0f, 0);
        s->processBlock(out, renderLen, sampleRate);
        return out;
    };
    auto setUp = [&](MixEngine& engine) {
        engine.setTimeline(&timeline);
        engine.setSampleBank(&bank);
        engine.mapRegionToSample(regionId, sampleId);
        engine.rebuildAllSamplers();   // what project load does: queue the bake
    };

    // Reference: the state undo / Play() / the post-export restore produce —
    // the bake has landed, then a rebuild loads it straight from the cache.
    // MixEngine is far too large for the stack three times over (MSVC inlines
    // this into main and overflowed) - heap-allocate each one.
    auto rebuilt = std::make_unique<MixEngine>();
    setUp(*rebuilt);
    rebuilt->slotBakeCache()->waitForPendingJobs(30000);
    rebuilt->rebuildAllSamplers();
    CHECK(rebuilt->getPendingSlotBakes().empty(), "rebuild after bake should leave nothing pending");
    const auto reference = render(*rebuilt);

    // The bug: bake finished, nobody drained — the slot still plays RAW.
    auto undrained = std::make_unique<MixEngine>();
    setUp(*undrained);
    undrained->slotBakeCache()->waitForPendingJobs(30000);
    CHECK(undrained->getPendingSlotBakes().size() == 1, "fresh load should leave the bake pending");
    CHECK(undrained->getPreparedSlotBuffer(regionId, 0).buffer == nullptr,
          "an undrained PREP slot plays raw audio");
    const auto rawOut = render(*undrained);
    double diffEnergy = 0.0;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < renderLen; ++i) {
            const double d = rawOut.getSample(ch, i) - reference.getSample(ch, i);
            diffEnergy += d * d;
        }
    CHECK(diffEnergy > 1.0, "raw and baked PREP renders must differ (test is not vacuous)");

    // The fix: settling right after load yields the rebuilt state exactly.
    auto settled = std::make_unique<MixEngine>();
    setUp(*settled);
    CHECK(settled->settleSlotBakes(30000) == 0, "settleSlotBakes should publish every bake");
    CHECK(settled->getPendingSlotBakes().empty(), "nothing pending after settle");
    const auto prepared = settled->getPreparedSlotBuffer(regionId, 0);
    CHECK(prepared.buffer != nullptr, "settled PREP slot should play its bake");
    if (prepared.buffer != nullptr)
        CHECK(std::abs(prepared.buffer->getNumSamples() - rawLen * 1.5) < rawLen * 0.05,
              "bake should be ~1.5x the raw length");
    const auto settledOut = render(*settled);
    bool identical = true;
    for (int ch = 0; ch < 2 && identical; ++ch)
        for (int i = 0; i < renderLen; ++i)
            if (settledOut.getSample(ch, i) != reference.getSample(ch, i)) { identical = false; break; }
    CHECK(identical, "settled samplers must render bit-identical to post-bake rebuilt samplers");

    // Settling with nothing pending is a no-op.
    CHECK(settled->settleSlotBakes(1000) == 0, "second settle should be a no-op");

    tempDir.deleteRecursively();
}


// ─── Test: export settles the XLETH voice-engine analysis ────────────────────
// A slot on an XLETH pitch engine plays as a plain resampler until its
// background analysis lands, so an export started right after a load could
// render its first notes with the wrong engine. settleVoiceAnalyses() - which
// both export starts call after settleSlotBakes() - must not return while any
// live sampler still waits on one.

static void testSettleVoiceAnalysesWaitsForEngine()
{
    std::cout << "[voice engine] settleVoiceAnalyses waits for the slot analysis\n";

    const double sampleRate = 44100.0;
    Timeline timeline(120.0, sampleRate);

    TrackInfo track;
    track.name = "Voice Pattern";
    track.type = TrackInfo::Type::Pattern;
    const int trackId = timeline.addTrack(track);

    SampleRegion region;
    region.name = "Mono+ Slot";
    region.slot(0).pitchEngine = 8;   // XLETH Mono+
    const int regionId = timeline.addRegion(region);

    Pattern pattern;
    pattern.name = "Voice";
    pattern.regionId = regionId;
    pattern.length = TickTime::fromBeats(4.0);
    const int patternId = timeline.addPattern(pattern);

    PatternBlock block;
    block.trackId = trackId;
    block.patternId = patternId;
    block.position = TickTime::fromBeats(0.0);
    block.duration = TickTime::fromBeats(4.0);
    CHECK(timeline.addPatternBlock(block) >= 0, "voice pattern block should be created");

    const juce::File tempDir = makeTempTestDir("xleth_voice_settle_test");
    // A tone no other test analyses, so the analysis memo cannot answer at once.
    const juce::File wav = generateWav(tempDir, "voice_tone", sampleRate,
                                       static_cast<int>(sampleRate * 3), 187.0f, 0.5f);
    SampleBank bank;
    const int sampleId = bank.loadSample(wav, sampleRate);
    CHECK(sampleId >= 0, "voice sample should load");

    auto engine = std::make_unique<MixEngine>();
    engine->setTimeline(&timeline);
    engine->setSampleBank(&bank);
    engine->mapRegionToSample(regionId, sampleId);
    engine->rebuildAllSamplers();

    Sampler* s = engine->getSamplerPtr(trackId, regionId);
    CHECK(s != nullptr, "voice playback sampler should exist");
    if (s == nullptr) { tempDir.deleteRecursively(); return; }
    // Control: right after the build the analysis is still running.
    CHECK(s->voiceAnalysisPending(0), "a fresh XLETH slot starts with its analysis pending");
    CHECK(engine->isVoiceAnalysisPending(regionId, 0), "MixEngine reports the pending analysis");

    CHECK(engine->settleVoiceAnalyses(60000) == 0, "settleVoiceAnalyses should wait for every analysis");
    CHECK(!s->voiceAnalysisPending(0), "the slot's analysis has landed after the settle");
    CHECK(!engine->isVoiceAnalysisPending(regionId, 0), "nothing reported pending after the settle");
    CHECK(engine->settleVoiceAnalyses(0) == 0, "second settle should be a no-op");

    tempDir.deleteRecursively();
}

// ─── Test: EQ tail — no state-injection click at clip B start ────────────────
// Two clips (2 kHz sine) with a 125 ms silence gap on a single track.
// Bell EQ +12 dB at 2 kHz, Q=10 is active.
// Fix: EQ reports 0.2 s tail → MixEngine feeds silent buffers through EQ during
// the gap → biquad state decays to ~0 before clip B → no click.
// Without fix: z1_frozen ≈ 1.0–2.0 would inject at clip B sample 0.

static void testEQTailNoClick()
{
    std::cout << "[EQ tail] no state-injection click across silence gap\n";

    const double bpm        = 120.0;
    const double sampleRate = 44100.0;
    const int    blockSize  = 512;

    // Clip A: beat 0 → 1  (0.0–0.5 s = 22050 samples)
    // Silence:  beat 1 → 1.25  (0.5–0.625 s = 5512 samples ≈ 125 ms)
    // Clip B: beat 1.25 → 2.25  (0.625–1.125 s)
    const int clipBStartSample =
        static_cast<int>(1.25 * (60.0 / bpm) * sampleRate); // 27562

    Timeline timeline(bpm, sampleRate);

    TrackInfo track;
    track.name   = "EQ Track";
    track.volume = 1.0f;
    int trackId  = timeline.addTrack(track);

    SampleRegion regA; regA.name = "ClipA";
    SampleRegion regB; regB.name = "ClipB";
    int regAId = timeline.addRegion(regA);
    int regBId = timeline.addRegion(regB);

    Clip clipA;
    clipA.trackId  = trackId;
    clipA.regionId = regAId;
    clipA.position = TickTime::fromBeats(0.0);
    clipA.duration = TickTime::fromBeats(1.0);
    timeline.addClip(clipA);

    Clip clipB;
    clipB.trackId  = trackId;
    clipB.regionId = regBId;
    clipB.position = TickTime::fromBeats(1.25);
    clipB.duration = TickTime::fromBeats(1.0);
    timeline.addClip(clipB);

    // 2 kHz sine at 0.5 amplitude — matches EQ center so z1/z2 accumulate real energy.
    const int clipLenSamples = static_cast<int>(1.0 * (60.0 / bpm) * sampleRate);
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("xleth_eq_tail_test");
    tempDir.createDirectory();
    juce::File wavA = generateWav(tempDir, "clipA_2k", sampleRate, clipLenSamples, 2000.0f, 0.5f);
    juce::File wavB = generateWav(tempDir, "clipB_2k", sampleRate, clipLenSamples, 2000.0f, 0.5f);

    SampleBank bank;
    int smpA = bank.loadSample(wavA, sampleRate);
    int smpB = bank.loadSample(wavB, sampleRate);

    // JUCE APVTS lazy-init warmup: the 242-parameter APVTS requires JUCE's
    // internal StringPool/HashMap to be primed on first construction. Without this,
    // the first construction that happens inside AudioProcessorGraph::addNode() can
    // hit uninitialized JUCE-internal state and crash at getRawParameterValue().
    { auto warmup = std::make_unique<XlethParametricEQ>(); (void)warmup; }

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regAId, smpA);
    engine.mapRegionToSample(regBId, smpB);
    engine.rebuildAllSamplers();
    engine.prepare(sampleRate, blockSize); // sets preparedSampleRate_ before addEffect

    // Add EQ then configure — addEffect auto-inits the chain at the prepared rate.
    int nodeId = engine.addEffect(trackId, "xletheq", 0);
    auto* base = engine.getEffectPtr(trackId, nodeId);
    auto* eq   = dynamic_cast<XlethParametricEQ*>(base);
    CHECK(eq != nullptr, "getEffectPtr should return XlethParametricEQ");
    if (!eq) return;

    // Verify the fix is in place before testing its effect.
    CHECK(eq->getTailLengthSeconds() >= 0.2,
          "EQ should report >= 0.2 s tail after fix");

    int band = eq->addBand();
    eq->setBandParam(band, "freq",    2000.0f);
    eq->setBandParam(band, "gain",    12.0f);   // +12 dB → steady-state |z1| ≈ 1–2
    eq->setBandParam(band, "q",       10.0f);
    eq->setBandParam(band, "type",    0.0f);    // Bell
    eq->setBandParam(band, "enabled", 1.0f);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    const int totalSamples = clipBStartSample + clipLenSamples + blockSize;
    auto output = offlineRender(engine, transport, totalSamples, blockSize);

    // The Sampler applies a Hann declick fade-in at clip B start (m_declickMs=0.5 → ~22
    // samples at 44100 Hz). Within this window, x[n] ≈ 0, so the only thing that can
    // raise output is injected biquad state (z1):
    //   With fix:    z1 decayed to ~0 during 200ms silence tail → y[0] ≈ 0
    //   Without fix: z1 frozen at end of clip A → y[0] ≈ z1 ≈ 1–2 (state injection spike)
    // Check only the first 5 samples — well inside the 22-sample fade, input is ~0.004,
    // so any spike here is pure filter state, not audio content.
    const int checkSamples = 5;
    float spike = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int s = 0; s < checkSamples; ++s)
            spike = std::max(spike,
                             std::abs(output.getSample(ch, clipBStartSample + s)));

    CHECK(spike < 0.05f,
          "first 5 samples of clip B must not contain a state-injection spike (EQ tail fix)");

    // Sanity: flat EQ (gain=0) must also produce no click.
    eq->setBandParam(band, "gain", 0.0f);
    engine.prepare(sampleRate, blockSize); // reprepare clears biquad state via prepareEffect
    auto outputFlat = offlineRender(engine, transport, totalSamples, blockSize);
    float spikeFlat = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int s = 0; s < checkSamples; ++s)
            spikeFlat = std::max(spikeFlat,
                                 std::abs(outputFlat.getSample(ch, clipBStartSample + s)));
    CHECK(spikeFlat < 0.05f, "flat EQ (gain=0) must also produce no click (regression guard)");

    tempDir.deleteRecursively();
}

// ─── Realtime effect-tail drain (external-VST reverb/delay) ──────────────────
// A minimal third-party "reverb": a leaky-integrator feedback so a short input
// excites a long decaying wet tail that keeps ringing after the input stops.
// This models a real VST3 reverb downstream of GuardedPluginWrapper. The
// reported tail length is configurable so the test can prove the realtime drain
// is driven by the chain OUTPUT level, never by getTailLengthSeconds() — which
// real reverbs report as 0 (unimplemented) or +inf (kInfiniteTail), both of
// which previously truncated the tail at the clip boundary.
class FakeReverbTail : public juce::AudioProcessor
{
public:
    explicit FakeReverbTail(double reportedTailSeconds)
        : juce::AudioProcessor(BusesProperties()
              .withInput ("Input",  juce::AudioChannelSet::stereo(), true)
              .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        , reportedTail_(reportedTailSeconds) {}

    const juce::String getName() const override { return "FakeReverbTail"; }
    void prepareToPlay(double, int) override { state_[0] = state_[1] = 0.0; }
    void releaseResources() override {}
    void reset() override { state_[0] = state_[1] = 0.0; }
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        const int n   = buffer.getNumSamples();
        const int nCh = std::min(2, buffer.getNumChannels());
        for (int ch = 0; ch < nCh; ++ch)
        {
            float* d = buffer.getWritePointer(ch);
            double s = state_[ch];
            for (int i = 0; i < n; ++i)
            {
                s    = static_cast<double>(d[i]) + kDecay * s;  // leaky feedback
                d[i] = static_cast<float>(0.05 * s);            // decaying wet tail
            }
            state_[ch] = s;
        }
    }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return reportedTail_; }
    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

private:
    static constexpr double kDecay = 0.9997;  // ≈ -60 dB after ~0.5 s of silence
    double reportedTail_ = 0.0;
    double state_[2] = {0.0, 0.0};
};

static void testRealtimeVstReverbTailDrain()
{
    std::cout << "[reverb tail] external-VST wet tail rings out past clip end\n";

    const double bpm        = 120.0;
    const double sampleRate = 44100.0;
    const int    blockSize  = 512;

    // Both report values used to truncate the tail: 0 → drain length was 0;
    // +inf → ceil(inf * sr) cast to int64 was UB (collapsed to ~no drain).
    const double reportVariants[2] = { 0.0, std::numeric_limits<double>::infinity() };
    const char*  reportLabels  [2] = { "reports 0 s tail", "reports infinite tail" };

    for (int v = 0; v < 2; ++v)
    {
        Timeline timeline(bpm, sampleRate);

        TrackInfo track; track.name = "Reverb Track"; track.volume = 1.0f;
        const int trackId = timeline.addTrack(track);

        SampleRegion region; region.name = "Tone";
        const int regionId = timeline.addRegion(region);

        // Short clip: 0.2 s of tone, ending long before we inspect the tail.
        const int    clipLenSamples = static_cast<int>(0.2 * sampleRate);  // 8820
        const double clipBeats      = sampleToBeats(clipLenSamples, sampleRate, bpm);
        Clip clip; clip.trackId = trackId; clip.regionId = regionId;
        clip.position = TickTime::fromBeats(0.0);
        clip.duration = TickTime::fromBeats(clipBeats);
        timeline.addClip(clip);

        juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("xleth_reverb_tail_test");
        tempDir.createDirectory();
        juce::File wav = generateWav(tempDir, "tone", sampleRate, clipLenSamples, 440.0f, 0.7f);

        SampleBank bank;
        const int sampleId = bank.loadSample(wav, sampleRate);
        CHECK(sampleId >= 0, "tone sample should load");

        MixEngine engine;
        engine.setTimeline(&timeline);
        engine.setSampleBank(&bank);
        engine.mapRegionToSample(regionId, sampleId);
        engine.rebuildAllSamplers();
        engine.prepare(sampleRate, blockSize);
        engine.setNonRealtime(true);  // deterministic chain lock; tail logic unaffected

        const int nodeId = engine.addProcessorForTesting(
            trackId, "fakereverb",
            std::make_unique<FakeReverbTail>(reportVariants[v]), 0);
        CHECK(nodeId >= 0,
              std::string("fake reverb should attach (") + reportLabels[v] + ")");

        // 0.2 s clip + 1.6 s of trailing silence to watch the tail ring then stop.
        const int totalSamples = static_cast<int>(1.8 * sampleRate);
        Transport transport;
        transport.setSampleRate(sampleRate);
        transport.setBPM(bpm);
        auto output = offlineRender(engine, transport, totalSamples, blockSize);

        auto windowPeak = [&](int from, int to) {
            from = std::max(0, from);
            to   = std::min(totalSamples, to);
            float p = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                for (int s = from; s < to; ++s)
                    p = std::max(p, std::abs(output.getSample(ch, s)));
            return p;
        };

        const int clipEnd = clipLenSamples;
        const int sr      = static_cast<int>(sampleRate);

        // Sanity: the clip itself produced audio.
        CHECK(windowPeak(0, clipEnd) > 0.01f,
              std::string("clip should produce audio (") + reportLabels[v] + ")");

        // THE FIX: 0.05–0.25 s AFTER the clip ends — pure wet tail, no clip, no
        // voices. Must still be audible (above the -60 dB drain threshold).
        // Pre-fix this was silence (the chain was no longer being called).
        const float tailPeak = windowPeak(clipEnd + sr / 20, clipEnd + sr / 4);
        CHECK(tailPeak > 1.0e-3f,
              std::string("reverb wet tail must ring out past the clip end (")
                  + reportLabels[v] + ")");

        // Termination: 1.4–1.6 s after the clip end the tail has fully decayed,
        // so the silence-detected drain must have STOPPED the chain (no endless
        // processing — important for the +inf report, and proves the cap/early-
        // stop works rather than running the full 30 s ceiling).
        const float settledPeak = windowPeak(clipEnd + sr * 7 / 5, clipEnd + sr * 8 / 5);
        CHECK(settledPeak < 1.0e-3f,
              std::string("tail must decay to silence and the drain must stop (")
                  + reportLabels[v] + ")");

        tempDir.deleteRecursively();
    }
}

// ─── Test: a clip and a pattern note on the same tick start on the same sample ─
// Clips converted tick->sample in double math (truncated), pattern notes through
// the integer RenderClock, so a clip could start one sample before a note placed
// on the very same tick (720 ticks @ 140 BPM / 44.1 kHz is exactly sample 14175;
// the double said 14174.99...).

static int renderImpulseOnset(bool asPattern, int64_t tick, double bpm, double sampleRate,
                              const juce::File& impulseWav, int totalSamples)
{
    Timeline timeline(bpm, sampleRate);
    TrackInfo track; track.name = "T";
    if (asPattern) track.type = TrackInfo::Type::Pattern;
    const int trackId = timeline.addTrack(track);
    SampleRegion region; region.name = "Impulse"; region.label = SampleLabel::Custom;
    const int regionId = timeline.addRegion(region);

    if (asPattern)
    {
        Pattern pattern; pattern.regionId = regionId;
        pattern.length = TickTime{ tick + 960 };
        PatternNote note; note.position = TickTime{ tick }; note.duration = TickTime{ 480 };
        note.pitch = 60; note.velocity = 1.0f;
        pattern.notes.push_back(note);
        PatternBlock block; block.trackId = trackId;
        block.patternId = timeline.addPattern(pattern);
        block.position = TickTime{ 0 }; block.duration = pattern.length;
        timeline.addPatternBlock(block);
    }
    else
    {
        Clip clip; clip.trackId = trackId; clip.regionId = regionId;
        clip.position = TickTime{ tick }; clip.duration = TickTime{ 480 };
        timeline.addClip(clip);
    }

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);
    engine.rebuildAllSamplers();
    engine.prepare(sampleRate, 512);
    engine.setNonRealtime(true);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    auto out = offlineRender(engine, transport, totalSamples, 512);
    return out.getMagnitude(0, 0, totalSamples) > 0.01f ? findPeakIndex(out, 0) : -1;
}

static void testClipAndPatternNoteStartOnSameSample()
{
    std::cout << "[clip vs pattern] same tick lands on the same sample\n";
    // The two tick->sample conversions must agree everywhere, not just below.
    int clockMismatches = 0;
    for (double b : { 105.0, 120.0, 134.0, 135.0, 140.0, 142.0, 175.0, 140.00014 })
        for (double r : { 44100.0, 48000.0, 96000.0 })
            for (int64_t t = 0; t < 960 * 4000; t += 30)
                if (TickTime{ t }.toSamples(b, r)
                    != RenderClock::ppqToSample(t, static_cast<int>(r), b, AV_ROUND_ZERO))
                    ++clockMismatches;
    CHECK(clockMismatches == 0, "TickTime::toSamples matches the note clock on every tick");
    constexpr int impulseIndex = 256;   // clear of any declick fade-in
    auto tempDir = makeTempTestDir("xleth_test_clip_vs_pattern");

    struct Case { double bpm; double sr; int64_t tick; };
    const Case cases[] = {
        { 140.0, 44100.0, 720 }, { 140.0, 44100.0, 2160 }, { 140.0, 44100.0, 5520 },
        { 135.0, 48000.0, 2520 }, { 175.0, 44100.0, 360 }, { 105.0, 44100.0, 600 },
        { 140.0, 48000.0, 240 },   // control: both conversions always agreed here
    };
    for (const Case& c : cases)
    {
        auto wav = generateImpulseWav(tempDir, "impulse", c.sr, 2048, impulseIndex, 0.5f);
        const int64_t exact = RenderClock::ppqToSample(c.tick, static_cast<int>(c.sr), c.bpm, AV_ROUND_ZERO);
        const int total = static_cast<int>(exact) + 4096;
        const int clipAt = renderImpulseOnset(false, c.tick, c.bpm, c.sr, wav, total);
        const int noteAt = renderImpulseOnset(true,  c.tick, c.bpm, c.sr, wav, total);
        std::cout << "    bpm=" << c.bpm << " sr=" << c.sr << " tick=" << c.tick
                  << "  exact=" << exact << "  clip=" << (clipAt - impulseIndex)
                  << "  note=" << (noteAt - impulseIndex) << "\n";
        CHECK(clipAt == exact + impulseIndex, "clip starts on the exact sample of its tick");
        CHECK(noteAt == exact + impulseIndex, "pattern note starts on the exact sample of its tick");
    }
    tempDir.deleteRecursively();
}

// ─── Test: clip vs pattern note through latency effects, live block sizes, pitch ─
// One clip track and one pattern track carry the same impulse on the same tick.
// If the two paths agree the mix holds ONE spike; any offset shows up as two.

struct DuoResult { int first = -1; int last = -1; int latency = 0; };

static DuoResult renderClipAndNoteTogether(int64_t tick, double bpm, double sampleRate,
                                           const juce::File& impulseWav, int totalSamples,
                                           int blockSize, bool realtime, int effectOn /*0 none,1 clip,2 pattern*/)
{
    Timeline timeline(bpm, sampleRate);
    TrackInfo clipTrack; clipTrack.name = "Clip";
    TrackInfo patTrack;  patTrack.name = "Pattern"; patTrack.type = TrackInfo::Type::Pattern;
    const int clipTrackId = timeline.addTrack(clipTrack);
    const int patTrackId  = timeline.addTrack(patTrack);
    SampleRegion ra; ra.name = "A"; ra.label = SampleLabel::Custom;
    SampleRegion rb; rb.name = "B"; rb.label = SampleLabel::Custom;
    const int clipRegionId = timeline.addRegion(ra);
    const int patRegionId  = timeline.addRegion(rb);

    Clip clip; clip.trackId = clipTrackId; clip.regionId = clipRegionId;
    clip.position = TickTime{ tick }; clip.duration = TickTime{ 480 };
    timeline.addClip(clip);

    Pattern pattern; pattern.regionId = patRegionId; pattern.length = TickTime{ tick + 960 };
    PatternNote note; note.position = TickTime{ tick }; note.duration = TickTime{ 480 };
    pattern.notes.push_back(note);
    PatternBlock block; block.trackId = patTrackId; block.patternId = timeline.addPattern(pattern);
    block.position = TickTime{ 0 }; block.duration = pattern.length;
    timeline.addPatternBlock(block);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(clipRegionId, sampleId);
    engine.mapRegionToSample(patRegionId, sampleId);
    engine.rebuildAllSamplers();
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(!realtime);
    if (effectOn != 0)
    {
        const int trackId = effectOn == 1 ? clipTrackId : patTrackId;
        const int rsNode = engine.addEffect(trackId, "resonancesuppressor", 0);
        configureHighQualityResonanceSuppressor(engine, trackId, rsNode, 1, 100.0f, false, 0.0f);
        engine.prepare(sampleRate, blockSize);
        engine.setNonRealtime(!realtime);
    }

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    auto out = offlineRender(engine, transport, totalSamples, blockSize);

    DuoResult r;
    r.latency = engine.getMaxAudibleTrackLatencySamples();
    const float gate = 0.25f * out.getMagnitude(0, 0, totalSamples);
    if (gate <= 0.0f) return r;
    for (int i = 0; i < totalSamples; ++i)
        if (std::abs(out.getSample(0, i)) > gate) { if (r.first < 0) r.first = i; r.last = i; }
    return r;
}

static void testClipAndPatternNoteStayTogether()
{
    std::cout << "[clip vs pattern] latency effects, live block sizes, pitched notes\n";
    constexpr int impulseIndex = 256;
    const double bpm = 140.0, sr = 44100.0;
    const int64_t tick = 720;
    const int exact = static_cast<int>(RenderClock::ppqToSample(tick, static_cast<int>(sr), bpm, AV_ROUND_ZERO));
    auto tempDir = makeTempTestDir("xleth_test_clip_vs_pattern_duo");
    auto wav = generateImpulseWav(tempDir, "impulse", sr, 2048, impulseIndex, 0.5f);

    struct Case { const char* name; int block; bool realtime; int effectOn; };
    const Case cases[] = {
        { "offline, no effects",           512, false, 0 },
        { "live, block 480",               480, true,  0 },
        { "live, block 441",               441, true,  0 },
        { "live, block 127",               127, true,  0 },
        { "live, block 1024",             1024, true,  0 },
        { "latency effect on clip track",  512, false, 1 },
        { "latency effect on pattern trk", 512, false, 2 },
        { "live + effect on clip track",   480, true,  1 },
        { "live + effect on pattern trk",  480, true,  2 },
    };
    for (const Case& c : cases)
    {
        const DuoResult r = renderClipAndNoteTogether(tick, bpm, sr, wav, exact + 8192,
                                                      c.block, c.realtime, c.effectOn);
        std::cout << "    " << c.name << ": spike " << r.first << ".." << r.last
                  << "  expected " << (exact + impulseIndex + r.latency)
                  << "  (pdc " << r.latency << ")\n";
        CHECK(r.first == r.last, "clip and pattern note land on one sample");
        CHECK(r.first == exact + impulseIndex + r.latency, "and that sample is the tick's exact sample");
    }
    tempDir.deleteRecursively();
}

// ─── Measurement: where a pitched / stretched clip's sound actually begins ────
// The source is silence then a tone, so the tone's first loud sample marks the
// onset. Printed only when XLETH_MEASURE_ONSETS is set (the voice engines are slow).

struct ToneEdges { int rise = -999999; int fall = -999999; int step = -999999; };

static ToneEdges measureProcessedClipOnset(int pitchSemis, double stretch, int method,
                                     const juce::File& wav, double bpm, double sr, int64_t tick)
{
    Timeline timeline(bpm, sr);
    TrackInfo track; track.name = "T";
    const int trackId = timeline.addTrack(track);
    SampleRegion region; region.name = "Tone"; region.label = SampleLabel::Custom;
    const int regionId = timeline.addRegion(region);
    Clip clip; clip.trackId = trackId; clip.regionId = regionId;
    clip.position = TickTime{ tick }; clip.duration = TickTime{ 960 };
    clip.pitchOffset = pitchSemis; clip.stretchRatio = stretch;
    clip.stretchMethod = static_cast<StretchMethod>(method);
    const int clipId = timeline.addClip(clip);

    SampleBank bank;
    const int sampleId = bank.loadSample(wav, sr);
    MixEngine engine;
    engine.prepare(sr, 512);
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);
    engine.setNonRealtime(true);
    if (pitchSemis != 0 || stretch != 1.0)
    {
        engine.invalidateClipCache(clipId, "onset_measure");
        for (int i = 0; i < 10000 && !engine.isClipCacheReady(clipId); ++i)
            juce::Thread::sleep(2);
    }
    Transport transport;
    transport.setSampleRate(sr);
    transport.setBPM(bpm);
    const int exact = static_cast<int>(RenderClock::ppqToSample(tick, static_cast<int>(sr), bpm, AV_ROUND_ZERO));
    const int total = exact + 24000;
    auto out = offlineRender(engine, transport, total, 512);
    ToneEdges e;
    const float gate = 0.5f * out.getMagnitude(0, 0, total);
    if (gate < 0.01f) return e;
    for (int i = 0; i < total; ++i)
        if (std::abs(out.getSample(0, i)) > gate) { if (e.rise == -999999) e.rise = i - exact; e.fall = i - exact; }
    // Mid-tone loudness step (source sample 8192): where a one-period RMS crosses
    // halfway between the quiet and loud levels. Unlike the attack, this sits in
    // steady voiced sound, so it reads an engine's delay rather than its attack.
    const auto rms = [&](int centre, int half) {
        double acc = 0.0; int n = 0;
        for (int i = std::max(0, centre - half); i < std::min(total, centre + half); ++i)
        { const double v = out.getSample(0, i); acc += v * v; ++n; }
        return n > 0 ? std::sqrt(acc / n) : 0.0;
    };
    const double lo = rms(exact + static_cast<int>(6000 * stretch), 400);
    const double hi = rms(exact + static_cast<int>(11000 * stretch), 400);
    const double mid = 0.5 * (lo + hi);
    for (int i = exact + static_cast<int>(6000 * stretch); i < exact + static_cast<int>(11000 * stretch); ++i)
        if (rms(i, 100) > mid) { e.step = i - exact; break; }
    return e;
}

static void measureProcessedClipOnsets()
{
    std::cout << "[measure] onset of pitched / stretched clips (samples after the clip's tick)\n";
    const double bpm = 140.0, sr = 44100.0;
    constexpr int lead = 4096;
    auto tempDir = makeTempTestDir("xleth_measure_onsets");
    juce::AudioBuffer<float> buf(1, 22050);
    buf.clear();
    constexpr int toneEnd = 12288;   // tone occupies [lead, toneEnd)
    for (int i = lead; i < toneEnd; ++i)   // 220 Hz voice-like tone (3 harmonics)
    {
        const double ph = 2.0 * juce::MathConstants<double>::pi * 220.0 * (i - lead) / sr;
        const double amp = i < 8192 ? 0.4 : 1.0;
        buf.setSample(0, i, static_cast<float>(amp * (0.3 * std::sin(ph) + 0.15 * std::sin(2 * ph) + 0.08 * std::sin(3 * ph))));
    }
    juce::File wav = tempDir.getChildFile("tone.wav");
    {
        juce::WavAudioFormat fmt;
        auto os = std::unique_ptr<juce::FileOutputStream>(wav.createOutputStream());
        std::unique_ptr<juce::AudioFormatWriter> w(fmt.createWriterFor(os.get(), sr, 1, 16, {}, 0));
        os.release();
        w->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }
    // rise/fall = first/last loud sample. A pure delay moves both the same way;
    // a soft attack moves them in opposite directions. Shown as error vs where
    // the plain clip puts them (scaled by the stretch ratio).
    const ToneEdges base = measureProcessedClipOnset(0, 1.0, 0, wav, bpm, sr, 720);
    std::cout << "    plain clip: rise " << base.rise << " fall " << base.fall << " step " << base.step << "\n";
    {
        // Always on: WSOLA used to play every attack one hop (512 samples) late
        // and drift up to ~1200 samples on pitched clips.
        const ToneEdges w = measureProcessedClipOnset(3, 1.0, 3, wav, bpm, sr, 720);
        CHECK(std::abs(w.step - base.step) <= 128, "WSOLA +3 st keeps a mid-clip event within 3 ms, off by "
              << (w.step - base.step));
    }
    // The full table is slow (voice engines); print it only on request.
    if (std::getenv("XLETH_MEASURE_ONSETS") == nullptr) { tempDir.deleteRecursively(); return; }
    const char* names[] = { "", "PSOLA", "Rubber", "WSOLA", "PhaseVoc", "WORLD",
                            "XlethMono", "XlethSpeech", "XlethMono+", "XlethSpeech+",
                            "XlethHybrid", "XlethSpectral", "XlethHybrid+", "XlethSpectral+" };
    struct P { int pitch; double stretch; };
    for (int m : { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 })
    {
        std::ostringstream line;
        line << "    ONSET " << names[m] << ":";
        for (const P& q : { P{ 3, 1.0 }, P{ -5, 1.0 }, P{ 12, 1.0 }, P{ 0, 1.25 }, P{ 0, 0.8 }, P{ 4, 1.25 } })
        {
            const ToneEdges e = measureProcessedClipOnset(q.pitch, q.stretch, m, wav, bpm, sr, 720);
            line << "  [p" << q.pitch << " x" << q.stretch << "] rise "
                 << e.rise - static_cast<int>(std::lround(base.rise * q.stretch)) << " fall "
                 << e.fall - static_cast<int>(std::lround(base.fall * q.stretch)) << " step "
                 << e.step - static_cast<int>(std::lround(base.step * q.stretch));
        }
        std::cout << line.str() << "\n";
    }
    tempDir.deleteRecursively();
}

// ─── main ────────────────────────────────────────────────────────────────────

static void testTrackPdcTwoTrackImpulseAlignment()
{
    std::cout << "[PDC 1] Two-track impulse alignment\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int renderSamples = 4096;
    constexpr int expectedLatency = 1024;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    const int dryTrackId = timeline.addTrack(dryTrack);
    const int wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    const int dryRegionId = timeline.addRegion(dryRegion);
    const int wetRegionId = timeline.addRegion(wetRegion);

    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(0.0); dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);

    auto tempDir = makeTempTestDir("xleth_test_pdc_two_track");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.25f);
    CHECK(impulseWav.existsAsFile(), "impulse WAV generated");

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "impulse sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "RS effect added to wet track");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == expectedLatency,
          "wet track should report Normal-quality RS latency");
    CHECK(engine.getTrackCompensationDelaySamples(dryTrackId) == expectedLatency,
          "dry track should receive full compensation delay");
    CHECK(engine.getTrackCompensationDelaySamples(wetTrackId) == 0,
          "wet track should not need extra compensation");
    CHECK(engine.getMaxAudibleTrackLatencySamples() == expectedLatency,
          "max audible track latency should match the wet track");

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    juce::AudioBuffer<float> firstBlock(2, blockSize);
    firstBlock.clear();
    transport.seekToSample(0);
    transport.play();
    engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
    engine.processBlock(firstBlock, blockSize, transport);
    transport.pause();

    CHECK(engine.getTrackPeakL(dryTrackId) > 0.1f,
          "pre-compensation dry-track meter should react in the first block");
    CHECK(firstBlock.getMagnitude(0, 0, blockSize) < 1.0e-4f,
          "summed audio should remain silent before compensated alignment arrives");

    auto output = offlineRender(engine, transport, renderSamples, blockSize);
    CHECK(allSamplesFinite(output), "two-track PDC render should stay finite");
    CHECK(findPeakIndex(output, 0) == expectedLatency + impulseIndex,
          "two-track impulses should align at the RS latency point");
    CHECK(maxAbsInRange(output, 0, 0, expectedLatency + impulseIndex) < 1.0e-4f,
          "no pre-alignment impulse should leak before compensated sync");

    tempDir.deleteRecursively();
}

static void testTrackPdcMultiLatencyAlignment()
{
    std::cout << "[PDC 2] Multi-latency alignment\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int renderSamples = 4096;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    TrackInfo track0; track0.name = "Zero";
    TrackInfo track1; track1.name = "Lookahead";
    TrackInfo track2; track2.name = "Resonance";
    const int track0Id = timeline.addTrack(track0);
    const int track1Id = timeline.addTrack(track1);
    const int track2Id = timeline.addTrack(track2);

    SampleRegion region0; region0.name = "Impulse0"; region0.label = SampleLabel::Custom;
    SampleRegion region1; region1.name = "Impulse1"; region1.label = SampleLabel::Custom;
    SampleRegion region2; region2.name = "Impulse2"; region2.label = SampleLabel::Custom;
    const int region0Id = timeline.addRegion(region0);
    const int region1Id = timeline.addRegion(region1);
    const int region2Id = timeline.addRegion(region2);

    Clip clip0; clip0.trackId = track0Id; clip0.regionId = region0Id;
    clip0.position = TickTime::fromBeats(0.0); clip0.duration = TickTime::fromBeats(1.0);
    Clip clip1 = clip0; clip1.trackId = track1Id; clip1.regionId = region1Id;
    Clip clip2 = clip0; clip2.trackId = track2Id; clip2.regionId = region2Id;
    timeline.addClip(clip0);
    timeline.addClip(clip1);
    timeline.addClip(clip2);

    auto tempDir = makeTempTestDir("xleth_test_pdc_multi");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.25f);
    CHECK(impulseWav.existsAsFile(), "multi-latency impulse WAV generated");

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "multi-latency impulse sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(region0Id, sampleId);
    engine.mapRegionToSample(region1Id, sampleId);
    engine.mapRegionToSample(region2Id, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int compNode = engine.addEffect(track1Id, "compressor", 0);
    CHECK(compNode >= 0, "compressor effect added");
    CHECK(engine.setEffectParameter(track1Id, compNode, "threshold", 0.0f),
          "compressor threshold should be settable");
    CHECK(engine.setEffectParameter(track1Id, compNode, "ratio", 1.0f),
          "compressor ratio should be settable");
    CHECK(engine.setEffectParameter(track1Id, compNode, "mix", 100.0f),
          "compressor mix should be settable");
    CHECK(engine.setEffectParameter(track1Id, compNode, "lookahead", 5.0f),
          "compressor lookahead should be settable");

    const int rsNode = engine.addEffect(track2Id, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "RS effect added to third track");
    configureHighQualityResonanceSuppressor(engine, track2Id, rsNode, 1, 100.0f, false, 0.0f);

    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    CHECK(engine.getTrackInsertLatencySamples(track0Id) == 0,
          "dry track should report zero insert latency");
    CHECK(engine.getTrackInsertLatencySamples(track1Id) == 256,
          "compressor lookahead should report 256 samples at 51.2 kHz");
    CHECK(engine.getTrackInsertLatencySamples(track2Id) == 1024,
          "RS track should report 1024 samples");
    CHECK(engine.getTrackCompensationDelaySamples(track0Id) == 1024,
          "zero-latency track should be delayed to the max path");
    CHECK(engine.getTrackCompensationDelaySamples(track1Id) == 768,
          "256-sample track should be delayed by the remaining 768 samples");
    CHECK(engine.getTrackCompensationDelaySamples(track2Id) == 0,
          "max-latency track should not receive extra delay");

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    auto output = offlineRender(engine, transport, renderSamples, blockSize);

    CHECK(allSamplesFinite(output), "multi-latency render should stay finite");
    CHECK(findPeakIndex(output, 0) == 1024 + impulseIndex,
          "all three latency paths should align to the max 1024-sample point");
    CHECK(maxAbsInRange(output, 0, 0, 1024 + impulseIndex) < 1.0e-4f,
          "no earlier impulse should remain after compensation");

    tempDir.deleteRecursively();
}

static void testTrackPdcSilenceGapResumeRetainsDelayTargets()
{
    std::cout << "[PDC 2b] Silence-gap resume keeps real delay targets\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int clipDurationSamples = 2048;
    constexpr int secondClipStart = 8192;
    constexpr int impulseIndex = 128;
    constexpr int maxLatency = 1024;
    constexpr int midLatency = 256;

    Timeline timeline(bpm, sampleRate);
    TrackInfo zeroTrack; zeroTrack.name = "ZeroLatency";
    TrackInfo midTrack; midTrack.name = "MidLatency";
    TrackInfo maxTrack; maxTrack.name = "MaxLatency";
    const int zeroTrackId = timeline.addTrack(zeroTrack);
    const int midTrackId = timeline.addTrack(midTrack);
    const int maxTrackId = timeline.addTrack(maxTrack);

    SampleRegion zeroRegion; zeroRegion.name = "ZeroImpulse"; zeroRegion.label = SampleLabel::Custom;
    SampleRegion midRegion; midRegion.name = "MidImpulse"; midRegion.label = SampleLabel::Custom;
    SampleRegion maxRegion; maxRegion.name = "MaxImpulse"; maxRegion.label = SampleLabel::Custom;
    const int zeroRegionId = timeline.addRegion(zeroRegion);
    const int midRegionId = timeline.addRegion(midRegion);
    const int maxRegionId = timeline.addRegion(maxRegion);

    auto addClip = [&](int trackId, int regionId, int64_t startSample)
    {
        Clip clip;
        clip.trackId = trackId;
        clip.regionId = regionId;
        clip.position = TickTime::fromBeats(sampleToBeats(startSample, sampleRate, bpm));
        clip.duration = TickTime::fromBeats(sampleToBeats(clipDurationSamples, sampleRate, bpm));
        timeline.addClip(clip);
    };

    for (const int startSample : {0, secondClipStart})
    {
        addClip(zeroTrackId, zeroRegionId, startSample);
        addClip(midTrackId, midRegionId, startSample);
        addClip(maxTrackId, maxRegionId, startSample);
    }

    auto tempDir = makeTempTestDir("xleth_test_pdc_silence_gap");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate,
                                         clipDurationSamples, impulseIndex, 0.25f);
    CHECK(impulseWav.existsAsFile(), "silence-gap impulse WAV generated");

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "silence-gap impulse sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(zeroRegionId, sampleId);
    engine.mapRegionToSample(midRegionId, sampleId);
    engine.mapRegionToSample(maxRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int compNode = engine.addEffect(midTrackId, "compressor", 0);
    CHECK(compNode >= 0, "silence-gap compressor effect added");
    CHECK(engine.setEffectParameter(midTrackId, compNode, "threshold", 0.0f),
          "silence-gap compressor threshold should be settable");
    CHECK(engine.setEffectParameter(midTrackId, compNode, "ratio", 1.0f),
          "silence-gap compressor ratio should be settable");
    CHECK(engine.setEffectParameter(midTrackId, compNode, "mix", 100.0f),
          "silence-gap compressor mix should be settable");
    CHECK(engine.setEffectParameter(midTrackId, compNode, "lookahead", 5.0f),
          "silence-gap compressor lookahead should be settable");

    const int rsNode = engine.addEffect(maxTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "silence-gap RS effect added");
    configureHighQualityResonanceSuppressor(engine, maxTrackId, rsNode, 1,
                                            100.0f, false, 0.0f);

    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    CHECK(engine.getTrackInsertLatencySamples(zeroTrackId) == 0,
          "zero track starts with zero insert latency");
    CHECK(engine.getTrackInsertLatencySamples(midTrackId) == midLatency,
          "mid track reports compressor lookahead latency");
    CHECK(engine.getTrackInsertLatencySamples(maxTrackId) == maxLatency,
          "max track reports RS latency");
    CHECK(engine.getTrackCompensationDelaySamples(zeroTrackId) == maxLatency,
          "zero track receives max compensation before render");
    CHECK(engine.getTrackCompensationDelaySamples(midTrackId) == maxLatency - midLatency,
          "mid track receives remaining compensation before render");
    CHECK(engine.getTrackCompensationDelaySamples(maxTrackId) == 0,
          "max-latency track receives no extra compensation before render");

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    constexpr int renderSamples = secondClipStart + maxLatency + blockSize * 3;
    PdcTapPeakCollector tap({zeroTrackId, midTrackId, maxTrackId},
                            secondClipStart,
                            secondClipStart + maxLatency + blockSize * 2);
    engine.setDiagnosticTapSink(&tap);
    auto output = offlineRender(engine, transport, renderSamples, blockSize);
    engine.setDiagnosticTapSink(nullptr);

    CHECK(allSamplesFinite(output), "silence-gap PDC render should stay finite");

    const auto* zeroStats = tap.statsFor(zeroTrackId);
    const auto* midStats = tap.statsFor(midTrackId);
    const auto* maxStats = tap.statsFor(maxTrackId);

    CHECK(zeroStats != nullptr && zeroStats->pre.seen && zeroStats->post.seen,
          "zero track pre/post PDC taps should be captured after resume");
    CHECK(midStats != nullptr && midStats->pre.seen && midStats->post.seen,
          "mid track pre/post PDC taps should be captured after resume");
    CHECK(maxStats != nullptr && maxStats->pre.seen && maxStats->post.seen,
          "max track pre/post PDC taps should be captured after resume");

    if (zeroStats != nullptr && zeroStats->pre.seen && zeroStats->post.seen)
    {
        CHECK(zeroStats->post.compensationDelaySamples == maxLatency,
              "zero track tap should report max compensation after resume");
        CHECK(zeroStats->post.peakSample - zeroStats->pre.peakSample == maxLatency,
              "zero track real post-PDC buffer should lag pre-PDC by max compensation after resume");
    }

    if (midStats != nullptr && midStats->pre.seen && midStats->post.seen)
    {
        CHECK(midStats->post.compensationDelaySamples == maxLatency - midLatency,
              "mid track tap should report remaining compensation after resume");
        CHECK(midStats->post.peakSample - midStats->pre.peakSample == maxLatency - midLatency,
              "mid track real post-PDC buffer should lag pre-PDC by remaining compensation after resume");
    }

    if (maxStats != nullptr && maxStats->pre.seen && maxStats->post.seen)
    {
        CHECK(maxStats->post.compensationDelaySamples == 0,
              "max-latency track tap should report zero compensation after resume");
        CHECK(maxStats->post.peakSample == maxStats->pre.peakSample,
              "max-latency track real post-PDC buffer should stay at zero added delay after resume");
    }

    tempDir.deleteRecursively();
}

static void testTrackPdcBypassRecalculation()
{
    std::cout << "[PDC 3] Bypass recalculation\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    const int dryTrackId = timeline.addTrack(dryTrack);
    const int wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    const int dryRegionId = timeline.addRegion(dryRegion);
    const int wetRegionId = timeline.addRegion(wetRegion);

    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(0.0); dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);

    auto tempDir = makeTempTestDir("xleth_test_pdc_bypass");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.25f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "bypass impulse sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "RS effect added for bypass test");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    auto compensated = offlineRender(engine, transport, 4096, blockSize);
    CHECK(findPeakIndex(compensated, 0) == 1024 + impulseIndex,
          "pre-bypass render should align at the RS latency");

    CHECK(engine.setEffectBypass(wetTrackId, rsNode, true),
          "RS bypass should be settable");
    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == 0,
          "bypassed RS should report zero latency");
    CHECK(engine.getTrackCompensationDelaySamples(dryTrackId) == 0,
          "dry track compensation should clear after bypass");

    auto bypassed = offlineRender(engine, transport, 2048, blockSize);
    CHECK(allSamplesFinite(bypassed), "bypass render should stay finite");
    CHECK(findPeakIndex(bypassed, 0) == impulseIndex,
          "bypassed latency path should realign to the clip's original impulse offset");
    CHECK(maxAbsInRange(bypassed, 0, 1000, 400) < 1.0e-4f,
          "no stale compensated impulse should remain at the old latency point");

    tempDir.deleteRecursively();
}

static void testTrackPdcResonanceMixZeroAndQualityLatencyChange()
{
    std::cout << "[PDC 4] Resonance mix=0 and quality latency change\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    const int dryTrackId = timeline.addTrack(dryTrack);
    const int wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    const int dryRegionId = timeline.addRegion(dryRegion);
    const int wetRegionId = timeline.addRegion(wetRegion);

    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(0.0); dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);

    auto tempDir = makeTempTestDir("xleth_test_pdc_mix_zero");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.25f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "mix-zero impulse sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "RS effect added for mix-zero test");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == 1024,
          "wet RS path should start at 1024 samples");
    CHECK(engine.getTrackCompensationDelaySamples(dryTrackId) == 1024,
          "dry track should initially compensate to 1024 samples");

    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "mix", 0.0f),
          "RS mix should accept 0%");
    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "delta", 0.0f),
          "RS delta should remain off for true dry");
    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == 0,
          "RS mix=0 with delta off should report zero latency");
    CHECK(engine.getTrackCompensationDelaySamples(dryTrackId) == 0,
          "dry track compensation should clear when RS is true dry");

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    auto dryAligned = offlineRender(engine, transport, 2048, blockSize);
    CHECK(findPeakIndex(dryAligned, 0) == impulseIndex,
          "mix=0 render should align immediately to the clip's original impulse offset");

    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "mix", 100.0f),
          "RS mix should restore to wet");
    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "quality", 2.0f),
          "RS quality should accept High");
    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == 2048,
          "RS High quality should report 2048 samples");
    CHECK(engine.getTrackCompensationDelaySamples(dryTrackId) == 2048,
          "dry track compensation should retarget to the new max latency");

    auto highQualityAligned = offlineRender(engine, transport, 6144, blockSize);
    CHECK(allSamplesFinite(highQualityAligned), "high-quality RS render should stay finite");
    CHECK(findPeakIndex(highQualityAligned, 0) == 2048 + impulseIndex,
          "quality change should move the aligned impulse to 2048 samples");

    tempDir.deleteRecursively();
}

static void testTrackPdcRawLivePlaybackProjectStart()
{
    std::cout << "[PDC 5] Raw live playback from project start\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    int dryTrackId = 0, wetTrackId = 0, dryRegionId = 0, wetRegionId = 0;
    addTwoTrackImpulseClips(timeline, 0, sampleRate, bpm,
                            dryTrackId, wetTrackId, dryRegionId, wetRegionId);

    auto tempDir = makeTempTestDir("xleth_test_pdc_live_start");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096,
                                         impulseIndex, 0.25f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "live-start sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "live-start RS effect added");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1,
                                            100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    const int64_t presentationLatency =
        getLivePresentationLatencyForDiagnostics(engine);
    CHECK(presentationLatency == 1024,
          "live presentation latency should include max track latency only");

    auto preview = renderRawLivePreview(engine, transport, 0, 2048,
                                        sampleRate, bpm, blockSize);
    CHECK(findPeakIndex(preview, 0) == presentationLatency + impulseIndex,
          "raw live playback should not hide PDC lead-in at project start");

    tempDir.deleteRecursively();
}

static void testTrackPdcRawLivePlaybackMidProject()
{
    std::cout << "[PDC 6] Raw live playback from mid-project\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;
    const int64_t beatSamples = static_cast<int64_t>((60.0 / bpm) * sampleRate);

    Timeline timeline(bpm, sampleRate);
    int dryTrackId = 0, wetTrackId = 0, dryRegionId = 0, wetRegionId = 0;
    addTwoTrackImpulseClips(timeline, beatSamples, sampleRate, bpm,
                            dryTrackId, wetTrackId, dryRegionId, wetRegionId);

    auto tempDir = makeTempTestDir("xleth_test_pdc_live_mid");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096,
                                         impulseIndex, 0.25f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "live-mid sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "live-mid RS effect added");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1,
                                            100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    const int64_t presentationLatency =
        getLivePresentationLatencyForDiagnostics(engine);
    CHECK(presentationLatency == 1024,
          "mid-project live presentation latency should include max track latency only");

    auto preview = renderRawLivePreview(engine, transport, beatSamples,
                                        2048, sampleRate, bpm, blockSize);
    CHECK(findPeakIndex(preview, 0) == presentationLatency + impulseIndex,
          "raw live playback should not internally preroll before the requested sample");

    tempDir.deleteRecursively();
}

static void verifyTrackPdcExportTrimProjectStart(const juce::File& impulseWav,
                                                 double sampleRate,
                                                 double bpm,
                                                 int blockSize,
                                                 int impulseIndex)
{
    Timeline timeline(bpm, sampleRate);
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    const int dryTrackId = timeline.addTrack(dryTrack);
    const int wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    const int dryRegionId = timeline.addRegion(dryRegion);
    const int wetRegionId = timeline.addRegion(wetRegion);

    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(0.0); dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "project-start sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "project-start RS effect added");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    auto trimmed = renderTrimmedRange(engine, transport, 0, 2048, sampleRate, bpm, blockSize);
    CHECK(trimmed.getNumSamples() == 2048, "project-start trimmed render should preserve requested duration");
    CHECK(findPeakIndex(trimmed, 0) == impulseIndex,
          "project-start trimmed export should begin at the requested musical time");
}

static void verifyTrackPdcExportTrimMidProject(const juce::File& impulseWav,
                                               double sampleRate,
                                               double bpm,
                                               int blockSize,
                                               int impulseIndex)
{
    const int64_t beatSamples = static_cast<int64_t>((60.0 / bpm) * sampleRate);
    Timeline timeline(bpm, sampleRate);
    TrackInfo dryTrack; dryTrack.name = "Dry";
    TrackInfo wetTrack; wetTrack.name = "Wet";
    const int dryTrackId = timeline.addTrack(dryTrack);
    const int wetTrackId = timeline.addTrack(wetTrack);

    SampleRegion dryRegion; dryRegion.name = "DryImpulse"; dryRegion.label = SampleLabel::Custom;
    SampleRegion wetRegion; wetRegion.name = "WetImpulse"; wetRegion.label = SampleLabel::Custom;
    const int dryRegionId = timeline.addRegion(dryRegion);
    const int wetRegionId = timeline.addRegion(wetRegion);

    const double startBeat = sampleToBeats(beatSamples, sampleRate, bpm);
    Clip dryClip; dryClip.trackId = dryTrackId; dryClip.regionId = dryRegionId;
    dryClip.position = TickTime::fromBeats(startBeat); dryClip.duration = TickTime::fromBeats(1.0);
    Clip wetClip = dryClip; wetClip.trackId = wetTrackId; wetClip.regionId = wetRegionId;
    timeline.addClip(dryClip);
    timeline.addClip(wetClip);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "mid-project sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "mid-project RS effect added");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    auto trimmed = renderTrimmedRange(engine, transport, beatSamples, beatSamples + 2048,
                                      sampleRate, bpm, blockSize);
    CHECK(trimmed.getNumSamples() == 2048, "mid-project trimmed render should preserve requested duration");
    CHECK(findPeakIndex(trimmed, 0) == impulseIndex,
          "mid-project trimmed export should discard preroll and start on the requested beat");
}

static void verifyTrackPdcExportTrimNoPdc(const juce::File& impulseWav,
                                          double sampleRate,
                                          double bpm,
                                          int blockSize,
                                          int impulseIndex)
{
    Timeline timeline(bpm, sampleRate);
    TrackInfo track; track.name = "Dry";
    const int trackId = timeline.addTrack(track);

    SampleRegion region; region.name = "DryImpulse"; region.label = SampleLabel::Custom;
    const int regionId = timeline.addRegion(region);

    Clip clip; clip.trackId = trackId; clip.regionId = regionId;
    clip.position = TickTime::fromBeats(0.0); clip.duration = TickTime::fromBeats(1.0);
    timeline.addClip(clip);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "no-PDC sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const auto latencySnapshot = engine.getLatencyCompensationSnapshot();
    CHECK(latencySnapshot.maxAudibleTrackLatencySamples == 0,
          "no-PDC case should report zero track latency");
    CHECK(latencySnapshot.masterInsertLatencySamples == 0,
          "no-PDC case should report zero master latency");

    Transport transport;
    auto trimmed = renderTrimmedRange(engine, transport, 0, 1024, sampleRate, bpm, blockSize);
    CHECK(trimmed.getNumSamples() == 1024, "no-PDC trimmed render should preserve requested duration");
    CHECK(findPeakIndex(trimmed, 0) == impulseIndex,
          "no-PDC trimmed export should preserve the original musical start without added delay");
}

static void verifyTrackPdcExportTrimMasterLatency(const juce::File& impulseWav,
                                                  double sampleRate,
                                                  double bpm,
                                                  int blockSize,
                                                  int impulseIndex)
{
    Timeline timeline(bpm, sampleRate);
    TrackInfo track; track.name = "Dry";
    const int trackId = timeline.addTrack(track);

    SampleRegion region; region.name = "DryImpulse"; region.label = SampleLabel::Custom;
    const int regionId = timeline.addRegion(region);

    Clip clip; clip.trackId = trackId; clip.regionId = regionId;
    clip.position = TickTime::fromBeats(0.0); clip.duration = TickTime::fromBeats(1.0);
    timeline.addClip(clip);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "master-latency sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int masterRsNode = engine.addMasterEffect("resonancesuppressor", 0);
    CHECK(masterRsNode >= 0, "master RS effect added");
    CHECK(engine.setMasterEffectParameter(masterRsNode, "processing_mode", 1.0f),
          "master RS should switch to High Quality");
    CHECK(engine.setMasterEffectParameter(masterRsNode, "quality", 1.0f),
          "master RS quality should be settable");
    CHECK(engine.setMasterEffectParameter(masterRsNode, "depth", 0.0f),
          "master RS depth should be settable");
    CHECK(engine.setMasterEffectParameter(masterRsNode, "mix", 100.0f),
          "master RS mix should be settable");
    CHECK(engine.setMasterEffectParameter(masterRsNode, "delta", 0.0f),
          "master RS delta should be settable");
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const auto latencySnapshot = engine.getLatencyCompensationSnapshot();
    CHECK(latencySnapshot.maxAudibleTrackLatencySamples == 0,
          "master-only latency case should not add live track-to-track compensation");
    CHECK(latencySnapshot.masterInsertLatencySamples == 1024,
          "master RS should contribute trim-only export latency");

    Transport transport;
    auto trimmed = renderTrimmedRange(engine, transport, 0, 2048, sampleRate, bpm, blockSize);
    CHECK(trimmed.getNumSamples() == 2048, "master-latency trimmed render should preserve requested duration");
    CHECK(findPeakIndex(trimmed, 0) == impulseIndex,
          "master-latency trimmed export should remove master lead-in");
}

static void testTrackPdcExportTrimVariants()
{
    std::cout << "[PDC 7] Export trim variants\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    auto tempDir = makeTempTestDir("xleth_test_pdc_export");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.25f);
    CHECK(impulseWav.existsAsFile(), "export-trim impulse WAV generated");

    verifyTrackPdcExportTrimProjectStart(impulseWav, sampleRate, bpm, blockSize, impulseIndex);
    verifyTrackPdcExportTrimMidProject(impulseWav, sampleRate, bpm, blockSize, impulseIndex);
    verifyTrackPdcExportTrimNoPdc(impulseWav, sampleRate, bpm, blockSize, impulseIndex);
    verifyTrackPdcExportTrimMasterLatency(impulseWav, sampleRate, bpm, blockSize, impulseIndex);

    tempDir.deleteRecursively();
}

static void testTrackPdcTopologySafety()
{
    std::cout << "[PDC 8] Track/plugin topology safety\n";

    const double bpm = 120.0;
    const double sampleRate = 51200.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    TrackInfo trackA; trackA.name = "TrackA";
    TrackInfo trackB; trackB.name = "TrackB";
    TrackInfo trackC; trackC.name = "TrackC";
    const int trackAId = timeline.addTrack(trackA);
    const int trackBId = timeline.addTrack(trackB);
    const int trackCId = timeline.addTrack(trackC);

    SampleRegion regionA; regionA.name = "RegionA"; regionA.label = SampleLabel::Custom;
    SampleRegion regionB; regionB.name = "RegionB"; regionB.label = SampleLabel::Custom;
    SampleRegion regionC; regionC.name = "RegionC"; regionC.label = SampleLabel::Custom;
    const int regionAId = timeline.addRegion(regionA);
    const int regionBId = timeline.addRegion(regionB);
    const int regionCId = timeline.addRegion(regionC);

    Clip clipA; clipA.trackId = trackAId; clipA.regionId = regionAId;
    clipA.position = TickTime::fromBeats(0.0); clipA.duration = TickTime::fromBeats(1.0);
    Clip clipB = clipA; clipB.trackId = trackBId; clipB.regionId = regionBId;
    Clip clipC = clipA; clipC.trackId = trackCId; clipC.regionId = regionCId;
    timeline.addClip(clipA);
    timeline.addClip(clipB);
    timeline.addClip(clipC);

    auto tempDir = makeTempTestDir("xleth_test_pdc_topology");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 4096, impulseIndex, 0.2f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "topology sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(regionAId, sampleId);
    engine.mapRegionToSample(regionBId, sampleId);
    engine.mapRegionToSample(regionCId, sampleId);
    engine.syncTrackSlotsFromTimeline(false);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    const int rsNode = engine.addEffect(trackCId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "topology RS effect added");
    configureHighQualityResonanceSuppressor(engine, trackCId, rsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);

    auto initial = offlineRender(engine, transport, 4096, blockSize);
    CHECK(allSamplesFinite(initial), "initial topology render should stay finite");

    CHECK(engine.removeEffect(trackCId, rsNode), "existing effect should remove cleanly");
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    CHECK(timeline.removeTrack(trackAId), "track A should remove cleanly");
    engine.destroyEffectChain(trackAId);
    engine.syncTrackSlotsFromTimeline(false);

    auto afterRemoval = offlineRender(engine, transport, 4096, blockSize);
    CHECK(allSamplesFinite(afterRemoval), "render after track removal and slot remap should stay finite");

    TrackInfo trackD; trackD.name = "TrackD";
    const int trackDId = timeline.addTrack(trackD);
    SampleRegion regionD; regionD.name = "RegionD"; regionD.label = SampleLabel::Custom;
    const int regionDId = timeline.addRegion(regionD);
    Clip clipD; clipD.trackId = trackDId; clipD.regionId = regionDId;
    clipD.position = TickTime::fromBeats(0.0); clipD.duration = TickTime::fromBeats(1.0);
    timeline.addClip(clipD);
    engine.mapRegionToSample(regionDId, sampleId);
    engine.syncTrackSlotsFromTimeline(false);

    const int newRsNode = engine.addEffect(trackDId, "resonancesuppressor", 0);
    CHECK(newRsNode >= 0, "effect should add cleanly after slot remap");
    configureHighQualityResonanceSuppressor(engine, trackDId, newRsNode, 1, 100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(true);

    auto afterAdd = offlineRender(engine, transport, 4096, blockSize);
    CHECK(allSamplesFinite(afterAdd), "render after track add and plugin add should stay finite");

    tempDir.deleteRecursively();
}

static bool processRealtimeDiagnosticBlocks(MixEngine& engine, Transport& transport,
                                            int blockSize, int numBlocks)
{
    bool finite = true;
    for (int block = 0; block < numBlocks; ++block)
    {
        juce::AudioBuffer<float> buffer(2, blockSize);
        buffer.clear();
        engine.refreshTimelineSnapshot();   // the bridge publishes after every edit
        engine.processBlock(buffer, blockSize, transport);
        finite = finite && allSamplesFinite(buffer);
        transport.advance(blockSize);
    }
    return finite;
}

static void testRealtimeDiagnosticsAndResonanceSuppressorSafety()
{
    std::cout << "[RT 1] Realtime diagnostics and RS High Quality stability\n";

#ifdef _WIN32
    // Mix at the priority JUCE gives the real audio thread. A normal thread is easily
    // pushed off its core by the helpers, which overran the deadline below.
    DWORD mmcssTask = 0;
    const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTask);
    if (mmcss != nullptr)
        AvSetMmThreadPriority(mmcss, AVRT_PRIORITY_NORMAL);
#endif

    const double bpm = 120.0;
    const double sampleRate = 48000.0;
    constexpr int blockSize = 512;
    constexpr int impulseIndex = 128;

    Timeline timeline(bpm, sampleRate);
    int dryTrackId = 0, wetTrackId = 0, dryRegionId = 0, wetRegionId = 0;
    addTwoTrackImpulseClips(timeline, 0, sampleRate, bpm,
                            dryTrackId, wetTrackId, dryRegionId, wetRegionId);

    auto tempDir = makeTempTestDir("xleth_test_rt_diag");
    auto impulseWav = generateImpulseWav(tempDir, "impulse", sampleRate, 8192,
                                         impulseIndex, 0.25f);

    SampleBank bank;
    const int sampleId = bank.loadSample(impulseWav, sampleRate);
    CHECK(sampleId >= 0, "realtime diagnostic sample loaded");

    MixEngine engine;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(dryRegionId, sampleId);
    engine.mapRegionToSample(wetRegionId, sampleId);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(false);

    const int rsNode = engine.addEffect(wetTrackId, "resonancesuppressor", 0);
    CHECK(rsNode >= 0, "realtime diagnostic RS effect added");
    configureHighQualityResonanceSuppressor(engine, wetTrackId, rsNode, 2,
                                            100.0f, false, 0.0f);
    engine.prepare(sampleRate, blockSize);
    engine.setNonRealtime(false);

    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    transport.play();

    engine.setRealtimeDiagnosticsEnabled(true);

    // Establish the initial latency target before measuring steady-state churn.
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 1),
          "realtime warmup block should stay finite");

    engine.resetRealtimeDiagnostics();
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 48),
          "realtime diagnostic output should stay finite");

    auto snapshot = engine.getRealtimeDiagnosticsSnapshot();
    std::cout << std::fixed << std::setprecision(3)
              << "  [RT budget] block=" << snapshot.lastBlockSize
              << " deadlineMs=" << snapshot.lastDeadlineMs
              << " maxProcessMs=" << snapshot.maxProcessBlockMs
              << " maxRatio=" << snapshot.maxProcessBlockRatio
              << " maxPluginMs=" << snapshot.maxPluginMs
              << " rsWolaMaxMs=" << snapshot.maxResonanceSuppressorWolaMs
              << " pdcMaxMs=" << snapshot.maxPdcDelayMs
              << " diagnosis=" << snapshot.diagnosis << "\n";

    CHECK(snapshot.blockCount == 48, "diagnostics should count measured realtime blocks");
    CHECK(snapshot.chainLockMissCount == 0, "realtime chain lock should not miss without contention");
    CHECK(snapshot.pdcRetargetCount == 0, "PDC target should stay stable after warmup");

    // Per-plugin telemetry (plugin calls, RS WOLA sections) is recorded only
    // when a track's chain runs on the callback thread. With audio helper
    // threads on, a helper may take the chain in any block, and for a short
    // run of blocks in all of them, so those counts can be 0. What IS
    // guaranteed then is per-chain: the chain was processed (it was timed)
    // and never skipped. ctest runs both: "test_mix" with helpers off (the
    // exact counts) and "test_mix_parallel" with them on (the guarantees).
    const bool helperThreads = xleth::hw::audioWorkerThreads() > 0;
    const auto chainRan = [](const MixEngine::RealtimeDiagnosticsSnapshot& s) {
        return s.maxTrackChainMs > 0.0 && s.trackChainSkippedCount == 0;
    };

    CHECK(helperThreads ? chainRan(snapshot) : snapshot.resonanceSuppressorWolaCallCount > 0,
          "RS High Quality WOLA should be timed in realtime diagnostics");
    CHECK(snapshot.resonanceSuppressorAudioThreadReprepareCount == 0,
          "RS High Quality should not reprepare on the audio thread");
    CHECK(snapshot.pdcDelayProcessCount > 0, "track PDC delay should be timed");
    CHECK(snapshot.nanInfBlockCount == 0, "realtime diagnostic output should contain no NaN/Inf");
    CHECK(snapshot.overrunBlockCount == 0, "controlled realtime diagnostic should not overrun block deadline");

    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "quality", 1.0f),
          "RS quality change should be settable during realtime simulation");
    engine.resetRealtimeDiagnostics();
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 8),
          "quality-change realtime output should stay finite");
    auto qualitySnapshot = engine.getRealtimeDiagnosticsSnapshot();
    CHECK(engine.getTrackInsertLatencySamples(wetTrackId) == 1024,
          "quality change should update RS latency to Normal once");
    CHECK(qualitySnapshot.resonanceSuppressorAudioThreadReprepareCount == 0,
          "quality change should not cause audio-thread WOLA reprepare");
    CHECK(qualitySnapshot.pdcRetargetCount <= 1,
          "quality change should retarget PDC once, not every block");
    CHECK(qualitySnapshot.nanInfBlockCount == 0,
          "quality-change output should contain no NaN/Inf");

    transport.seekToSample(0);
    transport.play();
    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "mix", 0.0f),
          "RS mix=0 should be settable");
    engine.resetRealtimeDiagnostics();
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 8),
          "mix=0 realtime output should stay finite");
    auto dryOnlySnapshot = engine.getRealtimeDiagnosticsSnapshot();
    CHECK(helperThreads ? chainRan(dryOnlySnapshot) : dryOnlySnapshot.pluginCallCount > 0,
          "mix=0 should still execute lightweight plugin path");
    CHECK(dryOnlySnapshot.resonanceSuppressorWolaCallCount == 0,
          "mix=0 should skip heavy RS WOLA processing");
    CHECK(dryOnlySnapshot.nanInfBlockCount == 0,
          "mix=0 output should contain no NaN/Inf");

    transport.seekToSample(0);
    transport.play();
    CHECK(engine.setEffectParameter(wetTrackId, rsNode, "mix", 100.0f),
          "RS mix=100 should be restorable");
    CHECK(engine.setEffectBypass(wetTrackId, rsNode, true),
          "RS bypass should be settable");
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 1),
          "bypass ramp warmup should stay finite");
    engine.resetRealtimeDiagnostics();
    CHECK(processRealtimeDiagnosticBlocks(engine, transport, blockSize, 8),
          "bypassed realtime output should stay finite");
    auto bypassSnapshot = engine.getRealtimeDiagnosticsSnapshot();
    CHECK(helperThreads ? chainRan(bypassSnapshot) : bypassSnapshot.pluginCallCount > 0,
          "bypass should still execute lightweight plugin path");
    CHECK(bypassSnapshot.resonanceSuppressorWolaCallCount == 0,
          "fully bypassed RS should skip heavy WOLA processing");
    CHECK(bypassSnapshot.nanInfBlockCount == 0,
          "bypassed output should contain no NaN/Inf");

    engine.setRealtimeDiagnosticsEnabled(false);
#ifdef _WIN32
    if (mmcss != nullptr)
        AvRevertMmThreadCharacteristics(mmcss);
#endif
    tempDir.deleteRecursively();
}

// ─── Test: automatic crossfade between overlapping clips ─────────────────────
// Everything is measured against renders made in the same run, so no number
// here depends on the machine's maths library or instruction set.

struct CrossfadeClip { int64_t start, length; bool audible; float fadeInPct = 0.0f, fadeOutPct = 0.0f; };

static juce::AudioBuffer<float> renderCrossfadeClips(const std::vector<CrossfadeClip>& specs,
                                                     const juce::File& tone, const juce::File& silence,
                                                     bool modulated)
{
    const double bpm = 120.0, sampleRate = 48000.0;   // 960 ticks = 24000 samples
    Timeline timeline(bpm, sampleRate);
    TrackInfo track; track.name = "T";
    const int trackId = timeline.addTrack(track);
    SampleRegion toneRegion;    toneRegion.name = "Tone";       toneRegion.label = SampleLabel::Custom;
    SampleRegion silentRegion;  silentRegion.name = "Silence";  silentRegion.label = SampleLabel::Custom;
    const int toneId = timeline.addRegion(toneRegion);
    const int silentId = timeline.addRegion(silentRegion);
    for (const CrossfadeClip& s : specs)
    {
        Clip c; c.trackId = trackId; c.regionId = s.audible ? toneId : silentId;
        c.position = TickTime{ s.start }; c.duration = TickTime{ s.length };
        c.fadeInPercent = s.fadeInPct; c.fadeOutPercent = s.fadeOutPct;
        c.modulation.enabled = modulated;             // depth 0: the modulated
        c.modulation.vibrato.enabled = modulated;     // reader, sounding the same
        c.modulation.vibrato.depthCents = 0.0f;
        timeline.addClip(c);
    }

    SampleBank bank;
    auto enginePtr = std::make_unique<MixEngine>();   // too big for this suite's stack
    MixEngine& engine = *enginePtr;
    engine.setTimeline(&timeline);
    engine.setSampleBank(&bank);
    engine.mapRegionToSample(toneId, bank.loadSample(tone, sampleRate));
    engine.mapRegionToSample(silentId, bank.loadSample(silence, sampleRate));
    engine.prepare(sampleRate, 512);
    engine.setNonRealtime(true);
    Transport transport;
    transport.setSampleRate(sampleRate);
    transport.setBPM(bpm);
    auto out = offlineRender(engine, transport, 96000, 512);
    CHECK(engine.verifyTimelineSnapshot().empty(), "snapshot matches the timeline after a render");
    return out;
}

static bool bitIdentical(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    for (int ch = 0; ch < a.getNumChannels(); ++ch)
        if (std::memcmp(a.getReadPointer(ch), b.getReadPointer(ch),
                        sizeof(float) * static_cast<size_t>(a.getNumSamples())) != 0)
            return false;
    return true;
}

static float maxDifferenceFromSum(const juce::AudioBuffer<float>& mix,
                                  const std::vector<juce::AudioBuffer<float>>& parts)
{
    float worst = 0.0f;
    for (int i = 0; i < mix.getNumSamples(); ++i)
    {
        float sum = 0.0f;
        for (const auto& p : parts) sum += p.getSample(0, i);
        worst = std::max(worst, std::abs(mix.getSample(0, i) - sum));
    }
    return worst;
}

static void testClipCrossfadeRule()
{
    std::cout << "[crossfade] which overlaps crossfade\n";
    const auto rule = [](const std::vector<CrossfadeClip>& specs) {
        std::vector<Clip> clips(specs.size());
        std::vector<const Clip*> ptrs;
        for (size_t i = 0; i < specs.size(); ++i)
        {
            clips[i].id = static_cast<int>(i); clips[i].trackId = 1;
            clips[i].position = TickTime{ specs[i].start }; clips[i].duration = TickTime{ specs[i].length };
            clips[i].fadeInPercent = specs[i].fadeInPct; clips[i].fadeOutPercent = specs[i].fadeOutPct;
            ptrs.push_back(&clips[i]);
        }
        return xleth::computeClipCrossfades(ptrs);
    };
    const auto none = [](const std::vector<xleth::ClipCrossfade>& xs) {
        return std::all_of(xs.begin(), xs.end(), [](const xleth::ClipCrossfade& x) { return x == xleth::ClipCrossfade{}; });
    };

    auto x = rule({ { 960, 960, true }, { 0, 1200, true } });   // input order does not matter
    CHECK(x[1].outTicks == 240 && x[0].inTicks == 240 && x[1].inTicks == 0 && x[0].outTicks == 0,
          "a partial overlap crossfades over its length");
    x = rule({ { 0, 1000, true }, { 900, 1000, true }, { 1800, 1000, true } });
    CHECK(x[1].inTicks == 100 && x[1].outTicks == 100, "a clip crossfades on both sides");
    CHECK(none(rule({ { 0, 960, true }, { 960, 960, true } })), "butted clips do not");
    CHECK(none(rule({ { 0, 960, true }, { 0, 1200, true } })), "clips sharing a start do not");
    CHECK(none(rule({ { 0, 1920, true }, { 960, 960, true } })), "clips sharing an end do not");
    CHECK(none(rule({ { 0, 1920, true }, { 480, 480, true } })), "a clip inside another does not");
    CHECK(none(rule({ { 0, 1000, true }, { 400, 1000, true }, { 800, 1000, true } })), "a pile of three does not");

    x = rule({ { 0, 1000, true, 0.0f, 50.0f }, { 800, 1000, true, 10.0f, 0.0f } });
    CHECK(x[0].userFadeOut && x[0].autoOutTicks() == 0, "a longer user fade wins on its side");
    CHECK(!x[1].userFadeIn && x[1].autoInTicks() == 200, "a shorter user fade gives way");
}

static void testClipCrossfadeAudio()
{
    auto tempDir = makeTempTestDir("xleth_test_crossfade");
    const auto writeConstant = [&](const char* name, float value) {
        juce::AudioBuffer<float> buf(1, 96000);
        juce::FloatVectorOperations::fill(buf.getWritePointer(0), value, 96000);
        juce::File file = tempDir.getChildFile(name);
        auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
        juce::WavAudioFormat fmt;
        std::unique_ptr<juce::AudioFormatWriter> writer(fmt.createWriterFor(stream.get(), 48000.0, 1, 16, {}, 0));
        stream.release();
        writer->writeFromAudioSampleBuffer(buf, 0, 96000);
        return file;
    };
    const juce::File tone = writeConstant("tone.wav", 0.5f);
    const juce::File silence = writeConstant("silence.wav", 0.0f);
    const auto wave = generateWav(tempDir, "wave", 48000.0, 96000, 220.0f, 0.4f);

    for (bool modulated : { false, true })
    {
        std::cout << "[crossfade] audio, " << (modulated ? "modulated reader" : "plain loop") << "\n";
        const auto render = [&](const std::vector<CrossfadeClip>& specs) {
            return renderCrossfadeClips(specs, tone, silence, modulated);
        };

        // Overlap = ticks 960..1920 = samples 24000..48000. Silencing one clip
        // of the pair leaves the other's gain curve.
        const auto outSide = render({ { 0, 1920, true },  { 960, 1920, false } });
        const auto inSide  = render({ { 0, 1920, false }, { 960, 1920, true } });
        const double level = outSide.getSample(0, 12000);
        CHECK(level > 0.1, "steady clip is audible");
        double worstPower = 0.0;
        for (int i = 24000; i < 48000; ++i)
        {
            const double o = outSide.getSample(0, i) / level, in = inSide.getSample(0, i) / level;
            worstPower = std::max(worstPower, std::abs(o * o + in * in - 1.0));
        }
        CHECK(worstPower < 0.001, "in^2 + out^2 = 1 across the overlap");
        CHECK_NEAR(outSide.getSample(0, 24000) / level, 1.0, 1e-4, "outgoing starts at full level");
        CHECK_NEAR(inSide.getSample(0, 24000) / level, 0.0, 1e-4, "incoming starts silent");
        CHECK_NEAR(outSide.getSample(0, 36000) / level, std::sqrt(0.5), 1e-3, "halfway is equal power");
        CHECK(outSide.getMagnitude(0, 48000, 48000) == 0.0f, "no declick tail after the crossfade");
        CHECK_NEAR(inSide.getSample(0, 60000) / level, 1.0, 1e-4, "incoming is at full level afterwards");

        // A user fade longer than the overlap plays exactly as it does alone.
        const auto longFade = render({ { 0, 1920, true, 0.0f, 80.0f }, { 960, 1920, false } });
        CHECK(bitIdentical(longFade, render({ { 0, 1920, true, 0.0f, 80.0f } })),
              "a longer user fade is untouched by the overlap");
        // A shorter one is replaced, and comes back when the clips are apart.
        CHECK(bitIdentical(render({ { 0, 1920, true, 0.0f, 10.0f }, { 960, 1920, false } }), outSide),
              "a shorter user fade gives way to the crossfade");

        const auto renderWave = [&](const std::vector<CrossfadeClip>& specs) {
            return renderCrossfadeClips(specs, wave, silence, modulated);
        };
        const CrossfadeClip a{ 0, 960, true, 10.0f, 20.0f }, b{ 1440, 960, true, 5.0f, 0.0f };
        const auto apart = renderWave({ a, b });
        CHECK(maxDifferenceFromSum(apart, { renderWave({ a }), renderWave({ b }) }) == 0.0f,
              "clips that do not overlap render bit-identically to each clip alone");
        const CrossfadeClip butted{ 960, 960, true };
        CHECK(maxDifferenceFromSum(renderWave({ a, butted }), { renderWave({ a }), renderWave({ butted }) }) < 1e-6f,
              "butted clips keep their declick and tail");
        const CrossfadeClip outer{ 0, 2880, true }, inner{ 960, 960, true };
        CHECK(maxDifferenceFromSum(renderWave({ outer, inner }), { renderWave({ outer }), renderWave({ inner }) }) < 1e-6f,
              "a nested overlap still sums at full level");
    }

    // The one-clip republish path must recompute the crossfade a fade edit moved.
    {
        Timeline timeline(120.0, 48000.0);
        const int trackId = timeline.addTrack(TrackInfo{});
        const int regionId = timeline.addRegion(SampleRegion{});
        Clip a; a.trackId = trackId; a.regionId = regionId; a.position = TickTime{ 0 };   a.duration = TickTime{ 1000 };
        Clip b = a; b.position = TickTime{ 800 };
        const int aId = timeline.addClip(a);
        timeline.addClip(b);
        auto enginePtr = std::make_unique<MixEngine>();   // too big for this suite's stack
    MixEngine& engine = *enginePtr;
        engine.setTimeline(&timeline);
        engine.refreshTimelineSnapshot();
        timeline.getClipMutable(aId)->fadeOutPercent = 60.0f;
        engine.refreshTimelineSnapshotForClip(aId);
        CHECK(engine.verifyTimelineSnapshot().empty(), "a fade edit republishes the crossfade");
    }
    tempDir.deleteRecursively();
}

int main()
{
    // Initialize JUCE message manager (needed for audio format manager)
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::cout << "=== MixEngine Self-Verification ===\n\n";

    testPanLaw();
    testDebugLog();
    testPeakMeters();
    testTrackSlotSync();
    testBasicRendering();
    testMute();
    testSolo();
    testPatternStopDoesNotLeakPlaybackSamplers();
    testClipAndPatternNoteStartOnSameSample();
    testClipAndPatternNoteStayTogether();
    testClipCrossfadeRule();
    testClipCrossfadeAudio();
    measureProcessedClipOnsets();
    testSettleSlotBakesMatchesRebuiltSamplers();
    testSettleVoiceAnalysesWaitsForEngine();
    testEQTailNoClick();
    testRealtimeVstReverbTailDrain();
    testTrackPdcTwoTrackImpulseAlignment();
    testTrackPdcMultiLatencyAlignment();
    testTrackPdcSilenceGapResumeRetainsDelayTargets();
    testTrackPdcBypassRecalculation();
    testTrackPdcResonanceMixZeroAndQualityLatencyChange();
    testTrackPdcRawLivePlaybackProjectStart();
    testTrackPdcRawLivePlaybackMidProject();
    testTrackPdcExportTrimVariants();
    testTrackPdcTopologySafety();
    testRealtimeDiagnosticsAndResonanceSuppressorSafety();

    std::cout << "\n";
    if (g_failed == 0)
    {
        std::cout << "ALL TESTS PASSED (" << g_passed << " checks)\n";
        return 0;
    }
    else
    {
        std::cout << "FAILED: " << g_failed << " of " << (g_passed + g_failed) << " checks failed\n";
        return 1;
    }
}
