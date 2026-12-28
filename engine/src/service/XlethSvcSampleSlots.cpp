// XlethSvcSampleSlots.cpp — Sample slot (layer) RPC handlers and the helpers only they use.

#include "commands/TimelineCommands.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcSampleSlots.h"

using namespace xleth::svc;

// ─── Sample slots (layers) ───────────────────────────────────────────────────
// Slot 0 always plays the region's own audio, so it has no dedicated loader —
// changing it is what audio_swapRegionAudio already does, and that path is
// untouched by these handlers. Slots 1..7 own an independent file copied into
// the project's slots/ directory.
//
// Every one of these mutates the Timeline through UndoManager
// (SetSamplerSettingsCommand carries the whole slot vector), so add / remove /
// retarget are all undoable in one step.

// Copy `srcPath` into the project's slots/ dir, decode it into SampleBank, and
// register it for {regionId, slotIndex}. Returns the destination path, or an
// empty string on failure (with `err` set).
static std::string installSlotAudio(int regionId, int slotIndex,
                                    const std::string& srcPath,
                                    std::string& err)
{
    if (!g_projectManager || !g_projectManager->hasProjectDir()) {
        err = "No project directory — save project first.";
        return {};
    }
    if (!sampleBank || !audioEngine || !g_timeline) {
        err = "Engine not initialised.";
        return {};
    }

    auto srcFile = juce::File(juce::String(srcPath));
    if (!srcFile.existsAsFile()) { err = "Audio file not found."; return {}; }

    // Namespace the copy by region+slot so two slots that load the same file
    // (or the same slot reloaded) never collide in slots/.
    const std::string destName = "r" + std::to_string(regionId)
                               + "_s" + std::to_string(slotIndex) + "_"
                               + srcFile.getFileName().toStdString();
    const std::string destPath = g_projectManager->getSlotsDir() + "/" + destName;

    auto destFile = juce::File(juce::String(destPath));
    destFile.getParentDirectory().createDirectory();
    if (destFile.existsAsFile()) destFile.deleteFile();
    if (!srcFile.copyFileTo(destFile)) { err = "File copy to slots/ failed."; return {}; }

    // Probe first: passing a huge endTime makes SampleBank reserve a buffer for
    // that duration, which blows the allocator.
    const auto probed = probeAudioInfo(destPath);
    const double endT = probed.duration > 0.0 ? probed.duration : 3600.0;
    const double engineRate = audioEngine->getSampleRate();

    const int sampleId = sampleBank->loadSampleFromSource(destPath, 0.0, endT, engineRate);
    if (sampleId < 0) { err = "Failed to decode slot audio."; return {}; }
    triggerMipmapGeneration(sampleId, destPath, /*saveXlpeak=*/true);

    audioEngine->getMixEngine().mapRegionSlotToSample(regionId, slotIndex, sampleId);
    return destPath;
}

// timeline_addSampleSlot(regionId, filePath) → { success, slotIndex?, error? }
// Appends a new layer carrying its own audio. Fails when the region already
// holds MAX_SAMPLE_SLOTS layers.
JsonApi::Value Timeline_AddSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsString())
        return fail("timeline_addSampleSlot(regionId: number, filePath: string)");

    const int regionId = info[0].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[1].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.addSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (r->slotCount() >= MAX_SAMPLE_SLOTS) return fail("All 8 slots are in use.");

    const int newIndex = r->slotCount();

    std::string err;
    const std::string destPath = installSlotAudio(regionId, newIndex, srcPath, err);
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    SampleSlot slot;
    slot.audioFilePath = destPath;
    slot.name = juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString();
    // A fresh layer starts neutral: same root note as slot 0 so it plays in
    // unison until the user tunes it.
    slot.rootNote = r->slot(0).rootNote;
    s.slots.push_back(std::move(slot));

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(newIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",   JsonApi::Boolean::New(env, true));
    out.Set("slotIndex", JsonApi::Number::New(env, newIndex));
    return out;
}

