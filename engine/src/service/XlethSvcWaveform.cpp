// XlethSvcWaveform.cpp — Waveform peak RPC handlers and the helpers only they use.

#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcWaveform.h"

#include "audio/SampleProcessor.h"

#include <cstdarg>

using namespace xleth::svc;

// ─── PREP-baked slot waveforms ───────────────────────────────────────────────
// A slot with an active PREP bake plays a DIFFERENT buffer from the one in the
// SampleBank, at a different length. Everything the editor measures or draws
// has to follow it there, or a stretched slot's loop markers would sit at
// indices that mean nothing in the audio actually being played.
//
// The mipmap is keyed by the bake's CONTENT digest, never by slot: a new bake
// therefore lands on a fresh key instead of mutating a live entry, which a
// detached generation thread may still be writing. The cost is one retained
// mipmap per distinct bake per session (peak data, plus a share of the bake's
// PCM for raw-sample zoom), bounded by how many PREP settings the user commits.
//
// Lifetime of the underlying audio is MixEngine's job: publishedSlotBakes_
// holds a strong reference for exactly as long as the slot plays that bake.

static std::string preparedMipmapKey(uint64_t digest)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "prep_%016llx",
                  static_cast<unsigned long long>(digest));
    return std::string(buf);
}

// Returns the mipmap key for a slot's active bake, or empty when PREP is
// bypassed / the bake has not landed. Generates the mipmap on first ask.
static std::string ensurePreparedSlotMipmap(int regionId, int slotIndex)
{
    if (!audioEngine || !g_mipmapCache) return {};
    const auto prepared =
        audioEngine->getMixEngine().getPreparedSlotBuffer(regionId, slotIndex);
    if (!prepared.buffer || prepared.buffer->getNumSamples() == 0) return {};

    const std::string key = preparedMipmapKey(prepared.digest);
    if (g_mipmapCache->get(key) == nullptr) {
        const int sr = audioEngine ? static_cast<int>(audioEngine->getSampleRate()) : 44100;
        // No source file and no .xlpeak: a bake is derived audio, so there is
        // nothing on disk whose peaks would match it.
        g_mipmapCache->generateFromBuffer(key, prepared.buffer, sr,
                                          juce::File(), /*saveXlpeak=*/false);
    }
    return key;
}

// ─────────────────────────────────────────────────────────────────────────────
// Waveform mipmap bindings — multi-resolution peak data from WaveformMipmap.
// (Pipeline B retired — all callers now use Waveform_GetRegionPeaks instead.)
// ─────────────────────────────────────────────────────────────────────────────

#ifdef XLETH_DEBUG
namespace {
void wfbLog(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "[WaveformBridge] ");
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
    fflush(stderr);
}
}
#define WFB_LOG(...) wfbLog(__VA_ARGS__)
#else
#define WFB_LOG(...) ((void)0)
#endif

// SampleProcessor::measureLevels of a bank sample's PCM, for drawing Remove DC
// and Normalize. Main thread (getSampleShared).
static const SampleProcessor::LevelStats* bankLevelStats(int sampleBankId)
{
    // shortcut: never evicted; one small entry per bank id (ids are never reused).
    static std::unordered_map<int, SampleProcessor::LevelStats> memo;
    if (auto it = memo.find(sampleBankId); it != memo.end()) return &it->second;
    auto buf = sampleBank ? sampleBank->getSampleShared(sampleBankId) : nullptr;
    if (!buf || buf->getNumSamples() <= 0) return nullptr;
    return &memo.emplace(sampleBankId, SampleProcessor::measureLevels(*buf)).first->second;
}

