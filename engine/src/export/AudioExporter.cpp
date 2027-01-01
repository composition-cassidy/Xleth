#include "export/AudioExporter.h"

#include "model/Timeline.h"
#include "model/TimelineTypes.h"
#include "SampleBank.h"
#include "Transport.h"
#include "audio/MixEngine.h"
#include "dsp/LoudnessAnalyzer.h"
#include "render/RenderScope.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/samplefmt.h>
#include <libavutil/frame.h>
#include <libavutil/mathematics.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <vector>

// ─── Helpers ─────────────────────────────────────────────────────────────────

namespace {

AVSampleFormat pickEncoderFormat(const AVCodec* codec, AVSampleFormat preferred)
{
    if (!codec || !codec->sample_fmts)
        return preferred;
    for (int i = 0; codec->sample_fmts[i] != AV_SAMPLE_FMT_NONE; ++i)
        if (codec->sample_fmts[i] == preferred)
            return preferred;
    // Preferred not supported — return first supported format
    return codec->sample_fmts[0];
}

// Pick a codec + sample format for the given export config.
struct CodecPick {
    AVCodecID        codecId;
    AVSampleFormat   preferredFmt;
    const char*      muxerName;
};

CodecPick pickCodec(const AudioExporter::Config& cfg)
{
    using Fmt = AudioExporter::Format;
    switch (cfg.format) {
        case Fmt::WAV: {
            if (cfg.bitDepth == 16)      return { AV_CODEC_ID_PCM_S16LE, AV_SAMPLE_FMT_S16, "wav" };
            else if (cfg.bitDepth == 24) return { AV_CODEC_ID_PCM_S24LE, AV_SAMPLE_FMT_S32, "wav" };
            else                         return { AV_CODEC_ID_PCM_F32LE, AV_SAMPLE_FMT_FLT, "wav" };
        }
        case Fmt::MP3:  return { AV_CODEC_ID_MP3,  AV_SAMPLE_FMT_FLTP, "mp3"  };
        case Fmt::FLAC: return { AV_CODEC_ID_FLAC, AV_SAMPLE_FMT_S16,  "flac" };
    }
    return { AV_CODEC_ID_PCM_S16LE, AV_SAMPLE_FMT_S16, "wav" };
}

} // namespace

AudioExporter::PrerollPlan AudioExporter::computePrerollPlan(
    int64_t startSample,
    int maxAudibleTrackLatencySamples,
    int masterInsertLatencySamples)
{
    // Legacy latency-only pre-roll: warm-up begins at the capture start.
    return computePrerollPlan(startSample, startSample,
                              maxAudibleTrackLatencySamples,
                              masterInsertLatencySamples);
}

AudioExporter::PrerollPlan AudioExporter::computePrerollPlan(
    int64_t warmUpStartSample,
    int64_t captureStartSample,
    int maxAudibleTrackLatencySamples,
    int masterInsertLatencySamples)
{
    // Shared warm-up + latency math (render/RenderScope.h). For a scoped
    // absolute render warmUpStartSample is 0, so renderStartSample becomes 0 and
    // the engine warms up from tick 0 — in-flight content survives.
    const auto shared = xleth::computeRenderPrerollPlan(
        warmUpStartSample, captureStartSample,
        maxAudibleTrackLatencySamples, masterInsertLatencySamples);

    PrerollPlan plan;
    plan.maxAudibleTrackLatencySamples = std::max(0, maxAudibleTrackLatencySamples);
    plan.masterInsertLatencySamples = std::max(0, masterInsertLatencySamples);
    plan.totalPrerollSamples     = shared.totalPrerollSamples;
    plan.renderStartSample       = shared.renderStartSample;
    plan.availablePrerollSamples = shared.availablePrerollSamples;
    plan.discardSamples          = shared.discardSamples;
    return plan;
}

AudioExporter::PrerollPlan AudioExporter::computePrerollPlan(
    MixEngine& mixer,
    int64_t startSample)
{
    return computePrerollPlan(mixer, startSample, startSample);
}

AudioExporter::PrerollPlan AudioExporter::computePrerollPlan(
    MixEngine& mixer,
    int64_t warmUpStartSample,
    int64_t captureStartSample)
{
    // Route-aware pre-roll (Prompt 2C): use the deepest audible route path into
    // the Master input (maxPathLatencySamples) so latency-heavy / nested bus
    // chains are fully flushed before capture. For an unrouted project this
    // equals the old maxAudibleTrackLatencySamples, so behavior is unchanged.
    // Master insert latency stays a separate downstream term as before.
    const auto latencySnapshot = mixer.getLatencyCompensationSnapshot();
    return computePrerollPlan(warmUpStartSample, captureStartSample,
                              latencySnapshot.maxPathLatencySamples,
                              latencySnapshot.masterInsertLatencySamples);
}

// ─── Loudness normalisation plan ─────────────────────────────────────────────

