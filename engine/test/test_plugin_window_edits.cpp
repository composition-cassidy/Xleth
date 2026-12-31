// A tweak made in a plugin's own window marks the project unsaved. Playback, automation
// and a plugin that changes itself do not.

#include "audio/EditorProcessCoordinator.h"
#include "audio/PluginWindowEdits.h"
#include "audio/clap/ClapMainThread.h"

#include <cstdio>

static int failed = 0;
static void check(bool cond, const char* what)
{
    std::printf("  %s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) ++failed;
}

struct Knob final : juce::HostedAudioProcessorParameter
{
    float value = 0.0f;
    float getValue() const override { return value; }
    void setValue(float v) override { value = v; }
    float getDefaultValue() const override { return 0.0f; }
    juce::String getName(int) const override { return "Knob"; }
    juce::String getLabel() const override { return {}; }
    float getValueForText(const juce::String& t) const override { return t.getFloatValue(); }
    juce::String getParameterID() const override { return "knob"; }
};

struct StubPlugin final : juce::AudioPluginInstance
{
    Knob* knob = new Knob;
    int statesApplied = 0;
    StubPlugin() { addHostedParameter(std::unique_ptr<juce::HostedAudioProcessorParameter>(knob)); }
    void fillInPluginDescription(juce::PluginDescription&) const override {}
    const juce::String getName() const override { return "Stub"; }
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override { ++statesApplied; }
};

static void testWhoMadeTheChange()
{
    std::printf("In the plugin window\n");
    PluginWindowEdits e;
    const auto late = PluginWindowEdits::kInputMs + 1001;

    check(!e.isUserParamChange(3, true, 1000), "a parameter moving with nobody at the window is not an edit");
    check(!e.isUserStateChange(1000), "nor is the state a plugin reports right after opening");

    e.gestureBegin(3);
    check(e.isUserParamChange(3, true, 1000), "a held knob is");
    check(!e.isUserParamChange(4, true, 1000), "another parameter moving meanwhile is not");
    e.gestureEnd(3);
    check(!e.isUserParamChange(3, true, 1000), "nor the same one after it is let go");

    e.userInput(1000);
    check(e.isUserParamChange(5, true, 1200), "a change just after a click is, for plugins that report no knob hold");
    check(!e.isUserParamChange(5, false, 1200), "but not one the plugin makes while it processes audio");
    check(e.isUserStateChange(1200), "a preset loaded after a click is");
    check(!e.isUserParamChange(5, true, late) && !e.isUserStateChange(late), "long after the click, neither is");

    e.userInput(0xFFFFFFF0u);
    check(e.isUserStateChange(0x10u), "the millisecond clock may wrap around");
}

static void testWhatReachesTheProject()
{
    std::printf("In the engine\n");
    StubPlugin plugin;
    EditorProcessCoordinator coordinator(&plugin);
    int edits = 0;
    float knobAtEdit = -1.0f;
    coordinator.onUserEdit_ = [&] { ++edits; knobAtEdit = plugin.knob->value; };
    auto& link = static_cast<juce::ChildProcessCoordinator&>(coordinator);
    const auto receive = [&](const juce::String& m) {
        link.handleMessageFromWorker({ m.toRawUTF8(), m.getNumBytesAsUTF8() });
        xleth::clap::pumpMainThread();
    };

    plugin.knob->setValueNotifyingHost(0.25f);
    check(edits == 0, "automation moving the plugin is not an edit");
    receive("PARM\n0\n0.500000\n0");
    check(plugin.knob->value == 0.5f && edits == 0, "a change the plugin made itself is applied, not counted");
    receive("PARM\n0\n0.750000\n1");
    check(edits == 1 && knobAtEdit == 0.75f, "the user's change is counted once it is applied");
    receive("STAT\nYWJj\n0");
    check(plugin.statesApplied == 1 && edits == 1, "a state sent on opening is applied, not counted");
    receive("STAT\nYWJj\n1");
    check(plugin.statesApplied == 2 && edits == 2, "a preset the user loaded is counted");
    receive("PARM\n9\n0.5\n1");
    check(edits == 2, "a parameter that does not exist is not");
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    xleth::clap::useExternalMainThreadPump();
    testWhoMadeTheChange();
    testWhatReachesTheProject();
    std::printf(failed == 0 ? "ALL PASSED\n" : "%d FAILED\n", failed);
    return failed == 0 ? 0 : 1;
}
