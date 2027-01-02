// XlethSvcRegionMedia.cpp — Region audio and video load, export, swap and revert RPC handlers and the helpers only they use.

#include "util/MediaInput.h"
#include "ProxyTranscoder.h"
#include "commands/TimelineCommands.h"
#include "export/AudioExporter.h"
#include "export/ExportNaming.h"
#include "XlethDebug.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
}

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcRegionMedia.h"

using namespace xleth::svc;

// ─────────────────────────────────────────────────────────────────────────────
// Phase 1 — Audio (MixEngine)
// ─────────────────────────────────────────────────────────────────────────────

// audio_mapRegionToSample(regionId, sampleBankId) — links a Timeline region to
// a SampleBank slot so MixEngine can play timeline clips.
void Audio_MapRegionToSample(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_mapRegionToSample(regionId: number, sampleBankId: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int regionId    = info[0].As<JsonApi::Number>().Int32Value();
    int sampleBankId = info[1].As<JsonApi::Number>().Int32Value();
    std::cout << "[Bridge] → audio.mapRegionToSample region=" << regionId
              << " sample=" << sampleBankId << "\n" << std::flush;
    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleBankId);
    // Samplers copy their PCM: rebuild the ones this remap just made stale.
    refreshStaleSamplers();
}

// audio_loadSourceRegion(filePath, startTime, endTime) → sampleId
// Decodes a time range from any media file via FFmpeg and stores in SampleBank.
JsonApi::Value Audio_LoadSourceRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }
    if (info.Length() < 3 || !info[0].IsString() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_loadSourceRegion(filePath: string, startTime: number, endTime: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    std::string filePath = info[0].As<JsonApi::String>().Utf8Value();
    double startTime     = info[1].As<JsonApi::Number>().DoubleValue();
    double endTime       = info[2].As<JsonApi::Number>().DoubleValue();

    BridgeCallLog log("audio.loadSourceRegion");
    int id = sampleBank->loadSampleFromSource(filePath, startTime, endTime,
                                               audioEngine->getSampleRate());
    triggerMipmapGeneration(id, filePath, /*saveXlpeak=*/false);
    log.done(std::to_string(id));
    return JsonApi::Number::New(env, id);
}

// ── Sample Export / Swap ──────────────────────────────────────────────────────

namespace {

// Append a WAV smpl chunk (root note) to an existing WAV file, then update
// the RIFF size field at offset 4. The smpl chunk is 44 bytes (8 hdr + 36 data).
void appendSmplChunk(const juce::File& file, int rootNote, double sampleRate)
{
    if (rootNote < 0 || !file.existsAsFile()) return;

    juce::FileOutputStream fout(file, 0); // 0 = unbuffered, supports setPosition
    if (!fout.openedOk()) return;

    const int64_t fileSize = file.getSize();

    auto writeLe32 = [&](uint32_t v) {
        uint8_t b[4] = { (uint8_t)v, (uint8_t)(v>>8), (uint8_t)(v>>16), (uint8_t)(v>>24) };
        fout.write(b, 4);
    };

    // Append smpl chunk at end
    fout.setPosition(fileSize);
    fout.write("smpl", 4);
    writeLe32(36);                                                // chunk data size
    writeLe32(0);                                                 // Manufacturer
    writeLe32(0);                                                 // Product
    writeLe32(sampleRate > 0
        ? static_cast<uint32_t>(1000000000.0 / sampleRate) : 0); // Sample Period (ns)
    writeLe32(static_cast<uint32_t>(rootNote));                   // MIDI Unity Note
    writeLe32(0);                                                 // MIDI Pitch Fraction
    writeLe32(0);                                                 // SMPTE Format
    writeLe32(0);                                                 // SMPTE Offset
    writeLe32(0);                                                 // Num Sample Loops
    writeLe32(0);                                                 // Sampler Data

    // Update RIFF size at offset 4: new RIFF size = (fileSize + 44) - 8
    const uint32_t newRiffSize = static_cast<uint32_t>(fileSize - 8 + 44);
    fout.setPosition(4);
    writeLe32(newRiffSize);
    fout.flush();
}

} // namespace

// audio_exportRegion(regionId) → { success, path, duration }
// Decodes the region audio at native source sample rate and writes it to
// exports/{SourceName}_{Label}_{RegionName}.wav. Appends a smpl chunk if
// region.rootNote >= 0.
JsonApi::Value Audio_ExportRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("audio_exportRegion(regionId: number)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.exportRegion");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");

    // Build filename using the caller-supplied naming format (default: sampleNameOnly).
    const std::string format = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : "sampleNameOnly";
    const std::string srcStem = juce::File(juce::String(source->fileName))
                                     .getFileNameWithoutExtension()
                                     .toStdString();
    const std::string labelStr = sampleLabelToString(region->label);
    std::string filename = buildExportFilename(srcStem, labelStr, region->name, format);

    const std::string outputPath = g_projectManager->getExportsDir() + "/" + filename;

    // Swap-aware: if the region has swapped-in audio (edited via Sample Sandbox and
    // applied through Swap Audio), export THAT file in full rather than re-decoding
    // the original source at [startTime, endTime] — mirrors Audio_LoadRegionAudio.
    int sampleId = -1;
    int nativeRate = 0;
    if (region->hasSwappedAudio && !region->swappedAudioPath.empty()) {
        const auto probed = probeAudioInfo(region->swappedAudioPath);
        nativeRate = probed.sampleRate;
        const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
        sampleId = sampleBank->loadSampleFromSource(
            region->swappedAudioPath, 0.0, endT, static_cast<double>(nativeRate));
    } else {
        // Probe the source's native sample rate — export at native rate, no resampling.
        nativeRate = probeAudioInfo(source->filePath).sampleRate;
        // Decode region audio with nativeRate as target so SWR is a no-op (src==dst).
        sampleId = sampleBank->loadSampleFromSource(
            source->filePath, region->startTime, region->endTime,
            static_cast<double>(nativeRate));
    }
    if (sampleId < 0) return fail("Audio decode failed.");

    const juce::AudioBuffer<float>* buf = sampleBank->getSample(sampleId);
    if (!buf || buf->getNumSamples() == 0) return fail("Empty audio buffer.");

    // Write WAV using JUCE (clean, cross-platform, handles format correctly)
    juce::WavAudioFormat wavFmt;
    auto outFile = juce::File(juce::String(outputPath)); // auto avoids most-vexing-parse
    // JUCE opens an existing file at its END: re-exporting the same name appended
    // after the old WAV, whose header still said the old length (issue #26).
    if (outFile.existsAsFile() && !outFile.deleteFile()) return fail("Cannot replace the existing export.");
    auto outStream = outFile.createOutputStream();
    if (!outStream || !outStream->openedOk())
        return fail("Cannot create output file.");

    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(
            outStream.release(),                          // WavAudioFormat takes ownership
            static_cast<double>(nativeRate),
            static_cast<unsigned int>(buf->getNumChannels()),
            16, {}, 0));
    if (!writer) return fail("WAV writer creation failed.");

    writer->writeFromAudioSampleBuffer(*buf, 0, buf->getNumSamples());
    writer.reset(); // flush + close file

    // Append smpl chunk with root note (file must be closed first)
    // Slot 0 is the region's own audio, which is what this export writes.
    if (region->slot(0).rootNote >= 0)
        appendSmplChunk(outFile, region->slot(0).rootNote, static_cast<double>(nativeRate));

    // Actual written duration, not the (possibly stale, swap-agnostic) region span.
    const double duration = static_cast<double>(buf->getNumSamples()) / nativeRate;
    log.done(filename);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",  JsonApi::Boolean::New(env, true));
    result.Set("path",     JsonApi::String::New(env, outputPath));
    result.Set("duration", JsonApi::Number::New(env, duration));
    return result;
}

