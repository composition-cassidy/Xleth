// test_live_edit_undo — Ctrl+Z for faders and effect edits.
//
//   [1] One drag is one entry: steps of one press merge whatever its pauses, a new
//       press starts a new entry, wheel and key steps merge only while they keep
//       coming, and any other edit, an undo or a save ends the run.
//   [2] An undone edit can be redone to where the control really was.
//   [3] One effect out of a real chain and back: same place, bypass, settings and
//       permanent id, for effects whose settings are more than parameters too.
//   [4] Putting settings back touches only the parameters that differ, so a stock
//       effect is not reset (which would click during playback).

#include "audio/MixEngine.h"
#include "audio/XlethApexEffect.h"
#include "audio/XlethEQEffect.h"
#include "audio/XlethFilterEffect.h"
#include "audio/XlethWaveshaperEffect.h"
#include "commands/LiveEditCommand.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <chrono>
#include <iostream>
#include <thread>

static int g_failed = 0, g_passed = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) ++g_passed;                                                    \
        else { ++g_failed; std::cerr << "  FAIL line " << __LINE__ << ": " #cond "\n"; } \
    } while (0)

namespace {

using namespace std::chrono_literals;

struct Fader {
    float value = 0.0f;
    // What a handler does on every step of a drag.
    void step(UndoManager& um, const std::string& key, float v) {
        const float before = value;
        value = v;
        if (value == before || um.continuesLiveEdit(key)) return;
        um.recordApplied(std::make_unique<LiveEditCommand<float>>(
            "Volume", before, [this] { return value; }, [this](const float& x) { value = x; }), key);
    }
};

void testGestures() {
    Timeline tl;
    UndoManager um;
    um.setMergeWindow(40ms);
    Fader a, b;

    // A press held through a pause is one entry, its release-time commit included.
    um.setGesture(true);
    a.step(um, "a", 0.1f);
    std::this_thread::sleep_for(80ms);
    a.step(um, "a", 0.2f);
    um.setGesture(false);
    a.step(um, "a", 0.3f);
    CHECK(um.getUndoCount() == 1);

    // The next press is its own entry, however soon it comes.
    um.setGesture(true);
    a.step(um, "a", 0.5f);
    um.setGesture(false);
    CHECK(um.getUndoCount() == 2);

    CHECK(um.undo(tl) && a.value == 0.3f);
    CHECK(um.undo(tl) && a.value == 0.0f);
    CHECK(um.redo(tl) && a.value == 0.3f);
    CHECK(um.redo(tl) && a.value == 0.5f);

    // After an undo a step never joins the entry that is now on top.
    um.undo(tl);
    a.step(um, "a", 0.9f);
    CHECK(um.getUndoCount() == 2 && um.getRedoCount() == 0);
    CHECK(um.undo(tl) && a.value == 0.3f);

    // Wheel steps (no press): together while they keep coming, apart after a rest.
    um.clear();
    a.step(um, "a", 1.0f);
    a.step(um, "a", 1.1f);
    CHECK(um.getUndoCount() == 1);
    std::this_thread::sleep_for(80ms);
    a.step(um, "a", 1.2f);
    CHECK(um.getUndoCount() == 2);

    // Another control in between keeps both edits whole.
    b.step(um, "b", 2.0f);
    a.step(um, "a", 1.3f);
    CHECK(um.getUndoCount() == 4);

    // A save in the middle of a drag: what follows is unsaved, and says so.
    um.setGesture(true);
    a.step(um, "a", 1.4f);
    um.markSavepoint();
    CHECK(!um.isDirty());
    a.step(um, "a", 1.5f);
    CHECK(um.isDirty());
    um.setGesture(false);

    // Inside a group: one entry with the rest of the gesture.
    um.clear();
    const int token = um.beginGroup("Both");
    a.step(um, "a", 0.0f);
    b.step(um, "b", 0.0f);
    um.endGroup(token);
    CHECK(um.getUndoCount() == 1);
    CHECK(um.undo(tl) && a.value == 1.5f && b.value == 2.0f);
}

std::string stateOf(MixEngine& mix, int track, int node) {
    juce::MemoryBlock b;
    return mix.getEffectState(track, node, b) ? b.toBase64Encoding().toStdString() : std::string{};
}

// Two saved states say the same: everything but numbers exactly, numbers to the last
// digits a trip through a parameter's 0..1 range keeps.
bool sameState(const std::string& a, const std::string& b) {
    auto parse = [](const std::string& text) {
        juce::MemoryBlock block;
        block.fromBase64Encoding(text);
        return juce::AudioProcessor::getXmlFromBinary(block.getData(), static_cast<int>(block.getSize()));
    };
    auto x = parse(a), y = parse(b);
    if (!x || !y || x->getNumChildElements() != y->getNumChildElements()) return false;
    for (int i = 0; i < x->getNumChildElements(); ++i) {
        auto *p = x->getChildElement(i), *q = y->getChildElement(i);
        if (!p->hasTagName("PARAM")) continue;
        const double v = p->getDoubleAttribute("value"), w = q->getDoubleAttribute("value");
        if (std::abs(v - w) > 1.0e-5 * std::max(1.0, std::abs(w))) return false;
        p->setAttribute("value", 0); q->setAttribute("value", 0);
    }
    return x->isEquivalentTo(y.get(), true);
}

int slotOf(MixEngine& mix, int track, const std::string& id) {
    const auto chain = nlohmann::json::parse(track < 0 ? mix.getMasterEffectChainState() : mix.getEffectChainState(track));
    for (const auto& s : chain) if (s.value("effectInstanceId", std::string{}) == id) return s.value("position", -1);
    return -1;
}

// Takes `pluginId` out of the middle of a chain and puts it back.
void roundTrip(MixEngine& mix, int track, const std::string& pluginId,
               const std::function<void(XlethEffectBase&)>& change) {
    auto add = [&](const std::string& id, int pos) {
        return track < 0 ? mix.addMasterEffect(id, pos) : mix.addEffect(track, id, pos);
    };
    const int before = add("delay", 0), node = add(pluginId, 1), after = add("reverb", 2);
    CHECK(before >= 0 && node >= 0 && after >= 0);
    auto* fx = track < 0 ? mix.getMasterEffectPtr(node) : mix.getEffectPtr(track, node);
    CHECK(fx != nullptr);
    if (fx == nullptr) return;
    change(*fx);
    if (track < 0) mix.setMasterEffectBypass(node, true); else mix.setEffectBypass(track, node, true);

    const std::string id = mix.getEffectInstanceIdForNode(track, node);
    const std::string state = stateOf(mix, track, node);
    const nlohmann::json captured = mix.captureEffect(track, node);
    CHECK(!id.empty() && !state.empty() && captured.is_object());

    CHECK(track < 0 ? mix.removeMasterEffect(node) : mix.removeEffect(track, node));
    CHECK(mix.getEffectNodeIdForInstance(track, id) == -1);
    const int back = mix.insertEffect(track, captured);
    CHECK(back >= 0);
    CHECK(mix.getEffectNodeIdForInstance(track, id) == back);
    CHECK(slotOf(mix, track, id) == 1);
    const auto again = mix.captureEffect(track, back);
    CHECK(again.is_object() && again.value("bypassed", false));
    if (!sameState(stateOf(mix, track, back), state)) {
        ++g_failed;
        std::cerr << "  FAIL " << pluginId << ": settings differ after the round trip\n";
    } else ++g_passed;

    for (const auto& slot : nlohmann::json::parse(track < 0 ? mix.getMasterEffectChainState() : mix.getEffectChainState(track))) {
        const int n = slot["nodeId"].get<int>();
        if (track < 0) mix.removeMasterEffect(n); else mix.removeEffect(track, n);
    }
}

void testEffects() {
    MixEngine mix;
    mix.prepare(48000.0, 512);

    for (int track : { 3, -1 }) {
        roundTrip(mix, track, "xletheq", [](XlethEffectBase& e) {
            auto& eq = dynamic_cast<XlethParametricEQ&>(e);
            eq.addBand(); eq.addBand();
            eq.setBandParam(1, "freq", 3200.0f); eq.setBandParam(1, "gain", -7.5f);
        });
        roundTrip(mix, track, "xlethfilter", [](XlethEffectBase& e) {
            auto& f = dynamic_cast<XlethFilterEffect&>(e);
            const int slot = f.addSlot();
            f.setSlotParam(slot, "cutoff", 740.0f);
        });
        roundTrip(mix, track, "apex", [](XlethEffectBase& e) {
            auto& a = dynamic_cast<XlethApexEffect&>(e);
            CHECK(a.setBandCurveJSON(1, R"({"nodes":[{"in":-24,"out":-20},{"in":0,"out":-3},{"in":12,"out":0}],"tensions":[0,0]})"));
        });
        roundTrip(mix, track, "waveshaper", [](XlethEffectBase& e) {
            CHECK(dynamic_cast<XlethWaveshaperEffect&>(e).setControlPoints({ { -1.0f, -0.4f }, { 0.2f, 0.6f }, { 1.0f, 1.0f } }));
        });
        roundTrip(mix, track, "gloss", [](XlethEffectBase& e) { CHECK(e.setParameterValue("bandmix", 0.0f)); });
    }

    // Nothing there: nothing captured, nothing inserted, nothing thrown.
    CHECK(mix.captureEffect(3, 9999).is_null());
    CHECK(mix.captureEffect(77, 1).is_null());
    CHECK(mix.insertEffect(77, nlohmann::json{ { "pluginId", "delay" } }) == -1);
}

void testStateRestore() {
    MixEngine mix;
    mix.prepare(48000.0, 512);
    const int node = mix.addEffect(5, "xletheq", 0);
    auto* eq = dynamic_cast<XlethParametricEQ*>(mix.getEffectPtr(5, node));
    CHECK(eq != nullptr);
    if (!eq) return;
    eq->addBand();
    juce::MemoryBlock before;
    CHECK(mix.getEffectState(5, node, before));

    // Parameters only.
    eq->setBandParam(0, "gain", 9.0f);
    eq->setBandParam(0, "freq", 250.0f);
    CHECK(mix.restoreEffectState(5, node, before));
    CHECK(stateOf(mix, 5, node) == before.toBase64Encoding().toStdString());

    // A band count is not a parameter: the full restore has to bring it back.
    eq->addBand();
    CHECK(eq->getBandCount() == 2);
    CHECK(mix.restoreEffectState(5, node, before));
    CHECK(eq->getBandCount() == 1);

    // Every stock effect: move all its parameters, put them back.
    for (const char* id : { "compressor", "glue", "opto", "fet", "varimu", "limiter", "apex", "gloss", "overdone",
                            "transientproc", "resonancesuppressor", "xletheq", "xlethfilter", "distortion", "waveshaper",
                            "amp", "delay", "reverb", "chorus", "flanger", "phaser", "uniflange", "phanjer",
                            "pitchshifter", "fedda", "szkrezh", "smartbalance" }) {
        const int n = mix.addEffect(6, id, 0);
        if (n < 0) { std::cerr << "  (skipped, not in this build: " << id << ")\n"; continue; }
        juce::MemoryBlock was;
        mix.getEffectState(6, n, was);
        const std::string wasText = stateOf(mix, 6, n);
        for (const auto& p : nlohmann::json::parse(mix.getEffectParameters(6, n))) {
            const float lo = p.value("min", 0.0f), hi = p.value("max", 1.0f), v = p.value("value", lo);
            mix.setEffectParameter(6, n, p.value("id", std::string{}), v > (lo + hi) * 0.5f ? lo : hi);
        }
        const bool moved = stateOf(mix, 6, n) != wasText;
        const bool ok = mix.restoreEffectState(6, n, was);
        // Compared as parameter values: text can differ in a float's last digits.
        bool same = true;
        const auto now = nlohmann::json::parse(mix.getEffectParameters(6, n));
        mix.setEffectStateInformation(6, n, was.getData(), static_cast<int>(was.getSize()));
        const auto exact = nlohmann::json::parse(mix.getEffectParameters(6, n));
        for (size_t i = 0; i < exact.size() && i < now.size(); ++i) {
            const std::string param = now[i].value("id", std::string{});
            if (param == "mono_check" || param == "compare") continue;   // Fedda's listening buttons: never saved, so never undone
            const double a = now[i].value("value", 0.0), b = exact[i].value("value", 0.0);
            if (std::abs(a - b) > 1.0e-4 * std::max(1.0, std::abs(b))) {
                same = false;
                std::cerr << "  " << id << "." << param << ": " << a << " vs " << b << "\n";
            }
        }
        if (moved && ok && same) ++g_passed;
        else { ++g_failed; std::cerr << "  FAIL " << id << " moved=" << moved << " ok=" << ok << " same=" << same << "\n"; }
        mix.removeEffect(6, n);
    }
}

} // namespace

int main() {
    juce::ScopedJuceInitialiser_GUI juceInit;
    testGestures();
    testEffects();
    testStateRestore();
    std::cout << g_passed << " passed, " << g_failed << " failed\n";
    if (g_failed == 0) std::cout << "ALL TESTS PASSED\n";
    return g_failed == 0 ? 0 : 1;
}