AudioExporter::NormalizationReport AudioExporter::planNormalization(
    double integratedLufs,
    double truePeakDbtp,
    double targetLufs,
    double maxDbtp,
    bool allowUpwardGain)
{
    using xleth::dsp::LoudnessAnalyzer;

    NormalizationReport r;
    r.measuredIntegratedLufs = integratedLufs;
    r.measuredTruePeakDbtp   = truePeakDbtp;

    // Degenerate render: LoudnessAnalyzer reports kNoMeasurement for silence, for
    // material shorter than the 400 ms gating block, and for anything entirely
    // below the absolute gate. There is no loudness to normalise toward a target,
    // and treating the sentinel as a level would ask for a ~186 dB lift.
    constexpr double kSentinelEps = 1.0e-6;
    const double sentinelFloor = LoudnessAnalyzer::kNoMeasurement + kSentinelEps;
    if (!std::isfinite(integratedLufs) || !std::isfinite(truePeakDbtp)
        || integratedLufs <= sentinelFloor || truePeakDbtp <= sentinelFloor)
        return r;   // applied = false, both gains 0

    // 1. Trim toward the loudness target.
    double loudnessGainDb = targetLufs - integratedLufs;
    if (loudnessGainDb > 0.0) {
        if (!allowUpwardGain) {
            // Quieter than target and lifting is not allowed: leave it alone. The
            // peak pass below still runs — a quiet-but-clipping render is a real
            // combination, and the ceiling is not negotiable.
            loudnessGainDb = 0.0;
        } else {
            // Never lift past the ceiling: the available true-peak headroom caps
            // the lift, and if there is none the lift is simply 0 (this branch
            // must not turn into an attenuation — that is peakSafetyGainDb's job).
            const double headroomDb = maxDbtp - truePeakDbtp;
            loudnessGainDb = std::max(0.0, std::min(loudnessGainDb, headroomDb));
        }
    }

    // 2. Hold the true peak at or below the ceiling with static attenuation only
    //    (see the header for why there is no limiter here).
    const double predictedPeakDbtp = truePeakDbtp + loudnessGainDb;
    const double peakSafetyGainDb  = (predictedPeakDbtp > maxDbtp)
                                   ? (maxDbtp - predictedPeakDbtp)   // negative
                                   : 0.0;

    // 3. Sanity clamp. A move this large means the measurement, not the mix, is
    //    wrong; skipping is recoverable, shipping a 60 dB error is not.
    const double totalGainDb = loudnessGainDb + peakSafetyGainDb;
    if (!std::isfinite(totalGainDb) || std::abs(totalGainDb) > kMaxNormalizationGainDb)
        return r;   // applied = false, both gains 0

    r.applied                     = true;
    r.loudnessGainDb              = loudnessGainDb;
    r.peakSafetyGainDb            = peakSafetyGainDb;
    r.finalPredictedIntegratedLufs = integratedLufs + totalGainDb;
    r.finalPredictedTruePeakDbtp   = truePeakDbtp   + totalGainDb;
    return r;
}

// ─── Offline render pass ─────────────────────────────────────────────────────