// audio_swapRegionAudio(regionId, processedFilePath) → { success, swappedPath }
// Copies the processed WAV to swapped/, loads it into SampleBank at engine rate,
// remaps the region in MixEngine, and sets region.hasSwappedAudio = true.
JsonApi::Value Audio_SwapRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("audio_swapRegionAudio(regionId: number, processedFilePath: string)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("audio.swapRegionAudio");

    SampleRegion* region = g_timeline->getRegionMutable(regionId);
    if (!region) return fail("Region not found.");

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) return fail("Processed file not found.");

    // Copy to swapped/ as r<regionId>_<name>: two regions swapped from same-named
    // files each keep their own copy (issue #26). A file already in place is kept.
    const std::string prefix = "r" + std::to_string(regionId) + "_";
    std::string destName = srcFile.getFileName().toStdString();
    if (destName.rfind(prefix, 0) != 0) destName = prefix + destName;
    const std::string destPath = g_projectManager->getSwappedDir() + "/" + destName;
    auto destFile = juce::File(juce::String(destPath));
    if (destFile != srcFile) {
        if (destFile.existsAsFile()) destFile.deleteFile();
        if (!srcFile.copyFileTo(destFile)) return fail("File copy to swapped/ failed.");
    }

    // Load swapped audio at engine rate. Probe real file duration first —
    // passing a huge endTime (e.g. 999999.0) makes SampleBank reserve a buffer
    // sized for that duration, which blows the allocator.
    const auto probed = probeAudioInfo(destPath);
    const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
    const double engineRate = g_timeline->getSampleRate();
    const int sampleId = sampleBank->loadSampleFromSource(destPath, 0.0, endT, engineRate);
    if (sampleId < 0) return fail("Failed to decode swapped audio.");
    triggerMipmapGeneration(sampleId, destPath, /*saveXlpeak=*/true);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    refreshSamplerForRegion(regionId);

    region->swappedAudioPath        = destPath;
    region->hasSwappedAudio         = true;
    region->swappedAudioDurationSec = probed.duration > 0.0 ? probed.duration : 0.0;
    if (g_undoManager) g_undoManager->markDirty();

    log.done(destFile.getFileName().toStdString());

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",     JsonApi::Boolean::New(env, true));
    result.Set("swappedPath", JsonApi::String::New(env, destPath));
    return result;
}