// timeline_removeSampleSlot(regionId, slotIndex) → { success, error? }
// Slot 0 cannot be removed — it IS the region's own sample.
JsonApi::Value Timeline_RemoveSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber())
        return fail("timeline_removeSampleSlot(regionId: number, slotIndex: number)");

    const int regionId  = info[0].As<JsonApi::Number>().Int32Value();
    const int slotIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.removeSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (slotIndex <= 0) return fail("Slot 1 holds the region's own sample and cannot be removed.");
    if (slotIndex >= r->slotCount()) return fail("Slot index out of range.");

    SamplerSettings s = samplerSettingsFromRegion(*r);
    s.slots.erase(s.slots.begin() + slotIndex);
    if (s.slots.empty()) s.slots.emplace_back();

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);

    // Removing a slot shifts every higher slot down by one, so the whole
    // {regionId, slot} → SampleBank table for this region is rebuilt from the
    // post-command slot list rather than patched.
    auto& mix = audioEngine->getMixEngine();
    mix.unmapAllRegionSlots(regionId);
    if (const SampleRegion* updated = g_timeline->getRegion(regionId)) {
        for (int i = 1; i < updated->slotCount(); ++i) {
            const std::string& path = updated->slot(i).audioFilePath;
            if (path.empty()) continue;
            std::string err;
            installSlotAudio(regionId, i, path, err);
        }
    }
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(slotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// timeline_setSlotAudio(regionId, slotIndex, filePath) → { success, error? }
// Retargets one layer's audio, leaving that slot's tuning/level/trim/loop —
// and every other slot — untouched. Slot 0 is rejected: swapping the region's
// own audio is audio_swapRegionAudio's job.
JsonApi::Value Timeline_SetSlotAudio(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsString())
        return fail("timeline_setSlotAudio(regionId: number, slotIndex: number, filePath: string)");

    const int regionId  = info[0].As<JsonApi::Number>().Int32Value();
    const int slotIndex = info[1].As<JsonApi::Number>().Int32Value();
    const std::string srcPath = info[2].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.setSlotAudio");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (slotIndex <= 0) return fail("Use audio_swapRegionAudio to change slot 1's audio.");
    if (slotIndex >= r->slotCount()) return fail("Slot index out of range.");

    std::string err;
    const std::string destPath = installSlotAudio(regionId, slotIndex, srcPath, err);
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    // Audio only — the slot keeps every setting it already had.
    s.slots[static_cast<size_t>(slotIndex)].audioFilePath = destPath;
    s.slots[static_cast<size_t>(slotIndex)].name =
        juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString();

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(slotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success", JsonApi::Boolean::New(env, true));
    return out;
}

// Render slot 0's own audio to a standalone WAV in the project's slots/ dir.
// Slot 0 has no file of its own when the region is unswapped — its PCM is
// decoded on the fly from the source at [startTime, endTime] — so duplicating
// it needs a real file to feed installSlotAudio the same way slots 1..7
// already have one. Caller deletes the returned staging file once
// installSlotAudio has copied it into its final namespaced destination.
static std::string renderRegionAudioToTempFile(int regionId, std::string& err)
{
    if (!g_timeline || !sampleBank || !g_projectManager) { err = "Engine not initialised."; return {}; }
    const SampleRegion* region = g_timeline->getRegion(regionId);
    if (!region) { err = "Region not found."; return {}; }
    const SourceMedia* source = g_timeline->getSource(region->sourceId);
    if (!source) { err = "Source not found for region."; return {}; }

    const int nativeRate = probeAudioInfo(source->filePath).sampleRate;
    const int sampleId = sampleBank->loadSampleFromSource(
        source->filePath, region->startTime, region->endTime,
        static_cast<double>(nativeRate));
    if (sampleId < 0) { err = "Audio decode failed."; return {}; }

    const juce::AudioBuffer<float>* buf = sampleBank->getSample(sampleId);
    if (!buf || buf->getNumSamples() == 0) { err = "Empty audio buffer."; return {}; }

    const std::string tempPath = g_projectManager->getSlotsDir() + "/_dup_stage_"
                                + std::to_string(regionId) + ".wav";
    auto outFile = juce::File(juce::String(tempPath));
    outFile.getParentDirectory().createDirectory();
    if (outFile.existsAsFile()) outFile.deleteFile();
    auto outStream = outFile.createOutputStream();
    if (!outStream || !outStream->openedOk()) { err = "Cannot create staging file."; return {}; }

    juce::WavAudioFormat wavFmt;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFmt.createWriterFor(
            outStream.release(), static_cast<double>(nativeRate),
            static_cast<unsigned int>(buf->getNumChannels()), 16, {}, 0));
    if (!writer) { err = "WAV writer creation failed."; return {}; }
    writer->writeFromAudioSampleBuffer(*buf, 0, buf->getNumSamples());
    writer.reset();  // flush + close before the caller reads it back

    return tempPath;
}