bool AudioExporter::renderOffline(const Timeline& timeline,
                                   MixEngine& mixer,
                                   int64_t startSample,
                                   int64_t warmUpStartSample,
                                   int totalSamples,
                                   int sampleRate,
                                   const xleth::TailRenderPlan& tail,
                                   juce::AudioBuffer<float>& output,
                                   int& outRenderedSamples,
                                   std::function<void(float)> progressCallback,
                                   std::atomic<bool>& cancelFlag)
{
    // Phase 3B: wrap (seamless tail fold) is a distinct render path that produces
    // an output of EXACTLY the region length. Branch out before sizing the buffer
    // so the Phase 3A hardCut/tailClamp path below is byte-for-byte unchanged.
    if (tail.mode == xleth::TailRenderMode::Wrap) {
        return renderOfflineWrap(timeline, mixer, startSample, warmUpStartSample,
                                 totalSamples, sampleRate, tail, output,
                                 outRenderedSamples, progressCallback, cancelFlag);
    }

    const int64_t maxTail = (tail.mode == xleth::TailRenderMode::TailClamp)
                          ? std::max<int64_t>(0, tail.maxTailSamples) : 0;
    const int outputCapacity = totalSamples + static_cast<int>(maxTail);
    output.setSize(2, outputCapacity, false, true, false);
    output.clear();
    outRenderedSamples = 0;

    constexpr int kBlockSize = 4096;

    const auto prerollPlan = computePrerollPlan(mixer, warmUpStartSample, startSample);
    const int64_t renderStartSample = prerollPlan.renderStartSample;
    const int64_t samplesToDiscard = prerollPlan.discardSamples;
    const int64_t renderEndSample =
        renderStartSample + samplesToDiscard + static_cast<int64_t>(totalSamples);

    // tailClamp: no NEW notes/clips trigger at/after capture end (absolute
    // sample). Sustaining voices + insert effect tails are unaffected.
    const int64_t captureEndSample = startSample + static_cast<int64_t>(totalSamples);
    mixer.setNoteTriggerCeilingSample(captureEndSample);

    Transport transport;
    transport.setSampleRate(static_cast<double>(sampleRate));
    transport.setBPM(timeline.getBPM());
    transport.seekToSample(renderStartSample);
    transport.play();

    juce::AudioBuffer<float> block(2, kBlockSize);

    int64_t currentSample = renderStartSample;
    int64_t samplesRemainingToDiscard = samplesToDiscard;
    int pos = 0;
    int lastPct = -1;
    bool cancelled = false;
    while (currentSample < renderEndSample && pos < totalSamples) {
        if (cancelFlag.load(std::memory_order_relaxed)) { cancelled = true; break; }

        const int n = static_cast<int>(
            std::min<int64_t>(kBlockSize, renderEndSample - currentSample));
        if (block.getNumSamples() != n)
            block.setSize(2, n, false, false, true);
        block.clear();

        mixer.processBlock(block, n, transport);

        const int discardThisBlock = static_cast<int>(
            std::min<int64_t>(samplesRemainingToDiscard, n));
        samplesRemainingToDiscard -= discardThisBlock;

        const int keepOffset = discardThisBlock;
        int keepSamples = n - discardThisBlock;
        if (keepSamples > 0)
            keepSamples = std::min(keepSamples, totalSamples - pos);

        if (keepSamples > 0) {
            for (int ch = 0; ch < 2; ++ch)
                output.copyFrom(ch, pos, block, ch, keepOffset, keepSamples);
            pos += keepSamples;
        }

        transport.advance(n);
        currentSample += n;

        if (progressCallback) {
            const float p = (static_cast<float>(pos) / static_cast<float>(totalSamples)) * 0.7f;
            const int pct = static_cast<int>(p * 1000.0f); // ~0.1% resolution
            if (pct != lastPct) {
                progressCallback(p);
                lastPct = pct;
            }
        }
    }
    outRenderedSamples = pos;

    // ── Effect-tail capture (tailClamp) ──────────────────────────────────────
    // Continue past captureEnd with the trigger ceiling engaged: no new notes,
    // but the wet effect tail rings out. The control thread (here) reads the
    // master-bus peak — a thread-safe atomic written inside processBlock — so the
    // audio thread stays allocation/lock/log-free.
    xleth::TailDetectorState tailState;
    if (!cancelled && maxTail > 0) {
        int64_t tailPos = 0;
        while (!tailState.done && tailPos < maxTail) {
            if (cancelFlag.load(std::memory_order_relaxed)) { cancelled = true; break; }

            const int n = static_cast<int>(std::min<int64_t>(kBlockSize, maxTail - tailPos));
            if (block.getNumSamples() != n)
                block.setSize(2, n, false, false, true);
            block.clear();

            mixer.processBlock(block, n, transport);

            const double blockPeak = std::max(mixer.getMasterPeakL(),
                                              mixer.getMasterPeakR());

            for (int ch = 0; ch < 2; ++ch)
                output.copyFrom(ch, totalSamples + static_cast<int>(tailPos), block, ch, 0, n);

            tailPos += n;
            transport.advance(n);
            xleth::tailDetectorFeed(tailState, tail, blockPeak, n);
        }
        outRenderedSamples = totalSamples + static_cast<int>(tailPos);

#ifdef XLETH_DEBUG
        std::fprintf(stderr,
            "[RenderScope] audioTail mode=tailClamp threshLin=%.6f capSamples=%lld "
            "holdSamples=%lld detectedTailSamples=%lld endedBy=%s\n",
            tail.thresholdLinear, (long long)maxTail, (long long)tail.holdSamples,
            (long long)tailState.tailSamples,
            tailState.endedByCap ? "cap" : "threshold");
#endif
    }

    transport.pause();
    mixer.clearNoteTriggerCeiling();
    return !cancelled;
}