// audio_revertRegionAudio(regionId) → { success }
// Reloads the original region audio from its source file, remaps it in
// MixEngine, and clears region.hasSwappedAudio.
JsonApi::Value Audio_RevertRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("audio_revertRegionAudio(regionId: number)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.revertRegionAudio");

    SampleRegion* region = g_timeline->getRegionMutable(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");

    const double engineRate = g_timeline->getSampleRate();
    const int sampleId = sampleBank->loadSampleFromSource(
        source->filePath, region->startTime, region->endTime, engineRate);
    if (sampleId < 0) return fail("Failed to decode original audio.");
    triggerMipmapGeneration(sampleId, source->filePath, /*saveXlpeak=*/false);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    refreshSamplerForRegion(regionId);

    region->swappedAudioPath        = "";
    region->hasSwappedAudio         = false;
    region->swappedAudioDurationSec = 0.0;
    if (g_undoManager) g_undoManager->markDirty();

    log.done(region->name);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, true));
    return result;
}

// audio_loadRegionAudio(regionId) → sampleId
// Swap-aware: decodes from the region's swappedAudioPath if hasSwappedAudio is
// set, otherwise from the region's source at [startTime, endTime]. Loads into
// SampleBank and maps the region → sample in MixEngine. Returns -1 on failure.
JsonApi::Value Audio_LoadRegionAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !sampleBank || !audioEngine) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "audio_loadRegionAudio(regionId: number)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, -1);
    }

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("audio.loadRegionAudio");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) {
        log.done("no region");
        return JsonApi::Number::New(env, -1);
    }

    const double engineRate = audioEngine->getSampleRate();
    int sampleId = -1;

    RegionAudioOrigin want;
    if (!regionAudioOriginFor(*region, engineRate, want)) {
        const bool swapped = region->hasSwappedAudio && !region->swappedAudioPath.empty();
        if (!swapped && !g_timeline->getSource(region->sourceId)) { log.done("no source"); return JsonApi::Number::New(env, -1); }
        log.done("decode failed");
        return JsonApi::Number::New(env, -1);
    }
    // The waveform mipmap follows the same file; only swapped audio (a file of
    // its own) keeps a .xlpeak sidecar.
    const std::string& mipmapSourcePath = want.path;
    const bool mipmapSaveXlpeak = want.toContainerEnd;

    // Already holding exactly this? (project_load decoded it, or an earlier
    // call did.) Then there is nothing to decode, nothing to remap and no clip
    // render to invalidate — only the waveform mipmap may still be missing,
    // and asking for it twice is harmless. See g_regionAudioOrigin.
    {
        const int mapped = audioEngine->getMixEngine().getSampleIdForRegionSlot(regionId, 0);
        const auto have = g_regionAudioOrigin.find(regionId);
        if (mapped >= 0 && have != g_regionAudioOrigin.end()
            && have->second.sampleId == mapped && have->second.sameSource(want)
            && sampleBank->getSample(mapped) != nullptr)
        {
            triggerMipmapGeneration(mapped, mipmapSourcePath, mipmapSaveXlpeak);
            log.done(std::to_string(mapped) + " (already loaded)");
            return JsonApi::Number::New(env, mapped);
        }
    }

    {
        SampleBank::SourceRequest req;
        req.filePath       = want.path;
        req.startTimeSec   = want.startTimeSec;
        req.endTimeSec     = want.endTimeSec;
        req.toContainerEnd = want.toContainerEnd;
        req.sampleRate     = want.sampleRate;
        sampleId = sampleBank->loadSamplesFromSources({ req }, engineRate).front();
    }

    if (sampleId < 0) { log.done("decode failed"); return JsonApi::Number::New(env, -1); }
    triggerMipmapGeneration(sampleId, mipmapSourcePath, mipmapSaveXlpeak);

    audioEngine->getMixEngine().mapRegionToSample(regionId, sampleId);
    want.sampleId = sampleId;
    g_regionAudioOrigin[regionId] = want;
    // Samplers copy their PCM: rebuild the ones this remap just made stale.
    refreshStaleSamplers();

    // Now that this region's audio is mapped, warm clip caches for any clips
    // referencing it that have non-identity processing params (pitch/stretch/reverse).
    // This is critical for project reload — refreshAllClipCaches() runs before
    // region audio is loaded, so clips miss their initial cache warm.
    {
        auto& mix = audioEngine->getMixEngine();
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || c->regionId != regionId) continue;
            if (mix.clipNeedsCacheRender(*c)) mix.invalidateClipCache(c->id, "audio_loadRegionAudio");
        }
    }

    log.done(std::to_string(sampleId));
    return JsonApi::Number::New(env, sampleId);
}