// Helper: apply SampleProcessor's polarity and reverse flags to merged peak
// output in-place. Remove DC and Normalize go per channel, through
// SampleProcessor::applyLevelFlagsToPeaks, before the merge.
static void applyPeakTransforms(float* peaks, int numCols,
                                 const SampleRegion* region, int slotIndex = 0)
{
    if (!region) return;
    const SampleSlot& slot = region->slot(slotIndex);

    // Polarity invert: negate min/max and swap them.  RMS is unaffected.
    if (slot.polarityReversed) {
        for (int i = 0; i < numCols; ++i) {
            const int idx = i * 3;
            const float oldMin = peaks[idx];
            const float oldMax = peaks[idx + 1];
            peaks[idx]     = -oldMax;
            peaks[idx + 1] = -oldMin;
            // peaks[idx + 2] (rms) unchanged
        }
    }

    // Reverse: reverse the order of [min,max,rms] triples.
    if (slot.reversed) {
        for (int i = 0; i < numCols / 2; ++i) {
            const int a = i * 3;
            const int b = (numCols - 1 - i) * 3;
            std::swap(peaks[a],     peaks[b]);
            std::swap(peaks[a + 1], peaks[b + 1]);
            std::swap(peaks[a + 2], peaks[b + 2]);
        }
    }
}