// ─── Wrap (seamless loop tail fold) render pass — Phase 3B, corrected in 3B-r1 ─
//
// LTI fold exactness: the fold is mathematically exact for a linear time-invariant
// effect tail (reverb/delay), and approximate for nonlinear/modulated effects
// (compressor/limiter/distortion). 3B-r1 removed the earlier DISCARDED looped-
// region pre-roll: priming the seam AND folding the outgoing tail both contributed
// the seam's overlap energy, double-counting it (~2× at the seam). The fold alone
// supplies the loop-seam energy, so the render is now strictly sequential — Phase-2
// absolute warm-up (RETAINED, for in-flight timeline context) → capture → post-end
// tail → fold — with no looped pre-roll and no backward seek. See spec §7.3 (r1)
// and xleth::renderWrapCore.
bool AudioExporter::renderOfflineWrap(const Timeline& timeline,
                                       MixEngine& mixer,
                                       int64_t startSample,
                                       int64_t warmUpStartSample,
                                       int totalSamples,
                                       int sampleRate,
                                       const xleth::TailRenderPlan& tail,
                                       juce::AudioBuffer<float>& output,
                                       int& outRenderedSamples,
                                       std::function<void(float)> progressCallback,
                                       std::atomic<bool>& cancelFlag)
{
    // Final wrap output is EXACTLY the region length — the tail folds into the
    // head and never extends the file.
    const int regionLen = totalSamples;
    output.setSize(2, regionLen, false, true, false);
    output.clear();
    outRenderedSamples = 0;
    if (regionLen <= 0) return true;

    const int64_t endSample = startSample + static_cast<int64_t>(regionLen);
    const int64_t maxTail   = std::max<int64_t>(0, tail.maxTailSamples);

    constexpr int kBlockSize = 4096;
    juce::AudioBuffer<float> block(2, kBlockSize);

    // ── Single pre-roll plan: Phase-2 absolute warm-up + PDC latency flush ───
    // discardSamples covers [renderStart, startSample) (the absolute warm-up from
    // tick 0 that recreates in-flight content) PLUS the latency flush. There is NO
    // looped-region pre-roll and NO backward seek: the capture flows straight out
    // of the warm-up, and the fold below supplies the loop-seam energy.
    const auto plan = computePrerollPlan(mixer, warmUpStartSample, startSample);
    const int64_t renderStart    = plan.renderStartSample;
    const int64_t discardSamples = plan.discardSamples;

    Transport transport;
    transport.setSampleRate(static_cast<double>(sampleRate));
    transport.setBPM(timeline.getBPM());
    transport.seekToSample(renderStart);
    transport.play();
    mixer.clearNoteTriggerCeiling();   // warm-up + capture trigger normally

#ifdef XLETH_DEBUG
    std::fprintf(stderr,
        "[RenderScope] wrap absWarmUp=[%lld,%lld) capture=[%lld,%lld) regionLen=%d "
        "tailThreshLin=%.6f tailCap=%lld loopedRegionPreRoll=no\n",
        (long long)renderStart, (long long)startSample,
        (long long)startSample, (long long)endSample, regionLen,
        tail.thresholdLinear, (long long)maxTail);
#endif

    // Block-sized throwaway space for the warm-up discard, and the post-end tail
    // working buffer. Allocated on the control thread (never the audio thread).
    std::vector<float> scratchL(static_cast<size_t>(kBlockSize), 0.0f);
    std::vector<float> scratchR(static_cast<size_t>(kBlockSize), 0.0f);
    juce::AudioBuffer<float> tailBuf;
    float* tailL = nullptr;
    float* tailR = nullptr;
    if (maxTail > 0) {
        tailBuf.setSize(2, static_cast<int>(maxTail), false, true, false);
        tailBuf.clear();
        tailL = tailBuf.getWritePointer(0);
        tailR = tailBuf.getWritePointer(1);
    }

    // Engine adapter: drive MixEngine through a local Transport, sequentially.
    auto renderBlock = [&](float* L, float* R, int n) {
        if (block.getNumSamples() != n) block.setSize(2, n, false, false, true);
        block.clear();
        mixer.processBlock(block, n, transport);
        std::memcpy(L, block.getReadPointer(0), sizeof(float) * static_cast<size_t>(n));
        std::memcpy(R, block.getReadPointer(1), sizeof(float) * static_cast<size_t>(n));
        transport.advance(n);
    };
    auto masterPeak = [&]() {
        return std::max<double>(mixer.getMasterPeakL(), mixer.getMasterPeakR());
    };
    auto setCeiling = [&](int64_t s) {
        if (s == (std::numeric_limits<int64_t>::max)()) mixer.clearNoteTriggerCeiling();
        else                                            mixer.setNoteTriggerCeilingSample(s);
    };
    auto shouldCancel = [&]() { return cancelFlag.load(std::memory_order_relaxed); };
    auto onProgress = [&](float p01) { if (progressCallback) progressCallback(p01 * 0.7f); };

    const xleth::WrapRenderResult res = xleth::renderWrapCore(
        output.getWritePointer(0), output.getWritePointer(1), regionLen,
        discardSamples, endSample, tail, kBlockSize,
        scratchL.data(), scratchR.data(),
        tailL, tailR, maxTail,
        renderBlock, masterPeak, setCeiling, shouldCancel, onProgress);

    transport.pause();
    mixer.clearNoteTriggerCeiling();

#ifdef XLETH_DEBUG
    std::fprintf(stderr,
        "[TailFold] capture=[%lld,%lld) regionLen=%d detectedTail=%lld endedBy=%s "
        "foldedSamples=%d finalLen=%d videoExtended=no videoFrozen=no "
        "loopedRegionPreRoll=no\n",
        (long long)startSample, (long long)endSample, regionLen,
        (long long)res.tailSamples, res.endedByCap ? "cap" : "threshold",
        res.foldedSamples, regionLen);
#endif

    if (progressCallback) progressCallback(0.7f);

    // Final wrap output is exactly the region length regardless of tail length.
    outRenderedSamples = res.cancelled ? res.capturedSamples : regionLen;
    return !res.cancelled;
}

