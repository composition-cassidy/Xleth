// test_clip_pan.cpp: the pan of one timeline clip, through every clip path of
// MixEngine::processBlock (raw, rate-corrected, cached, Pitch Shifter wet and
// mixed, Vibrato, Scratch), plus the model side (JSON, split, undo).
//
// That an unpanned clip still renders the pre-pan bytes is held by the golden
// hashes in test_clip_fx_transform [2].

#include "clip_fx_test_scenarios.h"

#include "audio/ClipPan.h"
#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Clip.h"
#include "model/ClipSplit.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>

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

using namespace clipfx_test;

static const ReadyFn kReady = [](MixEngine& e, int id) { return e.isClipCacheReady(id); };

static void enableVibrato(Clip& c)
{
    c.modulation.enabled            = true;
    c.modulation.vibrato.enabled    = true;
    c.modulation.vibrato.depthCents = 40.0f;
}

static void enableScratch(Clip& c)
{
    c.modulation.enabled         = true;
    c.modulation.scratch.enabled = true;
    c.modulation.scratch.curve   = { { 0.0f, 1.0f, 0.0f }, { 0.2f, -1.0f, 0.0f }, { 0.4f, 1.0f, 0.0f } };
}

struct Path
{
    const char* name;
    Scenario    scenario;
    void      (*modulate)(Clip&) = nullptr;
};

static std::vector<Path> everyPath()
{
    Scenario raw;    raw.velocity = 0.8f; raw.fadeInPct = 10.0f; raw.fadeOutPct = 20.0f;
    Scenario rate;   rate.bakeRate = 48000.0;
    Scenario cached; cached.pitchSemis = 5; cached.method = StretchMethod::Rubber; cached.warm = true;
    Scenario wet;    wet.shifter = true; wet.fxSemis = 7; wet.warm = true; wet.mix = 1.0f;
    Scenario mixed = wet; mixed.mix = 0.5f;
    Scenario stretched; stretched.stretch = 1.5; stretched.method = StretchMethod::Rubber; stretched.warm = true;
    return {
        { "raw", raw }, { "rate-corrected", rate }, { "cached", cached },
        { "Pitch Shifter wet", wet }, { "Pitch Shifter mixed", mixed },
        { "Vibrato", raw, enableVibrato }, { "Vibrato on a stretched clip", stretched, enableVibrato },
        { "Scratch", raw, enableScratch },
    };
}

static void editClip(Rig& rig, const std::function<void(Clip&)>& edit)
{
    edit(*rig.timeline->getClipMutable(rig.clipId));
    rig.engine->refreshTimelineSnapshotForClip(rig.clipId);
}

static void testLawOnEveryPath()
{
    for (const auto& path : everyPath())
    {
        std::cout << "[law] " << path.name << "\n";
        const auto renderAt = [&](float pan) {
            auto rig = buildRig(path.scenario, kReady);
            editClip(rig, [&](Clip& c) { if (path.modulate) path.modulate(c); c.pan = pan; });
            return renderRig(rig, path.scenario);
        };
        const auto centre = renderAt(0.0f);
        const int  n      = centre.getNumSamples();
        CHECK(centre.getMagnitude(0, 0, n) > 0.1f && centre.getMagnitude(1, 0, n) > 0.1f,
              path.name << ": the centred clip is audible on both sides");

        const auto left = renderAt(-1.0f);
        CHECK(left.getMagnitude(1, 0, n) == 0.0f, path.name << ": full left leaves the right channel silent");
        CHECK(renderAt(1.0f).getMagnitude(0, 0, n) < 1e-6f, path.name << ": full right leaves the left channel silent");

        for (const float pan : { -1.0f, -0.5f, 0.25f })
        {
            const auto   out = renderAt(pan);
            const double gl  = std::sqrt(2.0) * std::cos((pan + 1.0) * juce::MathConstants<double>::pi / 4.0);
            const double gr  = std::sqrt(2.0) * std::sin((pan + 1.0) * juce::MathConstants<double>::pi / 4.0);
            double worst = 0.0;
            for (int i = 0; i < n; ++i)
            {
                worst = std::max(worst, std::abs(out.getSample(0, i) - gl * centre.getSample(0, i)));
                worst = std::max(worst, std::abs(out.getSample(1, i) - gr * centre.getSample(1, i)));
            }
            CHECK(worst < 2e-6, path.name << ": pan " << pan << " follows the slot pan law (off by " << worst << ")");
        }
    }
}

// Renders the scenario and calls `edit(blockIndex)` before each block.
static juce::AudioBuffer<float> renderWithEdits(Rig& rig, const Scenario& s, int blockSize,
                                                const std::function<void(int)>& edit)
{
    Transport transport;
    transport.setSampleRate(s.exportRate); transport.setBPM(s.bpm);
    transport.seekToSample(0); transport.play();
    const int blocks = static_cast<int>(s.exportRate * 0.6) / blockSize;
    juce::AudioBuffer<float> out(2, blocks * blockSize), block(2, blockSize);
    for (int b = 0; b < blocks; ++b)
    {
        edit(b);
        block.clear();
        rig.engine->processBlock(block, blockSize, transport);
        for (int ch = 0; ch < 2; ++ch) out.copyFrom(ch, b * blockSize, block, ch, 0, blockSize);
        transport.advance(blockSize);
    }
    return out;
}

static float biggestStep(const juce::AudioBuffer<float>& b, int from)
{
    float step = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = from + 1; i < b.getNumSamples(); ++i)
            step = std::max(step, std::abs(b.getSample(ch, i) - b.getSample(ch, i - 1)));
    return step;
}