// waveform_getRegionPeaks(regionId, startTime, endTime, targetPixels, channel)
// Returns { peaks: Float32Array, needsRawSamples, ready, mapped, sampleRate, totalSamples }
JsonApi::Value Waveform_GetRegionPeaks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    // ── Build empty/not-ready result ─────────────────────────────────────
    // `mapped` is NOT the same thing as `ready`. ready=false used to mean both
    // "the mipmap is still generating, ask again" and "this region/slot has no
    // audio at all, there is nothing to wait for" — and callers, having no way
    // to tell those apart, polled the second case forever (a slot-1 waveform on
    // an unmapped slot retried every 150ms for the life of the panel).
    // mapped=false says the wait is pointless: draw an empty state, do not poll.
    auto makeResult = [&](bool ready, int sr = 0, int64_t total = 0, bool mapped = true) {
        auto obj = JsonApi::Object::New(env);
        auto ab = JsonApi::ArrayBuffer::New(env, 0);
        obj.Set("peaks",          JsonApi::Float32Array::New(env, 0, ab, 0));
        obj.Set("needsRawSamples", JsonApi::Boolean::New(env, false));
        obj.Set("ready",          JsonApi::Boolean::New(env, ready));
        obj.Set("mapped",         JsonApi::Boolean::New(env, mapped));
        obj.Set("sampleRate",     JsonApi::Number::New(env, sr));
        obj.Set("totalSamples",   JsonApi::Number::New(env, static_cast<double>(total)));
        return obj;
    };

    if (!g_timeline || !audioEngine || !sampleBank || !g_mipmapCache) {
        WFB_LOG("getRegionPeaks: engine/timeline not initialised");
        return makeResult(false);
    }
    if (info.Length() < 5 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env,
            "waveform_getRegionPeaks(regionId, startTime, endTime, targetPixels, channel)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int    regionId     = info[0].As<JsonApi::Number>().Int32Value();
    const double startTime    = info[1].As<JsonApi::Number>().DoubleValue();
    const double endTime      = info[2].As<JsonApi::Number>().DoubleValue();
    const int    targetPixels = std::max(1, std::min(info[3].As<JsonApi::Number>().Int32Value(), 16000));
    const int    channel      = info[4].As<JsonApi::Number>().Int32Value();
    // Optional 6th arg: which slot's audio to draw (default 0). -1 is the region's
    // own audio without the sampler's flags or PREP bake: what its clips play.
    const int    slotIndex    = (info.Length() >= 6 && info[5].IsNumber())
                              ? info[5].As<JsonApi::Number>().Int32Value() : 0;

    WFB_LOG("getRegionPeaks: region=%d t=%.3f–%.3f px=%d ch=%d slot=%d",
            regionId, startTime, endTime, targetPixels, channel, slotIndex);

    // ── Look up mipmap ───────────────────────────────────────────────────
    // A PREP-baked slot draws its BAKED audio: that is what plays, and what the
    // trim and loop markers overlaid on this waveform are indices into. Falls
    // back to the raw SampleBank mipmap when PREP is bypassed or still baking.
    const std::string prepKey = slotIndex >= 0 ? ensurePreparedSlotMipmap(regionId, slotIndex)
                                               : std::string();
    const bool usingPrepared  = !prepKey.empty();

    int sampleBankId = -1;
    std::shared_ptr<WaveformMipmap> mm;

    if (usingPrepared) {
        mm = g_mipmapCache->get(prepKey);
        if (!mm) {
            // Generation is still running on its background thread.
            WFB_LOG("getRegionPeaks: region %d slot %d prep mipmap not ready",
                    regionId, slotIndex);
            return makeResult(false);
        }
    } else {
        sampleBankId =
            audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);
        if (sampleBankId < 0) {
            WFB_LOG("getRegionPeaks: region %d -> sampleBankId=-1 (not mapped)", regionId);
            return makeResult(false, 0, 0, /*mapped=*/false);
        }
        mm = g_mipmapCache->get(std::to_string(sampleBankId));
        if (!mm) {
            WFB_LOG("getRegionPeaks: region %d -> sampleBankId=%d, mipmap not ready", regionId, sampleBankId);
            return makeResult(false);
        }
    }

    const int sr = mm->getSampleRate();
    const int64_t totalSamples = mm->getTotalSamples();
    const int numChannels = mm->getNumChannels();

    // ── Convert time to sample positions ─────────────────────────────────
    // endTime < 0 means "to end of sample" (same convention as getFilePeaks)
    double effectiveEnd = endTime;
    if (effectiveEnd < 0.0 && sr > 0)
        effectiveEnd = static_cast<double>(totalSamples) / sr;

    int64_t startSample = static_cast<int64_t>(startTime * sr);
    int64_t endSample   = static_cast<int64_t>(effectiveEnd * sr);
    startSample = std::max(int64_t(0), std::min(startSample, totalSamples));
    endSample   = std::max(startSample, std::min(endSample, totalSamples));

    // applyPeakTransforms flips the columns of a reversed slot; a partial window
    // also has to be read from the mirrored end of the audio.
    const SampleRegion* region = (usingPrepared || slotIndex < 0) ? nullptr : g_timeline->getRegion(regionId);
    if (region && region->slot(slotIndex).reversed) {
        const int64_t mirroredStart = totalSamples - endSample;
        endSample   = totalSamples - startSample;
        startSample = mirroredStart;
    }

    if (startSample >= endSample) {
        WFB_LOG("getRegionPeaks: region %d empty range after clamping (start=%lld end=%lld)",
                regionId, (long long)startSample, (long long)endSample);
        return makeResult(true, sr, totalSamples);
    }

    // ── Allocate output ──────────────────────────────────────────────────
    const size_t floatCount = static_cast<size_t>(targetPixels) * 3;
    auto ab = JsonApi::ArrayBuffer::New(env, floatCount * sizeof(float));
    float* outBuf = static_cast<float*>(ab.Data());
    std::memset(outBuf, 0, floatCount * sizeof(float));

    bool needsRaw = false;
    int cols = 0;

    // Remove DC / Normalize for the RAW mipmap (region is null for a prepared
    // one, which already holds the processed audio).
    const SampleSlot* flagSlot = region ? &region->slot(slotIndex) : nullptr;
    const SampleProcessor::Flags levelFlags{ flagSlot && flagSlot->dcOffsetRemoved,
                                             flagSlot && flagSlot->normalized };
    const SampleProcessor::LevelStats* lvl =
        (levelFlags.dcOffsetRemoved || levelFlags.normalized) ? bankLevelStats(sampleBankId) : nullptr;
    const auto level = [&](float* p, int ch) {
        if (lvl) SampleProcessor::applyLevelFlagsToPeaks(p, cols, ch, *lvl, levelFlags);
    };

    if (channel >= 0 && channel < numChannels) {
        // ── Single channel ───────────────────────────────────────────────
        cols = mm->getPeaks(channel, startSample, endSample,
                            targetPixels, outBuf, static_cast<int>(floatCount),
                            needsRaw);
        level(outBuf, channel);
    } else {
        // ── Merge all channels (channel == -1) ───────────────────────────
        // Query ch0 into outBuf, then merge remaining channels
        cols = mm->getPeaks(0, startSample, endSample,
                            targetPixels, outBuf, static_cast<int>(floatCount),
                            needsRaw);
        level(outBuf, 0);

        if (numChannels > 1 && cols > 0) {
            std::vector<float> chBuf(static_cast<size_t>(cols) * 3);
            for (int ch = 1; ch < numChannels; ++ch) {
                bool nr = false;
                mm->getPeaks(ch, startSample, endSample,
                             targetPixels, chBuf.data(),
                             static_cast<int>(chBuf.size()), nr);
                if (nr) needsRaw = true;
                level(chBuf.data(), ch);
                for (int c = 0; c < cols; ++c) {
                    const int idx = c * 3;
                    if (chBuf[idx]     < outBuf[idx])     outBuf[idx]     = chBuf[idx];     // min
                    if (chBuf[idx + 1] > outBuf[idx + 1]) outBuf[idx + 1] = chBuf[idx + 1]; // max
                    // RMS: sqrt(mean of per-channel rms^2)
                    const float r0 = outBuf[idx + 2];
                    const float r1 = chBuf[idx + 2];
                    outBuf[idx + 2] = std::sqrt((r0 * r0 + r1 * r1) / 2.0f);
                }
            }
        }
    }

    // ── Apply SampleProcessor display transforms ─────────────────────────
    // Only for the RAW mipmap. The destructive flags are applied to the buffer
    // BEFORE it is handed to the bake, so a prepared mipmap already has them
    // baked in — re-applying here would reverse a reversed sample back again.
    if (region)
        applyPeakTransforms(outBuf, cols, region, slotIndex);

    // ── Return result ────────────────────────────────────────────────────
    auto result = JsonApi::Object::New(env);
    result.Set("peaks",          JsonApi::Float32Array::New(env, floatCount, ab, 0));
    result.Set("needsRawSamples", JsonApi::Boolean::New(env, needsRaw));
    result.Set("ready",          JsonApi::Boolean::New(env, true));
    result.Set("sampleRate",     JsonApi::Number::New(env, sr));
    result.Set("totalSamples",   JsonApi::Number::New(env, static_cast<double>(totalSamples)));
    return result;
}

