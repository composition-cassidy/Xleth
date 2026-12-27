// XlethSvcMidi.cpp — MIDI import RPC handlers.

#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcMidi.h"

#include "commands/ImportMidiCommand.h"
#include "midi/MidiImporter.h"

using namespace xleth::svc;

// ─────────────────────────────────────────────────────────────────────────────
// MIDI Import
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value Midi_ParseSummary(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 1 || !info[0].IsString()) {
        JsonApi::TypeError::New(env, "parseMidiSummary(filePath: string)")
            .ThrowAsJavaScriptException();
        return env.Null();
    }

    std::string filePath = info[0].As<JsonApi::String>().Utf8Value();

#ifdef XLETH_DEBUG
    std::cout << "[MidiImport] parseSummary: " << filePath << std::endl << std::flush;
#endif

    try {
        std::string json = MidiImporter::parseSummary(filePath);
        return JsonApi::String::New(env, json);
    } catch (const std::exception& e) {
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return env.Null();
    }
}

JsonApi::Value Midi_ImportFull(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 2 || !info[0].IsString() || !info[1].IsString()) {
        JsonApi::TypeError::New(env, "importMidiFull(filePath: string, optionsJson: string)")
            .ThrowAsJavaScriptException();
        return env.Null();
    }

    std::string filePath    = info[0].As<JsonApi::String>().Utf8Value();
    std::string optionsJson = info[1].As<JsonApi::String>().Utf8Value();

#ifdef XLETH_DEBUG
    std::cout << "[MidiImport] importFull: " << filePath << std::endl << std::flush;
#endif

    try {
        MidiImportFullResult r = MidiImporter::importFull(filePath, optionsJson);

        size_t sizeBytes = r.notes.getSize();
        JsonApi::ArrayBuffer ab = JsonApi::ArrayBuffer::New(env, sizeBytes);
        if (sizeBytes > 0)
            std::memcpy(ab.Data(), r.notes.getData(), sizeBytes);

        JsonApi::Object out = JsonApi::Object::New(env);
        out.Set("metadata", JsonApi::String::New(env, r.metadataJson));
        out.Set("noteData", ab);
        return out;
    } catch (const std::exception& e) {
        JsonApi::Error::New(env, e.what()).ThrowAsJavaScriptException();
        return env.Null();
    }
}

// midi_getReimportTargets() -> Array<{
//   trackId, name, visualOnly, patternId, patternCount, blockCount, regionId,
//   eligible
// }>
//   The candidate list for MIDI re-import mode: every Pattern-type timeline
//   track, with the pattern it carries resolved the SAME way
//   ImportMidiCommand::executeUpdateRow resolves it, so what the dialog offers
//   and what the engine accepts cannot drift apart.
//
//   Clip tracks are omitted entirely -- they are never valid update targets.
//   A Pattern track carrying more than one distinct pattern is listed with
//   eligible=false (there is no single note set to replace); the engine rejects
//   it too, so the flag is a UI affordance, not the enforcement point.
//
//   patternId/regionId are -1 when the track has no blocks yet; such a track IS
//   eligible and gets a pattern seeded into it on commit.
JsonApi::Value Midi_GetReimportTargets(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // patternId -> block count, built once over all blocks rather than calling
    // getPatternBlocksOnTrack per track.
    std::unordered_map<int, std::vector<int>> patternIdsByTrack;
    std::unordered_map<int, int>              blockCountByTrack;
    for (const PatternBlock* block : g_timeline->getAllPatternBlocks()) {
        if (block == nullptr) continue;
        blockCountByTrack[block->trackId]++;
        auto& ids = patternIdsByTrack[block->trackId];
        if (std::find(ids.begin(), ids.end(), block->patternId) == ids.end())
            ids.push_back(block->patternId);
    }

    const auto tracks = g_timeline->getAllTracks();
    JsonApi::Array arr = JsonApi::Array::New(env);
    uint32_t outIndex = 0;
    for (const TrackInfo* track : tracks) {
        if (track == nullptr) continue;
        if (track->type != TrackInfo::Type::Pattern) continue;

        const auto idsIt = patternIdsByTrack.find(track->id);
        const size_t patternCount = (idsIt == patternIdsByTrack.end())
            ? 0u : idsIt->second.size();

        int patternId = -1;
        int regionId  = -1;
        if (patternCount == 1) {
            patternId = idsIt->second.front();
            if (const Pattern* pattern = g_timeline->getPattern(patternId))
                regionId = pattern->regionId;
        }

        const auto countIt = blockCountByTrack.find(track->id);

        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("trackId",      JsonApi::Number::New(env, track->id));
        o.Set("name",         JsonApi::String::New(env, track->name));
        o.Set("visualOnly",   JsonApi::Boolean::New(env, track->visualOnly));
        o.Set("patternId",    JsonApi::Number::New(env, patternId));
        o.Set("patternCount", JsonApi::Number::New(env, static_cast<double>(patternCount)));
        o.Set("blockCount",   JsonApi::Number::New(env,
                                  countIt == blockCountByTrack.end() ? 0 : countIt->second));
        o.Set("regionId",     JsonApi::Number::New(env, regionId));
        o.Set("eligible",     JsonApi::Boolean::New(env, patternCount <= 1));
        arr.Set(outIndex++, o);
    }
    return arr;
}