// ─── FFmpeg encoder ──────────────────────────────────────────────────────────

bool AudioExporter::encodeWithFFmpeg(const juce::AudioBuffer<float>& buf,
                                      const Config& cfg,
                                      std::function<void(float)> progressCallback,
                                      std::atomic<bool>& cancelFlag)
{
    AVFormatContext* fmtCtx        = nullptr;
    AVCodecContext*  codecCtx      = nullptr;
    AVStream*        stream        = nullptr;
    SwrContext*      swr           = nullptr;
    AVFrame*         frame         = nullptr;
    AVPacket*        pkt           = nullptr;
    AVPacket*        mp3Pkt        = nullptr;
    AVCodecContext*  mp3ParseCtx   = nullptr;
    AVCodecParserContext* mp3Parser = nullptr;
    bool             fileOpened    = false;
    bool             headerWritten = false;
    bool             trailerWritten = false;

    auto cleanup = [&]() {
        if (fmtCtx && headerWritten && !trailerWritten) {
            av_write_trailer(fmtCtx);
            trailerWritten = true;
        }
        if (frame)    av_frame_free(&frame);
        if (pkt)      av_packet_free(&pkt);
        if (mp3Pkt)   av_packet_free(&mp3Pkt);
        if (mp3Parser) av_parser_close(mp3Parser);
        if (mp3ParseCtx) avcodec_free_context(&mp3ParseCtx);
        if (swr)      swr_free(&swr);
        if (codecCtx) avcodec_free_context(&codecCtx);
        if (fmtCtx) {
            if (fileOpened && fmtCtx->pb)
                avio_closep(&fmtCtx->pb);
            avformat_free_context(fmtCtx);
        }
    };

    const CodecPick pick = pickCodec(cfg);

    // 1. Allocate output format context with explicit muxer
    if (avformat_alloc_output_context2(&fmtCtx, nullptr, pick.muxerName,
                                       cfg.outputPath.c_str()) < 0 || !fmtCtx) {
        std::cout << "[AudioExporter] avformat_alloc_output_context2 failed\n" << std::flush;
        cleanup();
        return false;
    }

    // 2. Find encoder
    const AVCodec* codec = avcodec_find_encoder(pick.codecId);
    if (!codec) {
        std::cout << "[AudioExporter] encoder not found for codec id "
                  << static_cast<int>(pick.codecId) << "\n" << std::flush;
        cleanup();
        return false;
    }

    // 3. New stream + codec context
    stream = avformat_new_stream(fmtCtx, codec);
    if (!stream) { cleanup(); return false; }

    codecCtx = avcodec_alloc_context3(codec);
    if (!codecCtx) { cleanup(); return false; }

    codecCtx->sample_fmt  = pickEncoderFormat(codec, pick.preferredFmt);
    codecCtx->sample_rate = cfg.sampleRate;
    av_channel_layout_default(&codecCtx->ch_layout, 2);

    if (cfg.format == Format::MP3) {
        codecCtx->bit_rate = static_cast<int64_t>(cfg.mp3Bitrate > 0 ? cfg.mp3Bitrate : 320) * 1000;
    } else if (cfg.format == Format::FLAC) {
        const int lvl = std::clamp(cfg.flacLevel, 0, 8);
        codecCtx->compression_level = lvl;
    }

    if (fmtCtx->oformat->flags & AVFMT_GLOBALHEADER)
        codecCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    stream->time_base = AVRational{ 1, codecCtx->sample_rate };

    // 4. Open codec
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
        std::cout << "[AudioExporter] avcodec_open2 failed\n" << std::flush;
        cleanup();
        return false;
    }

    if (avcodec_parameters_from_context(stream->codecpar, codecCtx) < 0) {
        cleanup();
        return false;
    }

    // 5. Open file + write header
    if (!(fmtCtx->oformat->flags & AVFMT_NOFILE)) {
        const int openRet = avio_open(&fmtCtx->pb, cfg.outputPath.c_str(), AVIO_FLAG_WRITE);
        if (openRet < 0) {
            char errBuf[AV_ERROR_MAX_STRING_SIZE];
            av_strerror(openRet, errBuf, sizeof(errBuf));
            openError_ = std::string("Could not create the output file (") + errBuf
                       + "). Choose another folder.";
            std::cout << "[AudioExporter] avio_open failed: "
                      << cfg.outputPath << "\n" << std::flush;
            cleanup();
            return false;
        }
        fileOpened = true;
    }
    if (avformat_write_header(fmtCtx, nullptr) < 0) {
        std::cout << "[AudioExporter] avformat_write_header failed\n" << std::flush;
        cleanup();
        return false;
    }
    headerWritten = true;

    // 6. Resampler: interleaved FLT stereo → codec's required sample format
    AVChannelLayout inLayout;
    av_channel_layout_default(&inLayout, 2);
    int swrRet = swr_alloc_set_opts2(&swr,
        &codecCtx->ch_layout, codecCtx->sample_fmt, codecCtx->sample_rate,
        &inLayout,            AV_SAMPLE_FMT_FLT,    cfg.sampleRate,
        0, nullptr);
    if (swrRet < 0 || swr_init(swr) < 0) {
        std::cout << "[AudioExporter] swr init failed\n" << std::flush;
        cleanup();
        return false;
    }

    // 7. Allocate encoding frame. PCM codecs set frame_size=0 — use a fixed
    // block size in that case.
    frame = av_frame_alloc();
    pkt   = av_packet_alloc();
    if (!frame || !pkt) { cleanup(); return false; }

    const int frameSize = codecCtx->frame_size > 0 ? codecCtx->frame_size : 4096;
    frame->nb_samples = frameSize;
    frame->format     = codecCtx->sample_fmt;
    av_channel_layout_copy(&frame->ch_layout, &codecCtx->ch_layout);
    frame->sample_rate = codecCtx->sample_rate;
    if (av_frame_get_buffer(frame, 0) < 0) {
        std::cout << "[AudioExporter] av_frame_get_buffer failed\n" << std::flush;
        cleanup();
        return false;
    }

    // 8. Feed samples in frameSize chunks.
    const int totalSamples = buf.getNumSamples();
    const float* chL = buf.getReadPointer(0);
    const float* chR = buf.getReadPointer(1);
    std::vector<float> interleaved(static_cast<size_t>(frameSize) * 2, 0.0f);

    int64_t pts      = 0;
    int     samplePos = 0;
    int     lastPct   = -1;

    // Windows' MP3 encoder puts several MP3 frames in one packet, and the muxer
    // counts packets for the length it stores in the file. Write one frame each.
    if (cfg.format == Format::MP3) {
        mp3Pkt      = av_packet_alloc();
        mp3ParseCtx = avcodec_alloc_context3(nullptr);
        mp3Parser   = av_parser_init(AV_CODEC_ID_MP3);
        if (!mp3Pkt || !mp3ParseCtx || !mp3Parser) { cleanup(); return false; }
    }
    int64_t mp3Pts = 0;
    auto writeMp3Frames = [&]() -> bool {
        const uint8_t* data = pkt->data;
        int            size = pkt->size;
        while (size > 0) {
            uint8_t* out     = nullptr;
            int      outSize = 0;
            const int used = av_parser_parse2(mp3Parser, mp3ParseCtx, &out, &outSize, data, size,
                                              AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
            data += used;
            size -= used;
            if (outSize == 0) continue;
            if (av_new_packet(mp3Pkt, outSize) < 0) return false;
            std::memcpy(mp3Pkt->data, out, static_cast<size_t>(outSize));
            mp3Pkt->stream_index = stream->index;
            mp3Pkt->pts = mp3Pkt->dts = mp3Pts;
            mp3Pkt->duration = mp3Parser->duration;
            mp3Pts += mp3Parser->duration;
            av_packet_rescale_ts(mp3Pkt, AVRational{ 1, codecCtx->sample_rate }, stream->time_base);
            const int r = av_interleaved_write_frame(fmtCtx, mp3Pkt);
            av_packet_unref(mp3Pkt);
            if (r < 0) return false;
        }
        return true;
    };

    auto drainPackets = [&]() -> bool {
        while (true) {
            int r = avcodec_receive_packet(codecCtx, pkt);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) return false;
            if (mp3Parser) {
                const bool ok = writeMp3Frames();
                av_packet_unref(pkt);
                if (!ok) return false;
                continue;
            }
            pkt->stream_index = stream->index;
            av_packet_rescale_ts(pkt, codecCtx->time_base, stream->time_base);
            if (av_interleaved_write_frame(fmtCtx, pkt) < 0) {
                av_packet_unref(pkt);
                return false;
            }
            av_packet_unref(pkt);
        }
    };

    while (samplePos < totalSamples) {
        if (cancelFlag.load(std::memory_order_relaxed)) { cleanup(); return false; }

        const int n = std::min(frameSize, totalSamples - samplePos);
        const int samplesInFrame = codecCtx->frame_size > 0 ? frameSize : n;
        for (int i = 0; i < samplesInFrame; ++i) {
            const bool hasInputSample = i < n;
            interleaved[i * 2] = hasInputSample ? chL[samplePos + i] : 0.0f;
            interleaved[i * 2 + 1] = hasInputSample ? chR[samplePos + i] : 0.0f;
        }

        if (av_frame_make_writable(frame) < 0) { cleanup(); return false; }
        frame->nb_samples = samplesInFrame;

        const uint8_t* inBuf[1] = { reinterpret_cast<const uint8_t*>(interleaved.data()) };
        if (swr_convert(swr, frame->data, samplesInFrame, inBuf, samplesInFrame) < 0) {
            cleanup();
            return false;
        }

        frame->pts = pts;
        pts += samplesInFrame;

        if (avcodec_send_frame(codecCtx, frame) < 0) { cleanup(); return false; }
        if (!drainPackets())                          { cleanup(); return false; }

        samplePos += n;

        if (progressCallback) {
            const float p = 0.7f + (static_cast<float>(samplePos) / static_cast<float>(totalSamples)) * 0.3f;
            const int pct = static_cast<int>(p * 1000.0f);
            if (pct != lastPct) {
                progressCallback(p);
                lastPct = pct;
            }
        }
    }

    // 9. Flush encoder
    if (avcodec_send_frame(codecCtx, nullptr) < 0) { cleanup(); return false; }
    if (!drainPackets())                            { cleanup(); return false; }

    if (av_write_trailer(fmtCtx) < 0) { cleanup(); return false; }
    trailerWritten = true;

    if (progressCallback) progressCallback(1.0f);

    cleanup();
    return true;
}