static void testChangeWhilePlaying()
{
    juce::AudioBuffer<float> steady(2, 66150);   // a constant: any jump in it is the pan's
    for (int ch = 0; ch < 2; ++ch) juce::FloatVectorOperations::fill(steady.getWritePointer(ch), 0.5f, 66150);
    Scenario s; s.customSource = &steady; s.clipStartBeats = 0.0; s.clipBeats = 2.0;

    for (const bool modulated : { false, true })
        for (const int blockSize : { 64, 512 })
        {
            std::cout << "[live] " << (modulated ? "modulated reader" : "plain loop") << ", blocks of " << blockSize << "\n";
            const auto run = [&](bool pan) {
                auto rig = buildRig(s, kReady, blockSize);
                editClip(rig, [&](Clip& c) { if (modulated) { enableVibrato(c); c.modulation.vibrato.depthCents = 0.0f; } });
                const int blocks = static_cast<int>(s.exportRate * 0.6) / blockSize;
                return renderWithEdits(rig, s, blockSize, [&](int b) {
                    if (!pan) return;
                    if (b == blocks / 3)     editClip(rig, [](Clip& c) { c.pan = -1.0f; });
                    if (b == 2 * blocks / 3) editClip(rig, [](Clip& c) { c.pan = 0.0f; });
                });
            };
            const auto plain = run(false), panned = run(true);
            const int  n = plain.getNumSamples(), blocks = n / blockSize;

            const int justBeforeReturn = 2 * blocks / 3 * blockSize - 1;
            CHECK(panned.getSample(1, justBeforeReturn) == 0.0f, "it arrives at full left");
            CHECK(biggestStep(panned, 4410) < 0.005f, "jumping centre -> left -> centre does not click (biggest step "
                  << biggestStep(panned, 4410) << ")");

            const int tail = 4096;   // well after the glide back to the centre
            bool same = true;
            for (int ch = 0; ch < 2; ++ch)
                same = same && std::memcmp(plain.getReadPointer(ch, n - tail), panned.getReadPointer(ch, n - tail),
                                           sizeof(float) * tail) == 0;
            CHECK(same, "back at the centre it is bit-identical to a clip that never moved");
        }
}

static void testCacheIsKept()
{
    std::cout << "[cache] changing pan re-renders nothing\n";
    Scenario s; s.pitchSemis = 5; s.method = StretchMethod::Rubber; s.warm = true;
    auto rig = buildRig(s, kReady);
    auto& cache = rig.engine->getClipRenderCache();
    const auto buffer  = rig.engine->getClipProcessedBuffer(rig.clipId);
    const auto renders = cache.submittedRenderCount();
    const auto misses  = rig.engine->getClipCacheMissCount();
    CHECK(buffer != nullptr, "the clip has a processed render");

    editClip(rig, [](Clip& c) { c.pan = -0.5f; });
    renderRig(rig, s);
    CHECK(rig.engine->getClipProcessedBuffer(rig.clipId) == buffer, "the same render is still in use");
    CHECK(cache.submittedRenderCount() == renders, "no render was submitted");
    CHECK(rig.engine->getClipCacheMissCount() == misses, "playback never missed the cache");
}

static void testModel()
{
    std::cout << "[model] JSON, split, undo\n";
    Clip c;
    c.position = TickTime{ 0 }; c.duration = TickTime{ 1920 };
    CHECK(!nlohmann::json(c).contains("pan"), "a centred clip writes no pan");
    CHECK(nlohmann::json(c).get<Clip>().pan == 0.0f, "a clip without the key loads centred");

    c.pan = -0.35f;
    nlohmann::json j = c;
    CHECK(nlohmann::json::parse(j.dump()).get<Clip>().pan == -0.35f, "pan survives a save and a load");
    j["pan"] = 7;
    CHECK(j.get<Clip>().pan == 1.0f, "an out-of-range pan is clamped");
    j["pan"] = 1e300;
    CHECK(j.get<Clip>().pan == 0.0f, "a pan too big for a float loads centred");
    CHECK(clampClipPan(std::numeric_limits<float>::quiet_NaN()) == 0.0f
          && clampClipPan(-std::numeric_limits<float>::infinity()) == 0.0f, "a non-finite pan is the centre");

    const auto pieces = xleth::clipedit::splitClipAt(c, 960);
    CHECK(pieces.left.pan == -0.35f && pieces.right.pan == -0.35f, "both halves of a split keep it");

    Timeline tl(120.0, 48000.0);
    c.trackId  = tl.addTrack(TrackInfo{});
    c.regionId = tl.addRegion(SampleRegion{});
    c.pan      = 0.0f;
    const int id = tl.addClip(c);
    UndoManager undo(10);
    SetClipParamsCommand::Params p;
    p.pan = -3.0f;
    undo.execute(std::make_unique<SetClipParamsCommand>(id, p, tl), tl);
    CHECK(tl.getClip(id)->pan == -1.0f, "the command clamps");
    undo.execute(std::make_unique<SetClipParamsCommand>(id, p, tl), tl);
    CHECK(undo.getUndoCount() == 1, "setting the pan it already has is not an edit");
    undo.undo(tl);
    CHECK(tl.getClip(id)->pan == 0.0f, "undo restores it");
    undo.redo(tl);
    CHECK(tl.getClip(id)->pan == -1.0f, "redo applies it again");
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    std::cout << std::unitbuf << "=== test_clip_pan ===\n";

    testModel();
    testLawOnEveryPath();
    testChangeWhilePlaying();
    testCacheIsKept();

    std::cout << "\n" << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed != 0) return 1;
    std::cout << "ALL TESTS PASSED\n";
    return 0;
}
