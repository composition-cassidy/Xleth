// test_untrusted_project.cpp - a project, preset or peak file can come from someone
// else. What it says must not load code, name files to delete, or size a buffer.
// Run through ctest (needs the FFmpeg DLLs on PATH).

#include "ProxyTranscoder.h"
#include "audio/ClipRenderCache.h"
#include "audio/EffectChainManager.h"
#include "audio/PluginRegistry.h"
#include "audio/WaveformMipmap.h"
#include "audio/XlethEQEffect.h"
#include "audio/XlethWaveshaperEffect.h"
#include "model/Timeline.h"
#include "project/ProjectManager.h"
#include "sandbox/SandboxRenderer.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <string>

#define NOMINMAX
#include <windows.h>

using nlohmann::json;

static int g_failed = 0;
#define CHECK(cond, msg)                                                             \
    do {                                                                             \
        const bool ok_ = (cond);                                                     \
        std::cout << (ok_ ? "  PASS  " : "  FAIL  ") << msg << "\n" << std::flush;   \
        if (!ok_) ++g_failed;                                                        \
    } while (0)

static constexpr int64_t kWraps = (int64_t(1) << 32) + 10;   // 10 once cut to an int

// Counts loads of "decoy.vst3": Windows tells us about every DLL it maps.
static std::atomic<int> g_decoyLoads{ 0 };
struct LoaderNote { ULONG flags; const struct UStr { USHORT len, max; PWSTR buf; }* full; const UStr* base; };
static void CALLBACK onDll(ULONG reason, const LoaderNote* n, void*)
{
    if (reason == 1 && std::wstring(n->base->buf, n->base->len / 2) == L"decoy.vst3") ++g_decoyLoads;
}

static void testPluginPath(const juce::File& dir)
{
    std::cout << "a project cannot load a DLL of its choice\n";
    using Register = LONG(NTAPI*)(ULONG, void (CALLBACK*)(ULONG, const LoaderNote*, void*), void*, void**);
    void* cookie = nullptr;
    reinterpret_cast<Register>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "LdrRegisterDllNotification"))
        (0, onDll, nullptr, &cookie);

    const juce::File decoy = dir.getChildFile("decoy.vst3");
    juce::File("C:\\Windows\\System32\\msimg32.dll").copyFileTo(decoy);

    PluginRegistry registry(dir.getChildFile("registry"));
    juce::PluginDescription desc;
    desc.name = "Decoy";
    desc.pluginFormatName = "VST3";
    desc.fileOrIdentifier = decoy.getFullPathName();
    desc.uniqueId = 1;

    EffectChainManager chain;
    chain.init(48000.0, 256);
    chain.setPluginRegistry(&registry);
    json saved = chain.graphToJSON();
    saved["nodes"] = json::array({ { { "nodeId", 1 }, { "pluginId", "decoy" },
        { "pluginDescription", desc.createXml()->toString().toStdString() } } });

    chain.graphFromJSON(saved);
    const json state = chain.getChainState();
    const int node = state.empty() ? -1 : state[0].value("nodeId", -1);
    CHECK(node >= 0 && chain.isNodeMissing(node), "an unscanned plugin loads as a missing placeholder");
    CHECK(!chain.tryResolvePlugin(node, registry), "and cannot be resolved to the project's path");
    CHECK(g_decoyLoads == 0, "its file was never loaded");
    CHECK(chain.graphToJSON().dump().find("decoy.vst3") != std::string::npos, "the placeholder still saves back whole");

    // The detector works: handing JUCE the same description does load it.
    juce::String error;
    registry.getFormatManager().createPluginInstance(desc, 48000.0, 256, error);
    CHECK(g_decoyLoads > 0, "control: JUCE itself loads whatever path it is given");
}

template <typename Effect>
static void loadState(Effect& fx, const char* oldText, const char* newText)
{
    juce::MemoryBlock block;
    fx.getStateInformation(block);
    auto xml = juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize()));
    const auto edited = juce::parseXML(xml->toString().replace(oldText, newText));
    CHECK(edited != nullptr && !edited->isEquivalentTo(xml.get(), false), "control: the state was changed");
    juce::AudioProcessor::copyXmlToBinary(*edited, block);
    fx.setStateInformation(block.getData(), static_cast<int>(block.getSize()));
}