// waveform_getRawSamples(regionId, startSample, endSample, channel)
// Returns { samples: Float32Array, sampleRate: number }
JsonApi::Value Waveform_GetRawSamples(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    auto makeEmpty = [&]() {
        auto obj = JsonApi::Object::New(env);
        auto ab = JsonApi::ArrayBuffer::New(env, 0);
        obj.Set("samples",    JsonApi::Float32Array::New(env, 0, ab, 0));
        obj.Set("sampleRate", JsonApi::Number::New(env, 0));
        return obj;
    };

    if (!g_timeline || !audioEngine || !sampleBank || !g_mipmapCache) return makeEmpty();
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "waveform_getRawSamples(regionId, startSample, endSample, channel)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int     regionId    = info[0].As<JsonApi::Number>().Int32Value();
    const int64_t startSample = static_cast<int64_t>(info[1].As<JsonApi::Number>().DoubleValue());
    const int64_t endSample   = static_cast<int64_t>(info[2].As<JsonApi::Number>().DoubleValue());
    const int     channel     = info[3].As<JsonApi::Number>().Int32Value();
    // Optional 5th arg: which slot's audio to read (default 0).
    const int     slotIndex   = (info.Length() >= 5 && info[4].IsNumber())
                              ? info[4].As<JsonApi::Number>().Int32Value() : 0;

    // Same buffer the peaks are drawn from: a PREP-baked slot reads its BAKED
    // audio (what plays, and what trim / loop indices point into), else the raw
    // bank sample with the slot's destructive flags applied below.
    const std::string prepKey = ensurePreparedSlotMipmap(regionId, slotIndex);
    int sampleBankId = -1;
    std::shared_ptr<WaveformMipmap> mm;
    if (!prepKey.empty()) {
        mm = g_mipmapCache->get(prepKey);
    } else {
        sampleBankId = audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, slotIndex);
        if (sampleBankId < 0) return makeEmpty();
        mm = g_mipmapCache->get(std::to_string(sampleBankId));
    }
    if (!mm) return makeEmpty();

    const int sr = mm->getSampleRate();
    const int numChannels = mm->getNumChannels();
    const int count = static_cast<int>(std::max(int64_t(0), endSample - startSample));
    if (count == 0) return makeEmpty();

    // A reversed slot plays the buffer backwards: read the mirrored window
    // (reversed again below), as getRegionPeaks does.
    const SampleRegion* region = prepKey.empty() ? g_timeline->getRegion(regionId) : nullptr;
    const SampleSlot* flagSlot = region ? &region->slot(slotIndex) : nullptr;
    int64_t readStart = startSample, readEnd = endSample;
    if (flagSlot && flagSlot->reversed) {
        readStart = mm->getTotalSamples() - endSample;
        readEnd   = mm->getTotalSamples() - startSample;
    }

    auto ab = JsonApi::ArrayBuffer::New(env, static_cast<size_t>(count) * sizeof(float));
    float* outBuf = static_cast<float*>(ab.Data());
    int written = 0;

    if (channel >= 0 && channel < numChannels) {
        written = mm->getRawSamples(channel, readStart, readEnd,
                                     outBuf, count);
    } else if (numChannels > 0) {
        // Merge: average all channels sample-by-sample
        written = mm->getRawSamples(0, readStart, readEnd, outBuf, count);
        if (numChannels > 1 && written > 0) {
            std::vector<float> chBuf(static_cast<size_t>(written));
            for (int ch = 1; ch < numChannels; ++ch) {
                mm->getRawSamples(ch, readStart, readEnd,
                                   chBuf.data(), written);
                for (int i = 0; i < written; ++i)
                    outBuf[i] += chBuf[i];
            }
            const float invCh = 1.0f / static_cast<float>(numChannels);
            for (int i = 0; i < written; ++i)
                outBuf[i] *= invCh;
        }
    }

    // The slot's destructive flags, in SampleProcessor::applyFlags order (raw
    // buffer only; a baked one already has them). A merged read is the channel
    // average, so its DC offset is the average of the channel means.
    if (flagSlot && (flagSlot->dcOffsetRemoved || flagSlot->normalized)) {
        if (const auto* lvl = bankLevelStats(sampleBankId)) {
            float mean = 0.0f;
            if (flagSlot->dcOffsetRemoved && !lvl->means.empty()) {
                if (channel >= 0 && channel < static_cast<int>(lvl->means.size()))
                    mean = lvl->means[static_cast<size_t>(channel)];
                else {
                    for (float m : lvl->means) mean += m;
                    mean /= static_cast<float>(lvl->means.size());
                }
            }
            const float peak = flagSlot->dcOffsetRemoved ? lvl->peakDc : lvl->peakRaw;
            const float gain = (flagSlot->normalized && peak >= 1.0e-9f) ? 1.0f / peak : 1.0f;
            for (int i = 0; i < written; ++i) outBuf[i] = (outBuf[i] - mean) * gain;
        }
    }
    if (flagSlot) {
        const SampleSlot& dispSlot = *flagSlot;
        if (dispSlot.polarityReversed) {
            for (int i = 0; i < written; ++i)
                outBuf[i] = -outBuf[i];
        }
        if (dispSlot.reversed) {
            std::reverse(outBuf, outBuf + written);
        }
    }

    auto result = JsonApi::Object::New(env);
    result.Set("samples",    JsonApi::Float32Array::New(env, static_cast<size_t>(count), ab, 0));
    result.Set("sampleRate", JsonApi::Number::New(env, sr));
    return result;
}