// audio_probeAudioDuration(filePath) → number (seconds, 0 on failure)
// Needed by UI to fetch waveform peaks from a swapped audio file.
JsonApi::Value Audio_ProbeAudioDuration(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "audio_probeAudioDuration(filePath: string)")
            .ThrowAsJavaScriptException();
        return JsonApi::Number::New(env, 0.0);
    }
    const std::string path = info[0].As<JsonApi::String>().Utf8Value();
    return JsonApi::Number::New(env, probeAudioInfo(path).duration);
}

// ─── Sample Video Export / Swap ─────────────────────────────────────────────
// Mirrors the Sample Audio Export/Swap feature above, but for the VIDEO stream
// only — the region's audio (audioFilePath / swappedAudioPath) is never
// touched by any of these three functions.

// Find a clip referencing regionId on a non-fullscreen track and (re)schedule
// its proxy transcode. Same clip-selection logic as timeline_modifyRegion's
// trim-change branch (XlethSvcRegions.cpp, Timeline_ModifyRegion) — kept as
// a private helper here since both Swap and Revert Video need it.
void reenqueueRegionProxy(int regionId, bool forceRetranscode) {
    if (!g_timeline) return;
    const GridLayout& gl = g_timeline->getGridLayout();
    std::unordered_set<int> fullscreenTracks;
    for (const auto& fl : gl.fullscreenLayers) {
        if (fl.trackId >= 0 && !fl.hasBox) fullscreenTracks.insert(fl.trackId);
    }
    for (const Clip* c : g_timeline->getAllClips()) {
        if (!c || c->regionId != regionId) continue;
        if (fullscreenTracks.count(c->trackId)) continue;
        maybeEnqueueRegionProxy(regionId, c->trackId, forceRetranscode);
        break;  // dedup in ProxyManager; one trigger is enough
    }
}