// midi_executeImport(noteData: ArrayBuffer | Buffer | Uint8Array,
//                    optionsJson: string)
//   Commits a parsed MIDI import (output from midi_importFull) into the
//   live timeline as one Pattern track per output track. Atomic + undoable
//   via ImportMidiCommand. Triggers waveform mipmap generation for each
//   newly-loaded sample slot after dispatch.
void Midi_ExecuteImport(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!isInitialised() || !g_timeline || !g_undoManager || !audioEngine || !sampleBank) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }

    if (info.Length() < 2 || !info[1].IsString()) {
        JsonApi::TypeError::New(env,
            "midi_executeImport(noteData: ArrayBuffer|Buffer|Uint8Array, optionsJson: string)")
            .ThrowAsJavaScriptException();
        return;
    }

    // Accept ArrayBuffer (renderer path) or Buffer/Uint8Array (worker IPC path).
    const uint8_t* noteBytes  = nullptr;
    size_t         noteLength = 0;
    if (info[0].IsArrayBuffer()) {
        JsonApi::ArrayBuffer ab = info[0].As<JsonApi::ArrayBuffer>();
        noteBytes  = static_cast<const uint8_t*>(ab.Data());
        noteLength = ab.ByteLength();
    } else if (info[0].IsBuffer()) {
        JsonApi::Buffer<uint8_t> b = info[0].As<JsonApi::Buffer<uint8_t>>();
        noteBytes  = b.Data();
        noteLength = b.Length();
    } else if (info[0].IsTypedArray()) {
        JsonApi::TypedArray ta = info[0].As<JsonApi::TypedArray>();
        JsonApi::ArrayBuffer ab = ta.ArrayBuffer();
        noteBytes  = static_cast<const uint8_t*>(ab.Data()) + ta.ByteOffset();
        noteLength = ta.ByteLength();
    } else {
        JsonApi::TypeError::New(env,
            "midi_executeImport: noteData must be ArrayBuffer, Buffer, or TypedArray")
            .ThrowAsJavaScriptException();
        return;
    }

    if ((noteLength % 12u) != 0u) {
        JsonApi::TypeError::New(env,
            "midi_executeImport: noteData length must be a multiple of 12")
            .ThrowAsJavaScriptException();
        return;
    }

    BridgeCallLog log("midi.executeImport");

    const std::string optionsJson = info[1].As<JsonApi::String>().Utf8Value();

    ImportMidiCommandOptions opts;

    try {
        const auto parsed = nlohmann::json::parse(optionsJson);

        opts.tempoOverride = parsed.value("tempoOverride", false);
        opts.sourceBPM     = parsed.value("sourceBPM",    0.0);
        opts.projectTPQ    = parsed.value("projectTPQ",   960);
        opts.sourcePath    = parsed.value("sourcePath",   std::string{});

        // Placement (Create rows only; the renderer resolves "at playhead"
        // itself and hands us a plain tick -- this command never reads
        // transport state).
        const int64_t positionTicks = parsed.value("positionTicks", static_cast<int64_t>(0));
        opts.importPosition     = TickTime{ std::max<int64_t>(0, positionTicks) };
        opts.tileToFillProject  = parsed.value("tileToFillProject", false);

        const auto& outputTracksJson = parsed.at("outputTracks");
        if (!outputTracksJson.is_array()) {
            JsonApi::TypeError::New(env, "midi_executeImport: outputTracks must be an array")
                .ThrowAsJavaScriptException();
            return;
        }

        opts.outputTracks.reserve(outputTracksJson.size());
        for (const auto& entry : outputTracksJson) {
            ImportMidiCommandOptions::OutputTrackSpec spec;
            spec.outputTrackIndex = entry.value("outputTrackIndex", 0);
            spec.name             = entry.value("name",            std::string{});
            spec.visualOnly       = entry.value("visualOnly",      false);
            spec.regionId         = entry.value("regionId",        -1);

            // Re-import: "update" rewrites the notes of the pattern already on
            // targetTrackId instead of creating a new track. Anything other
            // than the literal "update" is Create, so an older renderer (or a
            // payload without the field) keeps the original behaviour.
            const std::string mode = entry.value("mode", std::string{"create"});
            spec.mode = (mode == "update")
                ? ImportMidiCommandOptions::Mode::Update
                : ImportMidiCommandOptions::Mode::Create;
            spec.targetTrackId = entry.value("targetTrackId", -1);

            if (spec.mode == ImportMidiCommandOptions::Mode::Update
                && spec.targetTrackId < 0) {
                JsonApi::TypeError::New(env,
                    "midi_executeImport: outputTracks[].mode=\"update\" requires targetTrackId")
                    .ThrowAsJavaScriptException();
                return;
            }

            opts.outputTracks.push_back(std::move(spec));
        }
    } catch (const std::exception& e) {
        JsonApi::TypeError::New(env,
            std::string{"midi_executeImport: invalid options JSON: "} + e.what())
            .ThrowAsJavaScriptException();
        return;
    }

    // Unpack 12-byte PackedNote records, group by outputTrackIndex.
    // Build a lookup outputTrackIndex → spec slot.
    std::unordered_map<int, size_t> indexToSpecSlot;
    indexToSpecSlot.reserve(opts.outputTracks.size());
    for (size_t i = 0; i < opts.outputTracks.size(); ++i) {
        indexToSpecSlot[opts.outputTracks[i].outputTrackIndex] = i;
    }

    auto readU32LE = [](const uint8_t* p) -> uint32_t {
        return  static_cast<uint32_t>(p[0])
             | (static_cast<uint32_t>(p[1]) << 8)
             | (static_cast<uint32_t>(p[2]) << 16)
             | (static_cast<uint32_t>(p[3]) << 24);
    };

    const size_t noteCount = noteLength / 12u;
    for (size_t i = 0; i < noteCount; ++i) {
        const uint8_t* rec = noteBytes + i * 12u;
        const uint32_t tick     = readU32LE(rec + 0);
        const uint32_t duration = readU32LE(rec + 4);
        const uint8_t  noteNum  = rec[8];
        const uint8_t  velocity = rec[9];
        const uint8_t  trackIdx = rec[10];
        // rec[11] = flags (drum-channel marker) — unused at commit time.

        const auto it = indexToSpecSlot.find(static_cast<int>(trackIdx));
        if (it == indexToSpecSlot.end()) continue;

        PatternNote pn;
        pn.position = TickTime{ static_cast<int64_t>(tick) };
        pn.duration = TickTime{ static_cast<int64_t>(duration) };
        pn.pitch    = static_cast<int>(noteNum);
        pn.velocity = static_cast<float>(velocity) / 127.0f;
        opts.outputTracks[it->second].notes.push_back(pn);
    }