// ─── Main entry point ────────────────────────────────────────────────────────

bool AudioExporter::resampleBuffer(const juce::AudioBuffer<float>& in, int inRate, int outRate,
                                   juce::AudioBuffer<float>& out)
{
    const int numCh = in.getNumChannels();
    const int n     = in.getNumSamples();
    if (inRate == outRate || inRate <= 0 || outRate <= 0 || numCh <= 0 || n <= 0) {
        out.makeCopyOf(in);
        return true;
    }

    AVChannelLayout layout;
    av_channel_layout_default(&layout, numCh);
    SwrContext* swr = nullptr;
    if (swr_alloc_set_opts2(&swr,
            &layout, AV_SAMPLE_FMT_FLTP, outRate,
            &layout, AV_SAMPLE_FMT_FLTP, inRate, 0, nullptr) < 0 || !swr) {
        return false;
    }
    // Offline: spend the taps on a steeper transition band (see FFmpegMuxer).
    av_opt_set_int(swr, "filter_size", 64, 0);
    if (swr_init(swr) < 0) { swr_free(&swr); return false; }

    // The output covers exactly the input's span of time.
    const int target = static_cast<int>(av_rescale_rnd(n, outRate, inRate, AV_ROUND_NEAR_INF));
    const int cap    = target + 4096;       // room for the filter tail
    juce::AudioBuffer<float> work(numCh, cap);
    work.clear();

    std::vector<const uint8_t*> inPtrs(static_cast<size_t>(numCh));
    std::vector<uint8_t*>       outPtrs(static_cast<size_t>(numCh));
    for (int ch = 0; ch < numCh; ++ch)
        inPtrs[static_cast<size_t>(ch)] = reinterpret_cast<const uint8_t*>(in.getReadPointer(ch));
    auto pointOutAt = [&](int offset) {
        for (int ch = 0; ch < numCh; ++ch)
            outPtrs[static_cast<size_t>(ch)] =
                reinterpret_cast<uint8_t*>(work.getWritePointer(ch) + offset);
    };

    int produced = 0;
    pointOutAt(0);
    int got = swr_convert(swr, outPtrs.data(), cap, inPtrs.data(), n);
    if (got < 0) { swr_free(&swr); return false; }
    produced += got;
    while (produced < cap) {                 // drain the resampler's tail
        pointOutAt(produced);
        got = swr_convert(swr, outPtrs.data(), cap - produced, nullptr, 0);
        if (got <= 0) break;
        produced += got;
    }
    swr_free(&swr);

    out.setSize(numCh, target, false, true, false);
    const int copyLen = std::min(produced, target);
    for (int ch = 0; ch < numCh; ++ch)
        out.copyFrom(ch, 0, work, ch, 0, copyLen);
    return true;
}