// Mux a VIDEO-ONLY file (already fully encoded, e.g. by
// ProxyTranscoder::transcodeSectionHQX) together with a separately-decoded PCM
// audio buffer into one output .mov. The video stream is STREAM-COPIED — it is
// already final-quality DNxHR, so re-decoding/re-encoding it here would only
// cost time and generation loss for nothing. The audio buffer is freshly
// encoded to PCM_S16LE: lossless, and needs no swr resampling since the caller
// decodes the buffer at exactly `audioSampleRate` already. audioBuffer may be
// nullptr/empty (source had no decodable audio) — the output is then a valid,
// playable video-only .mov.
static bool muxVideoSectionWithAudio(const std::string& videoOnlyPath,
                                     const juce::AudioBuffer<float>* audioBuffer,
                                     double audioSampleRate,
                                     const std::string& outputPath)
{
    AVFormatContext* inFmt          = nullptr;
    AVFormatContext* outFmt         = nullptr;
    AVCodecContext*  audEnc         = nullptr;
    AVFrame*         audFrame       = nullptr;
    AVPacket*        pkt            = av_packet_alloc();
    bool             headerWritten  = false;
    int              inVideoIdx     = -1;
    AVStream*        outVideoStream = nullptr;
    AVStream*        outAudioStream = nullptr;

    auto cleanup = [&]() {
        if (headerWritten && outFmt) av_write_trailer(outFmt);
        if (pkt)      av_packet_free(&pkt);
        if (audFrame) av_frame_free(&audFrame);
        if (audEnc)   avcodec_free_context(&audEnc);
        if (outFmt) {
            if (!(outFmt->oformat->flags & AVFMT_NOFILE) && outFmt->pb)
                avio_closep(&outFmt->pb);
            avformat_free_context(outFmt);
        }
        if (inFmt) avformat_close_input(&inFmt);
    };

    if (xleth::openMediaFile(&inFmt, videoOnlyPath.c_str()) < 0) {
        std::cerr << "[Video Export] Failed to reopen encoded video for muxing: "
                  << videoOnlyPath << "\n";
        cleanup(); return false;
    }
    if (avformat_find_stream_info(inFmt, nullptr) < 0) { cleanup(); return false; }
    inVideoIdx = av_find_best_stream(inFmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (inVideoIdx < 0) {
        std::cerr << "[Video Export] No video stream in encoded section\n";
        cleanup(); return false;
    }
    AVStream* inVideoStream = inFmt->streams[inVideoIdx];

    if (avformat_alloc_output_context2(&outFmt, nullptr, "mov", outputPath.c_str()) < 0 || !outFmt) {
        cleanup(); return false;
    }

    outVideoStream = avformat_new_stream(outFmt, nullptr);
    if (!outVideoStream ||
        avcodec_parameters_copy(outVideoStream->codecpar, inVideoStream->codecpar) < 0) {
        cleanup(); return false;
    }
    outVideoStream->codecpar->codec_tag = 0;   // let the mov muxer pick its own fourcc
    outVideoStream->time_base = inVideoStream->time_base;

    // Open + validate the PCM encoder BEFORE calling avformat_new_stream for it —
    // once a stream is added to outFmt there is no API to remove it, so on the
    // (unlikely) chance avcodec_open2 fails we must not have created the stream
    // yet, or avformat_write_header would choke on a stream with no codecpar.
    const bool wantAudio = audioBuffer && audioBuffer->getNumSamples() > 0 && audioSampleRate > 0.0;
    if (wantAudio) {
        const AVCodec* audCodec = avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
        if (!audCodec) {
            std::cerr << "[Video Export] PCM_S16LE encoder unavailable — exporting video-only\n";
        } else {
            AVCodecContext* trialEnc = avcodec_alloc_context3(audCodec);
            trialEnc->sample_fmt  = AV_SAMPLE_FMT_S16;
            trialEnc->sample_rate = static_cast<int>(audioSampleRate);
            trialEnc->time_base   = AVRational{ 1, trialEnc->sample_rate };
            av_channel_layout_default(&trialEnc->ch_layout, audioBuffer->getNumChannels());
            if (outFmt->oformat->flags & AVFMT_GLOBALHEADER)
                trialEnc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

            if (avcodec_open2(trialEnc, audCodec, nullptr) < 0) {
                std::cerr << "[Video Export] PCM encoder open failed — exporting video-only\n";
                avcodec_free_context(&trialEnc);
            } else {
                outAudioStream = avformat_new_stream(outFmt, nullptr);
                if (outAudioStream &&
                    avcodec_parameters_from_context(outAudioStream->codecpar, trialEnc) >= 0) {
                    audEnc = trialEnc;   // ownership transferred
                    outAudioStream->time_base = audEnc->time_base;
                } else {
                    outAudioStream = nullptr;
                    avcodec_free_context(&trialEnc);
                }
            }
        }
    }

    if (!(outFmt->oformat->flags & AVFMT_NOFILE) &&
        avio_open(&outFmt->pb, outputPath.c_str(), AVIO_FLAG_WRITE) < 0) {
        cleanup(); return false;
    }
    if (avformat_write_header(outFmt, nullptr) < 0) { cleanup(); return false; }
    headerWritten = true;

    // ── Stream-copy every video packet ────────────────────────────────────
    {
        AVPacket* vpkt = av_packet_alloc();
        while (vpkt && av_read_frame(inFmt, vpkt) >= 0) {
            if (vpkt->stream_index == inVideoIdx) {
                vpkt->stream_index = outVideoStream->index;
                av_packet_rescale_ts(vpkt, inVideoStream->time_base, outVideoStream->time_base);
                av_interleaved_write_frame(outFmt, vpkt);
            }
            av_packet_unref(vpkt);
        }
        if (vpkt) av_packet_free(&vpkt);
    }

    // ── Encode + write the PCM audio (if any) ─────────────────────────────
    if (outAudioStream && audEnc) {
        audFrame = av_frame_alloc();
        const int channels     = audioBuffer->getNumChannels();
        const int totalSamples = audioBuffer->getNumSamples();
        constexpr int kChunk   = 4096;
        std::vector<int16_t> interleaved(static_cast<size_t>(kChunk) * channels);
        int64_t samplePos = 0;

        auto drainAudioPackets = [&]() {
            while (true) {
                int rc = avcodec_receive_packet(audEnc, pkt);
                if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) break;
                if (rc < 0) break;
                pkt->stream_index = outAudioStream->index;
                av_packet_rescale_ts(pkt, audEnc->time_base, outAudioStream->time_base);
                av_interleaved_write_frame(outFmt, pkt);
                av_packet_unref(pkt);
            }
        };

        for (int offset = 0; offset < totalSamples && audFrame; offset += kChunk) {
            const int n = std::min(kChunk, totalSamples - offset);
            for (int ch = 0; ch < channels; ++ch) {
                const float* src = audioBuffer->getReadPointer(ch, offset);
                for (int i = 0; i < n; ++i) {
                    const float s = std::clamp(src[i], -1.0f, 1.0f);
                    interleaved[static_cast<size_t>(i) * channels + ch] =
                        static_cast<int16_t>(std::lround(s * 32767.0f));
                }
            }
            av_frame_unref(audFrame);
            audFrame->nb_samples  = n;
            audFrame->format      = AV_SAMPLE_FMT_S16;
            audFrame->sample_rate = audEnc->sample_rate;
            av_channel_layout_copy(&audFrame->ch_layout, &audEnc->ch_layout);
            if (av_frame_get_buffer(audFrame, 0) < 0) break;
            if (av_frame_make_writable(audFrame) < 0) break;
            std::memcpy(audFrame->data[0], interleaved.data(),
                        static_cast<size_t>(n) * channels * sizeof(int16_t));
            audFrame->pts = samplePos;
            samplePos += n;

            if (avcodec_send_frame(audEnc, audFrame) < 0) break;
            drainAudioPackets();
        }
        avcodec_send_frame(audEnc, nullptr);   // flush
        drainAudioPackets();
    }

    cleanup();
    return true;
}