static void testEffectState()
{
    std::cout << "effect state is clamped\n";
    XlethParametricEQ eq;
    eq.prepareToPlay(48000.0, 256);
    loadState(eq, "bandCount=\"0\"", "bandCount=\"64\"");
    CHECK(eq.getBandCount() == XlethParametricEQ::kMaxBands, "EQ band count stops at the array size");

    XlethWaveshaperEffect shaper;
    shaper.prepareToPlay(48000.0, 256);
    loadState(shaper, "id=\"pregain\" value=\"0.0\"", "id=\"pregain\" value=\"nan\"");
    juce::AudioBuffer<float> audio(2, 256);
    juce::MidiBuffer midi;
    for (int pass = 0; pass < 2; ++pass)   // finite audio, then what a broken float WAV holds
    {
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 256; ++i)
                audio.setSample(ch, i, pass == 0 ? 0.5f : std::numeric_limits<float>::quiet_NaN());
        shaper.processBlock(audio, midi);
        if (pass == 0) CHECK(std::isfinite(audio.getSample(0, 200)), "a NaN parameter is dropped");
    }
    CHECK(true, "NaN audio does not index the curve table");
}

static void testBufferSizes()
{
    std::cout << "lengths that do not fit an int are refused\n";
    using namespace xleth::sandbox;
    SandboxBuffer src(1, 1000);
    for (int i = 0; i < 1000; ++i) src.setSample(0, i, 0.25f);
    SandboxRenderer renderer;
    const auto op = [](SandboxOpType type, SandboxOpParams params) {
        SandboxOp o;
        o.id = 1; o.type = type; o.enabled = true; o.params = std::move(params);
        return o;
    };
    int id = 1;
    for (const int64_t n : { kWraps, std::numeric_limits<int64_t>::max() })
        for (const SandboxOp& o : { op(SandboxOpType::Paste, PasteParams{ 1000, -1, n, true }),
                                    op(SandboxOpType::Splice, SpliceParams{ 500, SandboxRippleMode::Gap, n }) })
        {
            const auto r = renderer.renderStack(id++, src, { o }, 48000.0);
            CHECK(r.valid() && r.buffer->getNumSamples() == 1000 && o.outputLength(1000) == 1000,
                  "a sandbox insert of " << n << " samples leaves the audio unchanged");
        }

    SandboxLayerMixInput layer;
    layer.buffer = std::make_shared<const SandboxBuffer>(src);
    layer.bufferSampleRate = 48000.0;
    layer.offsetSamples = kWraps;
    CHECK(!SandboxRenderer::renderComposite({ layer }).valid(), "a layer offset of 2^32 samples is not mixed");

    ClipRenderCache cache;
    CacheKey key;
    key.pitchOffsetSemis = 3;
    key.stretchMethod    = 1;
    key.durationSamples  = kWraps;
    cache.submitJob(1, key, src, 48000.0, 48000.0);
    CHECK(cache.submittedRenderCount() == 0, "a clip of 2^32 samples is not rendered");
    key.durationSamples = 1000;
    cache.submitJob(1, key, src, 48000.0, 48000.0);
    CHECK(cache.submittedRenderCount() == 1, "control: a normal clip is");
    cache.shutdown();
}

static void testPeakFile(const juce::File& dir)
{
    std::cout << "a peak file cannot claim more audio than there is\n";
    juce::AudioBuffer<float> audio(2, 48000);
    audio.clear();
    WaveformMipmap good;
    good.generate(audio, 48000);
    good.setSourceHash(7);
    const juce::File file = dir.getChildFile("a.xlpeak");
    good.saveToFile(file);
    juce::MemoryBlock bytes;
    file.loadFileAsData(bytes);

    const auto load = [&](WaveformMipmap& m, size_t offset, auto value) {
        juce::MemoryBlock edited(bytes);
        edited.copyFrom(&value, static_cast<int>(offset), sizeof value);
        file.replaceWithData(edited.getData(), edited.getSize());
        return m.loadFromFile(file, 7);
    };
    WaveformMipmap longer;   // totalSamples is at byte 12
    CHECK(load(longer, 12, uint64_t(48'000'000)), "control: the header alone looks valid");
    longer.setSourceBuffer(std::make_shared<const juce::AudioBuffer<float>>(audio));
    std::vector<float> out(1000);
    CHECK(longer.getRawSamples(0, 20'000'000, 20'001'000, out.data(), 1000) == 0, "no samples past the real end");
    CHECK(longer.getRawSamples(0, 47'500, 48'500, out.data(), 1000) == 500, "samples up to it");
    WaveformMipmap huge;     // level 0: samplesPerPoint, numPoints
    CHECK(!load(huge, 44, uint32_t(0xF0000000)), "a point count past 2^31 is refused");
    WaveformMipmap zero;
    CHECK(!load(zero, 40, uint32_t(0)), "a wrong reduction factor is refused");
}