bool AudioExporter::exportAudio(const Timeline& timeline,
                                 const SampleBank& /*bank*/,
                                 MixEngine& mixer,
                                 const Config& config,
                                 std::function<void(float)> progressCallback,
                                 std::atomic<bool>& cancelFlag,
                                 NormalizationReport* outNormalizationReport)
{
    openError_.clear();

    // 1. Compute beat range
    double startBeat = std::max(0.0, config.startBeat);
    double endBeat   = config.endBeat;
    if (endBeat <= startBeat) {
        // Auto: max clip end
        double maxEnd = 0.0;
        for (const Clip* c : timeline.getAllClips()) {
            if (!c) continue;
            const double e = (c->position + c->duration).toBeats();
            if (e > maxEnd) maxEnd = e;
        }
        endBeat = std::max(maxEnd, startBeat + 1.0);
    }

    const double bpm = timeline.getBPM();
    // `sr` is the MIX rate: the rate the engine renders at and the rate every
    // sample position below is counted in. `fileSr` is the rate of the file.
    // They differ when the bridge asks for the session rate to be kept (see
    // Config::mixSampleRate); the render is resampled between steps 2 and 3.
    const int    fileSr = config.sampleRate > 0 ? config.sampleRate : 44100;
    const int    sr     = config.renderRate();
    const double samplesPerBeat = static_cast<double>(sr) * 60.0 / bpm;
    // A bound that sits on a tick goes through the tick clock, so it lands on
    // the same sample as the clips and notes on that tick (the double product
    // can come out one low there). Bounds between ticks keep the double math.
    const auto beatToSample = [&](double beat) -> int64_t {
        const double ticks = beat * 960.0;
        const double whole = std::round(ticks);
        return std::abs(ticks - whole) < 1.0e-6
            ? TickTime{ static_cast<int64_t>(whole) }.toSamples(bpm, sr)
            : static_cast<int64_t>(beat * samplesPerBeat);
    };
    const int64_t startSample = beatToSample(startBeat);
    const int64_t endSample   = beatToSample(endBeat);
    const int totalSamples = static_cast<int>(endSample - startSample);

    if (totalSamples <= 0) {
        std::cout << "[AudioExporter] empty render range\n" << std::flush;
        return false;
    }

    // Phase 2 warm-up: warmUpStartBeat < 0 keeps the legacy latency-only
    // pre-roll (warm up at startSample); >= 0 (typically 0 for a scoped absolute
    // window) warms up from that earlier beat so in-flight content survives.
    int64_t warmUpStartSample = startSample;
    if (config.warmUpStartBeat >= 0.0) {
        warmUpStartSample = static_cast<int64_t>(config.warmUpStartBeat * samplesPerBeat);
        if (warmUpStartSample < 0)          warmUpStartSample = 0;
        if (warmUpStartSample > startSample) warmUpStartSample = startSample;
    }

    // 2. Offline render (+ effect-tail capture for tailClamp). The bridge built
    //    config.tail at the mix rate, so its sample counts are valid.
    juce::AudioBuffer<float> rendered;
    int renderedSamples = 0;
    if (!renderOffline(timeline, mixer, startSample, warmUpStartSample, totalSamples, sr,
                       config.tail, rendered, renderedSamples,
                       progressCallback, cancelFlag)) {
        return false;
    }

    // Trim to the samples actually written (capture + detected tail) so the
    // encoder doesn't see the unused tail capacity as trailing silence.
    if (renderedSamples < rendered.getNumSamples())
        rendered.setSize(2, renderedSamples, /*keepExisting*/ true, false, true);

    // 2b. Mix rate → file rate. After this point `rendered` is at fileSr, so
    //     the loudness measurement and the encoder both see the real file.
    if (sr != fileSr) {
        juce::AudioBuffer<float> converted;
        if (!resampleBuffer(rendered, sr, fileSr, converted)) {
            std::cout << "[AudioExporter] resample " << sr << " -> " << fileSr
                      << " Hz FAILED\n" << std::flush;
            return false;
        }
        std::cout << "[AudioExporter] mixed at " << sr << " Hz, resampled to " << fileSr
                  << " Hz (" << rendered.getNumSamples() << " -> "
                  << converted.getNumSamples() << " samples)\n" << std::flush;
        rendered = std::move(converted);
    }

    // 3. Loudness normalisation (opt-in). Deliberately here, on the finished
    //    buffer: `rendered` is now exactly what the encoder will see, so this one
    //    site covers the Phase 3A tail path AND the Phase 3B wrap path (whose
    //    fold has already happened — the folded region head is what ships, and
    //    measuring before the fold would miss the seam energy). No second render
    //    pass: measure, plan, scale in place, encode.
    NormalizationReport normReport;
    if (config.normalizationEnabled) {
        // Allocates, but this is the offline export thread — never a realtime one.
        const auto measured = xleth::dsp::LoudnessAnalyzer::analyze(
            rendered, static_cast<double>(fileSr));

        normReport = planNormalization(measured.integrated, measured.truePeakDbtp,
                                       config.targetLufs, config.maxDbtp,
                                       config.allowUpwardGain);

        const double totalGainDb = normReport.loudnessGainDb + normReport.peakSafetyGainDb;
        if (normReport.applied && totalGainDb != 0.0)
            rendered.applyGain(static_cast<float>(std::pow(10.0, totalGainDb / 20.0)));

        std::cout << "[AudioExporter] normalize: measured I=" << measured.integrated
                  << " LUFS TP=" << measured.truePeakDbtp << " dBTP"
                  << " → target=" << config.targetLufs
                  << " ceiling=" << config.maxDbtp
                  << " loudnessGain=" << normReport.loudnessGainDb
                  << " peakSafety=" << normReport.peakSafetyGainDb
                  << " applied=" << (normReport.applied ? "yes" : "no")
                  << "\n" << std::flush;
    }
    if (outNormalizationReport) *outNormalizationReport = normReport;

    // 4. Encode
    return encodeWithFFmpeg(rendered, config, progressCallback, cancelFlag);
}