// video_exportRegion(regionId) → { success, path, duration }
// Re-encodes the region's TRIMMED section — decoded from the ORIGINAL source
// (never the DNxHR proxy) — to a DNxHR HQX .mov at exports/
// {SourceName}_{Label}_{RegionName}.mov, at source resolution/frame rate,
// including the section's audio. A frame-accurate cut needs a real re-encode:
// the original is almost always inter-frame (H.264 YouTube rips etc.), so a
// stream/file copy can only land on GOP boundaries, not the user's exact trim.
JsonApi::Value Video_ExportRegion(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !sampleBank || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("video_exportRegion(regionId: number)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.exportRegion");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) return fail("Source not found for region.");
    if (!source->hasVideo) return fail("Region's source has no video stream.");

    auto srcFile = juce::File(juce::String(source->filePath));
    if (!srcFile.existsAsFile()) return fail("Original source video not found.");

    // ── Trim → absolute source-time cut range ─────────────────────────────
    // region->startTime/endTime bound the region's decode buffer in SOURCE-
    // FILE seconds. Within that buffer, smpStart/smpLength are a FINER trim
    // (Sampler panel drag handles) expressed in ENGINE-BUFFER SAMPLES — i.e.
    // samples of the buffer decoded at the engine's OWN sample rate, which is
    // whatever the audio device negotiated, NOT a fixed 44.1/48 kHz (that
    // exact assumption has shipped a pitch bug in this codebase before — see
    // srFactor in the clip export path). We therefore MEASURE the engine rate
    // at call time and convert smpStart/smpLength → seconds using it:
    //     offsetSec   = smpStart  / engineRate
    //     lengthSec   = smpLength / engineRate     (smpLength == 0 ⇒ to the end)
    //     cutInSec    = region->startTime + offsetSec
    //     cutOutSec   = smpLength > 0 ? cutInSec + lengthSec : region->endTime
    const double engineRate = g_timeline->getSampleRate();
    double cutInSec  = region->startTime;
    double cutOutSec = region->endTime;
    if (engineRate > 0.0) {
        cutInSec = region->startTime + static_cast<double>(region->slot(0).smpStart) / engineRate;
        if (region->slot(0).smpLength > 0) {
            cutOutSec = cutInSec
                      + static_cast<double>(region->slot(0).smpLength) / engineRate;
        }
    }
    cutInSec  = std::clamp(cutInSec,  region->startTime, region->endTime);
    cutOutSec = std::clamp(cutOutSec, cutInSec,           region->endTime);
    if (cutOutSec <= cutInSec) return fail("Trimmed section is empty.");

    std::cout << "[Video Export] region=" << regionId
              << " engineRate=" << engineRate << "Hz"
              << " smpStart=" << region->slot(0).smpStart
              << " smpLength=" << region->slot(0).smpLength
              << " -> cut [" << cutInSec << ", " << cutOutSec << ") of "
              << source->filePath << "\n";

    const std::string format = (info.Length() >= 2 && info[1].IsString())
        ? info[1].As<JsonApi::String>().Utf8Value()
        : "sampleNameOnly";
    const std::string srcStem = srcFile.getFileNameWithoutExtension().toStdString();
    const std::string labelStr = sampleLabelToString(region->label);
    std::string filename = buildExportFilename(srcStem, labelStr, region->name, format, "mov");

    const std::string outputPath = g_projectManager->getExportsDir() + "/" + filename;
    const std::string tempVideoPath = outputPath + ".video.tmp.mov";
    juce::File(juce::String(tempVideoPath)).deleteFile();   // stale leftover from a crashed run

    // ── Video: re-encode the exact section, native resolution, DNxHR HQX ──
    if (!ProxyTranscoder::transcodeSectionHQX(source->filePath, tempVideoPath, cutInSec, cutOutSec, source->turn())) {
        juce::File(juce::String(tempVideoPath)).deleteFile();
        return fail("Video section encode failed.");
    }

    // ── Audio: decode the same section at the source's native rate ────────
    // (mirrors Audio_ExportRegion — native rate, no resampling artifacts)
    const int nativeRate = probeAudioInfo(source->filePath).sampleRate;
    const juce::AudioBuffer<float>* audioBuf = nullptr;
    const int audioSampleId = sampleBank->loadSampleFromSource(
        source->filePath, cutInSec, cutOutSec, static_cast<double>(nativeRate));
    if (audioSampleId >= 0) audioBuf = sampleBank->getSample(audioSampleId);
    if (!audioBuf || audioBuf->getNumSamples() == 0)
        std::cerr << "[Video Export] No audio decoded for section — exporting video-only.\n";

    // ── Mux video (stream-copy) + audio (fresh PCM encode) into one .mov ──
    auto destFile = juce::File(juce::String(outputPath));
    if (destFile.existsAsFile()) destFile.deleteFile();
    const bool muxOk = muxVideoSectionWithAudio(
        tempVideoPath, audioBuf, static_cast<double>(nativeRate), outputPath);
    juce::File(juce::String(tempVideoPath)).deleteFile();
    if (!muxOk) return fail("Mux failed.");

    const double duration = cutOutSec - cutInSec;
    log.done(filename);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",  JsonApi::Boolean::New(env, true));
    result.Set("path",     JsonApi::String::New(env, outputPath));
    result.Set("duration", JsonApi::Number::New(env, duration));
    return result;
}