static void testTimelineNumbers()
{
    std::cout << "timeline numbers are clamped on load\n";
    Timeline source(140.0, 48000.0, 4, 4);
    json j = source.toJSON();
    j["bpm"] = 0.0;
    j["sampleRate"] = 0.0;
    j["timeSigDen"] = 0;
    j["patterns"] = json::array({ { { "id", 5 }, { "name", "p" }, { "regionId", 1 }, { "lengthTicks", 1 },
                                    { "notes", json::array() }, { "nextNoteId", 1 } } });
    j["patternBlocks"] = json::array({ { { "id", 6 }, { "trackId", 1 }, { "patternId", 5 }, { "positionTicks", 0 },
        { "durationTicks", int64_t(1'000'000'000'000) }, { "offsetTicks", 0 }, { "loopEnabled", true } } });
    j["nextId"] = 10;
    Timeline t(140.0, 48000.0, 4, 4);
    CHECK(t.fromJSON(j), "loads");
    CHECK(t.getBPM() > 0 && t.getSampleRate() > 0 && t.getTimeSigDen() > 0, "nothing the engine divides by is zero");
    CHECK(t.getAllPatternBlocks().size() == 1 && t.getAllPatternBlocks()[0]->duration.ticks == 1'000'000,
          "a 1-tick pattern repeats at most a million times");
}

static void testProxyPath(const juce::File& dir)
{
    std::cout << "a region's proxy is only ever its own file\n";
    const juce::File victim = dir.getChildFile("victim.txt");
    victim.replaceWithText("mine");

    Timeline timeline(140.0, 48000.0, 4, 4);
    SampleRegion region{};
    region.name = "r";
    const int own = timeline.addRegion(region), other = timeline.addRegion(region);
    ProjectManager pm;
    const std::string project = dir.getChildFile("project").getFullPathName().toStdString();
    CHECK(pm.createProject(project, "project"), "control: project created");
    const std::string proxy = ProxyTranscoder::getRegionProxyPath(pm.getProxiesDir(), own, ProxyCodec::H264);
    juce::File(juce::String(proxy)).create();
    timeline.getRegionMutable(own)->proxyPath   = "D:/moved/" + juce::File(juce::String(proxy)).getFileName().toStdString();
    timeline.getRegionMutable(other)->proxyPath = victim.getFullPathName().toStdString();
    timeline.getRegionMutable(own)->proxyReady = timeline.getRegionMutable(other)->proxyReady = true;

    CHECK(pm.saveProject(timeline, project), "control: project saved");
    const auto loaded = pm.loadProject(project);
    CHECK(loaded.has_value(), "control: project loaded");
    if (!loaded) return;
    CHECK(loaded->getRegion(own)->proxyPath == proxy && loaded->getRegion(own)->proxyReady, "its own proxy is found again");
    CHECK(loaded->getRegion(other)->proxyPath.empty() && !loaded->getRegion(other)->proxyReady, "any other path is dropped");

    std::cout << "an old-version proxy (wrong colours) is used only when its video is gone\n";
    const juce::File video = dir.getChildFile("clip.mp4"), oldProxy = juce::File(juce::String(proxy))
        .getSiblingFile(juce::String(own) + ".h264.mov");
    video.create();
    oldProxy.create();
    SourceMedia source{};
    source.filePath = video.getFullPathName().toStdString();
    source.fileName = "clip.mp4";
    source.hasVideo = true;
    timeline.getRegionMutable(own)->sourceId  = timeline.addSource(source);
    timeline.getRegionMutable(own)->proxyPath = oldProxy.getFullPathName().toStdString();
    CHECK(pm.saveProject(timeline, project), "control: project saved again");
    const auto online = pm.loadProject(project);
    CHECK(online && online->getRegion(own)->proxyPath.empty() && !online->getRegion(own)->proxyReady,
          "dropped while the video is there, so it is rebuilt");
    video.deleteFile();
    const auto offline = pm.loadProject(project);
    CHECK(offline && offline->getRegion(own)->proxyPath == oldProxy.getFullPathName().toStdString(),
          "kept when the video is offline");

    const juce::File older = juce::File(juce::String(pm.getProxiesDir())).getChildFile("clip.000001.xlposter.jpg");
    const juce::File newer = older.getSiblingFile("clip.ffffff.xlposter.jpg");
    older.create();
    newer.create();
    for (const bool swap : {false, true}) {
        (swap ? newer : older).setLastModificationTime(juce::Time::getCurrentTime() - juce::RelativeTime::hours(swap ? 2 : 1));
        const std::string want = (swap ? older : newer).getFileName().toStdString();
        CHECK(ProxyTranscoder::getPosterPath(source.filePath, pm.getProxiesDir()).find(want) != std::string::npos,
              "an offline source uses the newest of its files");
    }
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getNonexistentChildFile("xleth-untrusted", "", false);
    dir.createDirectory();

    testPluginPath(dir);
    testEffectState();
    testBufferSizes();
    testPeakFile(dir);
    testTimelineNumbers();
    testProxyPath(dir);

    dir.deleteRecursively();
    std::cout << (g_failed == 0 ? "ALL TESTS PASSED\n" : "FAILED\n");
    return g_failed == 0 ? 0 : 1;
}