// timeline_duplicateSampleSlot(regionId, sourceSlotIndex) → { success, slotIndex?, error? }
// Appends a new layer that is a full copy of an existing one: a fresh copy of
// its audio file AND every tuning/level/trim/loop/MANGLE/PREP/destructive-flag
// setting the source slot carries — everything but the mute/solo flags, so the
// new layer starts audible even if the one it was copied from was soloed.
// Slot 0's audio has no standalone file of its own (its PCM comes from the
// region, decoded on the fly), so duplicating it renders that audio to a WAV
// first — the swapped file directly if the region has one, otherwise a fresh
// decode of the region's own [startTime, endTime] range from source.
JsonApi::Value Timeline_DuplicateSampleSlot(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    auto fail = [&](const char* msg) -> JsonApi::Value {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("success", JsonApi::Boolean::New(env, false));
        o.Set("error",   JsonApi::String::New(env, msg));
        return o;
    };

    if (!isInitialised() || !g_timeline || !g_undoManager) return fail("Engine not initialised.");
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber())
        return fail("timeline_duplicateSampleSlot(regionId: number, sourceSlotIndex: number)");

    const int regionId        = info[0].As<JsonApi::Number>().Int32Value();
    const int sourceSlotIndex = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.duplicateSampleSlot");

    const SampleRegion* r = g_timeline->getRegion(regionId);
    if (!r) return fail("Region not found.");
    if (sourceSlotIndex < 0 || sourceSlotIndex >= r->slotCount())
        return fail("Source slot index out of range.");
    if (r->slotCount() >= MAX_SAMPLE_SLOTS) return fail("All 8 slots are in use.");

    const int newIndex = r->slotCount();

    std::string err;
    bool stagedTempFile = false;
    std::string srcPath;
    if (sourceSlotIndex == 0) {
        if (r->hasSwappedAudio && !r->swappedAudioPath.empty()) {
            srcPath = r->swappedAudioPath;
        } else {
            srcPath = renderRegionAudioToTempFile(regionId, err);
            if (srcPath.empty()) return fail(err.c_str());
            stagedTempFile = true;
        }
    } else {
        srcPath = r->slot(sourceSlotIndex).audioFilePath;
        if (srcPath.empty()) return fail("Source slot has no audio file.");
    }

    const std::string destPath = installSlotAudio(regionId, newIndex, srcPath, err);
    if (stagedTempFile) juce::File(juce::String(srcPath)).deleteFile();
    if (destPath.empty()) return fail(err.c_str());

    SamplerSettings s = samplerSettingsFromRegion(*r);
    SampleSlot slot = r->slot(sourceSlotIndex);   // full copy: tuning/level/trim/loop/mangle/prep/flags
    slot.audioFilePath = destPath;
    slot.name = slot.name.empty()
        ? juce::File(juce::String(destPath)).getFileNameWithoutExtension().toStdString()
        : slot.name + " copy";
    slot.mute = false;
    slot.solo = false;
    s.slots.push_back(std::move(slot));

    g_undoManager->execute(
        std::make_unique<SetSamplerSettingsCommand>(regionId, s, *g_timeline), *g_timeline);
    refreshSamplerForRegion(regionId);

    log.done("slot " + std::to_string(newIndex) + " <- " + std::to_string(sourceSlotIndex));

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("success",   JsonApi::Boolean::New(env, true));
    out.Set("slotIndex", JsonApi::Number::New(env, newIndex));
    return out;
}