// video_swapRegionVideo(regionId, replacementFilePath) → { success, swappedPath, durationMismatch }
// Copies the replacement file to swapped/, probes its duration via VideoDecoder,
// then rebinds the region's VIDEO stream ONLY through a single ModifyRegionCommand
// (undoable — mirrors the trim-edit path in Timeline_ModifyRegion). The
// replacement is transcoded through the same on-demand proxy path a normal
// import uses (maybeEnqueueRegionProxy → ProxyTranscoder::transcodeRange), so
// there is no separate/duplicated transcode code. audioFilePath and
// swappedAudioPath are never read or written.
JsonApi::Value Video_SwapRegionVideo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager || !g_projectManager)
        return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("video_swapRegionVideo(regionId: number, replacementFilePath: string)");
    if (!g_projectManager->hasProjectDir())
        return fail("No project directory — save project first.");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("video.swapRegionVideo");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) return fail("Replacement file not found.");

    // Probe the replacement BEFORE copying so a non-video file is rejected
    // without touching disk state.
    VideoDecoder probe;
    if (!probe.open(srcPath) || probe.getWidth() <= 0 || probe.getHeight() <= 0) {
        probe.close();
        return fail("Replacement file has no readable video stream.");
    }
    const double replacementDuration = probe.getDuration();
    const double replacementFps      = probe.getFPS();
    const int    replacementWidth    = probe.getWidth();
    const int    replacementHeight   = probe.getHeight();
    VideoDecoder::DecodedFrame firstFrame;
    const int    replacementRotation = probe.decodeNext(firstFrame) ? firstFrame.fileRotation : 0;
    probe.close();

    // Copy into swapped/, prefixed so it never collides with a swapped-audio
    // file of the same basename (they share the project's swapped/ dir).
    const std::string destPath = g_projectManager->getSwappedDir() + "/video_"
                                 + std::to_string(regionId) + "_"
                                 + srcFile.getFileName().toStdString();
    auto destFile = juce::File(juce::String(destPath));
    if (destFile.existsAsFile()) destFile.deleteFile();
    if (!srcFile.copyFileTo(destFile)) return fail("File copy to swapped/ failed.");

    // Duration rule: never time-stretch, never resize the clip. If the
    // replacement's own duration differs from the region's timeline duration
    // by more than one frame, clamp playback to the ORIGINAL duration and
    // report the mismatch so the caller can warn the user.
    const double originalDuration = region->getDuration();
    const double fps = replacementFps > 0.0 ? replacementFps
                      : 30.0; // fallback if probe couldn't determine fps
    const double frameSeconds = 1.0 / fps;
    const bool mismatch = std::abs(replacementDuration - originalDuration) > frameSeconds;

    // Snapshot the FULL current region, mutate only the video-swap fields, and
    // commit through UndoManager as one operation — a single undo restores the
    // previous video binding (proxy fields included), nothing else changes.
    SampleRegion newState = *region;
    newState.swappedVideoPath             = destPath;
    newState.hasSwappedVideo              = true;
    newState.swappedVideoDurationSec      = replacementDuration;
    newState.swappedVideoDurationMismatch = mismatch;
    newState.swappedVideoWidth            = replacementWidth;
    newState.swappedVideoHeight           = replacementHeight;
    newState.swappedVideoRotation         = replacementRotation;

    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(regionId, newState, *g_timeline),
        *g_timeline);

    // The old proxy (if any) was transcoded from the OLD video source — drop it
    // and schedule a fresh one from the swapped file via the normal on-demand
    // proxy pipeline (maybeEnqueueRegionProxy reads region->swappedVideoPath
    // when hasSwappedVideo is set).
    invalidateRegionProxy(regionId);
    reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);

    // The regenerated proxy reuses the SAME on-disk path (<proxiesDir>/<regionId>.v2.mxf,
    // keyed by regionId, not content), so the live-preview GPU frame cache
    // (keyed on path+frameIndex) could otherwise keep serving decoded frames
    // from the video we just replaced. A full clear is cheap (frames are
    // re-decoded lazily on next preview tick) and guarantees no stale frames.
    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache) g_previewRenderCache->clear();
    }

    log.done(destFile.getFileName().toStdString());

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success",          JsonApi::Boolean::New(env, true));
    result.Set("swappedPath",      JsonApi::String::New(env, destPath));
    result.Set("durationMismatch", JsonApi::Boolean::New(env, mismatch));
    result.Set("replacementDurationSec", JsonApi::Number::New(env, replacementDuration));
    result.Set("originalDurationSec",    JsonApi::Number::New(env, originalDuration));
    return result;
}