#ifdef XLETH_DEBUG
    std::fprintf(stderr,
                 "[MidiImport] Midi_ExecuteImport notes=%zu outputTracks=%zu tempoOverride=%d\n",
                 noteCount, opts.outputTracks.size(), opts.tempoOverride ? 1 : 0);
    std::fflush(stderr);
#endif

    const double engineRate = audioEngine->getSampleRate();
    auto& mixEngine = audioEngine->getMixEngine();

    // Read before the move: an update row may change a pattern's region
    // binding, which invalidates the Sampler that pattern plays through.
    const bool hasUpdateRows = std::any_of(
        opts.outputTracks.begin(), opts.outputTracks.end(),
        [](const ImportMidiCommandOptions::OutputTrackSpec& spec) {
            return spec.mode == ImportMidiCommandOptions::Mode::Update;
        });

    // Hold a non-owning pointer so we can read created-slot info after dispatch.
    auto cmd = std::make_unique<ImportMidiCommand>(
        std::move(opts), mixEngine, *sampleBank, engineRate);
    ImportMidiCommand* cmdPtr = cmd.get();

    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(std::move(cmd), *g_timeline);
    }
    syncMixerTrackSlots(false);

    // Create rows only ever add patterns, whose Samplers are built lazily.
    // Update rows rewrite an EXISTING pattern (and possibly its binding), so
    // the already-built Sampler has to be rebuilt -- the same thing undo/redo
    // do for exactly the same reason.
    if (hasUpdateRows) rebuildAllSamplers();

    // Post-pass: trigger waveform mipmap generation for each newly-loaded
    // sample slot. cmdPtr is still valid — UndoManager owns the command on
    // its undo stack and we just pushed it (no possibility of pop).
    for (const auto& slot : cmdPtr->getCreatedSampleSlots()) {
        triggerMipmapGeneration(slot.sampleBankId, slot.filePath, /*saveXlpeak*/false);
    }

    log.done(std::to_string(cmdPtr->getCreatedSampleSlots().size()) + " slots");
}