// waveform_getClipPeaks(clipId, startSec, endSec, numPeaks)
// Returns peaks from the ClipRenderCache processed buffer (stretch/pitch/reverse output).
// Returns { peaks: Float32Array, ready: bool, sampleRate: number, totalSamples: number }
// ready=false means the cache is a miss (buffer still building) — JS should fall back to
// the raw region waveform and retry after a short delay.
// Channels are merged (same as channel==-1 in getRegionPeaks).
// Peak format: [min, max, rms, min, max, rms, ...] — 3 floats per column.
JsonApi::Value Waveform_GetClipPeaks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    auto makeResult = [&](bool ready, int sr = 0, int64_t total = 0) {
        auto obj = JsonApi::Object::New(env);
        auto ab  = JsonApi::ArrayBuffer::New(env, 0);
        obj.Set("peaks",        JsonApi::Float32Array::New(env, 0, ab, 0));
        obj.Set("ready",        JsonApi::Boolean::New(env, ready));
        obj.Set("sampleRate",   JsonApi::Number::New(env, sr));
        obj.Set("totalSamples", JsonApi::Number::New(env, static_cast<double>(total)));
        return obj;
    };

    if (!g_timeline || !audioEngine) {
        return makeResult(false);
    }
    if (info.Length() < 4 || !info[0].IsNumber() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber()) {
        JsonApi::TypeError::New(env,
            "waveform_getClipPeaks(clipId, startSec, endSec, numPeaks)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const int    clipId   = info[0].As<JsonApi::Number>().Int32Value();
    const double startSec = info[1].As<JsonApi::Number>().DoubleValue();
    const double endSec   = info[2].As<JsonApi::Number>().DoubleValue();
    const int    numPeaks = std::max(1, std::min(info[3].As<JsonApi::Number>().Int32Value(), 16000));

    const auto& mix = audioEngine->getMixEngine();
    const auto buf = mix.getClipProcessedBuffer(clipId);   // pinned for this read
    if (!buf) {
        // Cache miss (buffer building) or clip has identity params — signal not-ready.
        return makeResult(false);
    }

    const double sr         = mix.getPreparedSampleRate();
    const int    numCh      = buf->getNumChannels();
    // The buffer carries a fade-out tail past the clip's end; draw the clip.
    const int    numSamples = std::max(0, buf->getNumSamples() - ClipRenderCache::tailSamples(sr));

    // Map time window to sample range.  endSec <= 0 means "full buffer".
    const double effEnd = (endSec > 0.0) ? endSec
                                          : (sr > 0.0 ? static_cast<double>(numSamples) / sr : 0.0);
    int64_t startSamp = static_cast<int64_t>(startSec * sr);
    int64_t endSamp   = static_cast<int64_t>(effEnd   * sr);
    startSamp = std::max(int64_t(0), std::min(startSamp, static_cast<int64_t>(numSamples)));
    endSamp   = std::max(startSamp,  std::min(endSamp,   static_cast<int64_t>(numSamples)));

    if (startSamp >= endSamp || numCh == 0) {
        return makeResult(true, static_cast<int>(sr), numSamples);
    }

    const size_t floatCount = static_cast<size_t>(numPeaks) * 3;
    auto   ab     = JsonApi::ArrayBuffer::New(env, floatCount * sizeof(float));
    float* outBuf = static_cast<float*>(ab.Data());
    std::memset(outBuf, 0, floatCount * sizeof(float));

    const int64_t rangeLen    = endSamp - startSamp;
    const double  sampPerCol  = static_cast<double>(rangeLen) / numPeaks;

    for (int col = 0; col < numPeaks; ++col) {
        const int64_t cs = startSamp + static_cast<int64_t>(col       * sampPerCol);
        const int64_t ce = startSamp + static_cast<int64_t>((col + 1) * sampPerCol);
        // At least one sample: past sample zoom an empty column would read as silence.
        const int64_t csClamped = std::max(int64_t(0), std::min(cs, static_cast<int64_t>(numSamples) - 1));
        const int64_t ceClamped = std::max(csClamped + 1, std::min(ce, static_cast<int64_t>(numSamples)));

        float mn = 0.0f, mx = 0.0f, rmsAcc = 0.0f;
        int   count = 0;
        bool  firstSamp = true;

        for (int ch = 0; ch < numCh; ++ch) {
            const float* data = buf->getReadPointer(ch);
            for (int64_t s = csClamped; s < ceClamped; ++s) {
                const float v = data[s];
                if (firstSamp) { mn = mx = v; firstSamp = false; }
                else { if (v < mn) mn = v; if (v > mx) mx = v; }
                rmsAcc += v * v;
                ++count;
            }
        }

        const int idx   = col * 3;
        outBuf[idx]     = mn;
        outBuf[idx + 1] = mx;
        outBuf[idx + 2] = count > 0 ? std::sqrt(rmsAcc / static_cast<float>(count)) : 0.0f;
    }

    auto result = JsonApi::Object::New(env);
    result.Set("peaks",        JsonApi::Float32Array::New(env, floatCount, ab, 0));
    result.Set("ready",        JsonApi::Boolean::New(env, true));
    result.Set("sampleRate",   JsonApi::Number::New(env, static_cast<int>(sr)));
    result.Set("totalSamples", JsonApi::Number::New(env, static_cast<double>(numSamples)));
    return result;
}

// waveform_getFilePeaks(filePath, startTime, endTime, targetPixels, channel)
// For files not yet imported (SamplePicker, SyllableSplitter browsing).
// Returns same shape as waveform_getRegionPeaks.
JsonApi::Value Waveform_GetFilePeaks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    auto makeResult = [&](bool ready, int sr = 0, int64_t total = 0, bool error = false) {
        auto obj = JsonApi::Object::New(env);
        auto ab = JsonApi::ArrayBuffer::New(env, 0);
        obj.Set("peaks",          JsonApi::Float32Array::New(env, 0, ab, 0));
        obj.Set("needsRawSamples", JsonApi::Boolean::New(env, false));
        obj.Set("ready",          JsonApi::Boolean::New(env, ready));
        obj.Set("error",          JsonApi::Boolean::New(env, error));
        obj.Set("sampleRate",     JsonApi::Number::New(env, sr));
        obj.Set("totalSamples",   JsonApi::Number::New(env, static_cast<double>(total)));
        obj.Set("duration",       JsonApi::Number::New(env, sr > 0 ? static_cast<double>(total) / sr : 0.0));
        return obj;
    };

    if (!g_mipmapCache) return makeResult(false);
    if (info.Length() < 5 || !info[0].IsString() || !info[1].IsNumber() ||
        !info[2].IsNumber() || !info[3].IsNumber() || !info[4].IsNumber()) {
        JsonApi::TypeError::New(env,
            "waveform_getFilePeaks(filePath, startTime, endTime, targetPixels, channel)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    const std::string filePath     = info[0].As<JsonApi::String>().Utf8Value();
    const double      startTime    = info[1].As<JsonApi::Number>().DoubleValue();
    double            endTime      = info[2].As<JsonApi::Number>().DoubleValue();
    const int         targetPixels = std::max(1, std::min(info[3].As<JsonApi::Number>().Int32Value(), 16000));
    const int         channel      = info[4].As<JsonApi::Number>().Int32Value();

    WFB_LOG("getFilePeaks: %s t=%.3f–%.3f px=%d ch=%d",
            filePath.c_str(), startTime, endTime, targetPixels, channel);

    auto audioFile = juce::File(juce::String(filePath));
    if (!audioFile.existsAsFile()) return makeResult(true);

    // ── Get or generate mipmap (synchronous for SamplePicker) ────────────
    const std::string key = "file:" + filePath;
    auto mm = g_mipmapCache->get(key);
    if (!mm) {
        // Generate synchronously — SamplePicker expects a blocking call.
        //
        // waveform_getFilePeaks runs on the worker's JS thread, so two of
        // these can never overlap: publishing the finished mipmap under `key`
        // here is what stops the next caller from decoding the same source all
        // over again.  This used to hand the key to the cache's *asynchronous*
        // generateFromFile and throw the synchronous result away, so every
        // call decoded the file twice and left the cache empty for the next
        // one — several full decodes of the same media in flight at once.
        const juce::File peakFile(audioFile.getFullPathName() + ".xlpeak");
        const uint64_t   hash = WaveformMipmap::computeSourceHash(audioFile);

        auto generated = std::make_shared<WaveformMipmap>();
        if (!(peakFile.existsAsFile() && generated->loadFromFile(peakFile, hash))) {
            if (!generated->generateFromFile(audioFile)) {
                WFB_LOG("getFilePeaks: generation failed for %s", filePath.c_str());
                return makeResult(true, 0, 0, true);
            }
            generated->saveToFile(peakFile);
        }
        g_mipmapCache->insert(key, generated);
        mm = std::move(generated);
    }

    // ── Mipmap is cached and ready ───────────────────────────────────────
    const int sr = mm->getSampleRate();
    const int64_t totalSamples = mm->getTotalSamples();
    const int numChannels = mm->getNumChannels();

    if (endTime < 0.0) endTime = static_cast<double>(totalSamples) / sr;

    int64_t startSmp = static_cast<int64_t>(startTime * sr);
    int64_t endSmp   = static_cast<int64_t>(endTime * sr);
    startSmp = std::max(int64_t(0), std::min(startSmp, totalSamples));
    endSmp   = std::max(startSmp, std::min(endSmp, totalSamples));
    if (startSmp >= endSmp) return makeResult(true, sr, totalSamples);

    const size_t floatCount = static_cast<size_t>(targetPixels) * 3;
    auto ab = JsonApi::ArrayBuffer::New(env, floatCount * sizeof(float));
    float* outBuf = static_cast<float*>(ab.Data());
    std::memset(outBuf, 0, floatCount * sizeof(float));
    bool needsRaw = false;

    if (channel >= 0 && channel < numChannels) {
        mm->getPeaks(channel, startSmp, endSmp,
                     targetPixels, outBuf, static_cast<int>(floatCount),
                     needsRaw);
    } else {
        mm->getPeaks(0, startSmp, endSmp,
                     targetPixels, outBuf, static_cast<int>(floatCount),
                     needsRaw);
        if (numChannels > 1) {
            std::vector<float> chBuf(floatCount);
            for (int ch = 1; ch < numChannels; ++ch) {
                bool nr = false;
                mm->getPeaks(ch, startSmp, endSmp,
                             targetPixels, chBuf.data(),
                             static_cast<int>(chBuf.size()), nr);
                for (int c = 0; c < targetPixels; ++c) {
                    const int idx = c * 3;
                    if (chBuf[idx]     < outBuf[idx])     outBuf[idx]     = chBuf[idx];
                    if (chBuf[idx + 1] > outBuf[idx + 1]) outBuf[idx + 1] = chBuf[idx + 1];
                    const float r0 = outBuf[idx + 2], r1 = chBuf[idx + 2];
                    outBuf[idx + 2] = std::sqrt((r0 * r0 + r1 * r1) / 2.0f);
                }
            }
        }
    }

    auto result = JsonApi::Object::New(env);
    result.Set("peaks",          JsonApi::Float32Array::New(env, floatCount, ab, 0));
    result.Set("needsRawSamples", JsonApi::Boolean::New(env, needsRaw));
    result.Set("ready",          JsonApi::Boolean::New(env, true));
    result.Set("error",          JsonApi::Boolean::New(env, false));
    result.Set("sampleRate",     JsonApi::Number::New(env, sr));
    result.Set("totalSamples",   JsonApi::Number::New(env, static_cast<double>(totalSamples)));
    result.Set("duration",       JsonApi::Number::New(env, static_cast<double>(totalSamples) / sr));
    return result;
}