// video_revertRegionVideo(regionId) → { success }
// Clears the video swap and returns the region to streaming its original
// source video, through the same single-command UndoManager path as swap.
JsonApi::Value Video_RevertRegionVideo(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager)
        return fail("Engine not initialised.");
    if (info.Length() < 1 || !info[0].IsNumber())
        return fail("video_revertRegionVideo(regionId: number)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("video.revertRegionVideo");

    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) return fail("Region not found.");

    SampleRegion newState = *region;
    newState.swappedVideoPath             = "";
    newState.hasSwappedVideo              = false;
    newState.swappedVideoDurationSec      = 0.0;
    newState.swappedVideoDurationMismatch = false;

    g_undoManager->execute(
        std::make_unique<ModifyRegionCommand>(regionId, newState, *g_timeline),
        *g_timeline);

    invalidateRegionProxy(regionId);
    reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);

    {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        if (g_previewRenderCache) g_previewRenderCache->clear();
    }

    log.done(region->name);

    JsonApi::Object result = JsonApi::Object::New(env);
    result.Set("success", JsonApi::Boolean::New(env, true));
    return result;
}

void forgetRelinkedSource(int sourceId, const std::string& oldPath) {
    std::vector<std::pair<int, bool>> regions;   // id, had a proxy
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        if (!g_timeline) return;
        g_posterEnqueued.erase(sourceId);
        g_sourcePreviewEnqueued.erase(sourceId);
        g_genFailCount.erase(sourceId);
        g_genDisabled.erase(sourceId);
        for (auto it = g_thumbnailEnqueued.begin(); it != g_thumbnailEnqueued.end(); )
            it = (*it >> 32) == sourceId ? g_thumbnailEnqueued.erase(it) : std::next(it);
        for (const SampleRegion* r : g_timeline->getAllRegions()) {
            // A swapped region draws its replacement file, not this source.
            if (r->sourceId != sourceId || r->hasSwappedVideo) continue;
            regions.emplace_back(r->id, r->proxyReady && !r->proxyPath.empty());
            g_proxyEnqueuedRegions.erase(r->id);
        }
        if (frameCache) frameCache->clear();   // keyed by source id
    }
    // A region proxy keeps one name per region, so the old file has to go. A job
    // still running on the old file is dropped when it finishes (drain*Results).
    for (const auto& [regionId, hadProxy] : regions) {
        invalidateRegionProxy(regionId);
        if (hadProxy) reenqueueRegionProxy(regionId, /*forceRetranscode=*/true);
    }
    std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
    if (g_previewRenderCache)   g_previewRenderCache->clear();
    if (g_previewRenderDecoder) g_previewRenderDecoder->closeSource(oldPath);
}
