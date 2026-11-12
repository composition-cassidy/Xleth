#pragma once

// ─── ClapPluginInstance (P6) ─────────────────────────────────────────────────
// juce::AudioPluginInstance over one clap_plugin_t. Effects only: no note
// ports, no MIDI. Wrapped in GuardedPluginWrapper like VST3/VST2. The GUI
// (ext/gui.h) is ClapEditor (P7), created only in xleth-editor-host.exe.
//
// ── Thread model ────────────────────────────────────────────────────────────
// main thread  (JUCE message thread): create/init/destroy, activate/deactivate,
//              state save/load, params get_info/get_value/value_to_text, the
//              main-thread tick (ClapMainThread.h).
// audio thread (whoever calls processBlock - live callback or export):
//              start/stop_processing, reset, process, tail.get.
// The "audio role" (audioRole_) makes the audio thread exclusive: processBlock
// takes it with a CAS and outputs bypass when the main thread holds it. The
// main thread takes it to (a) stop processing when the callback is idle and
// (b) flush parameters while the plugin is active but nobody processes.
//
// ── Lifecycle / teardown rule ───────────────────────────────────────────────
// stop_processing() is [audio-thread] and must come before deactivate():
//   1. the main thread sets bypassAudio_; the next processBlock sees it, calls
//      stop_processing() and clears processingStarted_ (the acknowledgement);
//   2. the main thread waits for that, bounded by 2 x block + 50 ms, but only
//      if the callback ran recently;
//   3. otherwise (transport stopped, callback idle) it takes the audio role -
//      so no other thread can be processing - and calls stop_processing()
//      itself inside a ScopedAudioThread. Legal: CLAP lets the host mark any
//      thread as the audio thread while it guarantees exclusivity.
// Then deactivate() (main). Destroy order: stop → deactivate → destroy() →
// module release, all on the main thread.
//
// ── Parameters ──────────────────────────────────────────────────────────────
// Host → plugin (UI, envelope/LFO applier, editor-host mirror - any non-audio
// thread, concurrently): ClapParameter::setValue stores the plain value in an
// atomic and sets a bit in an atomic<uint64_t> bitset. processBlock exchanges
// each dirty word with 0 and emits CLAP_EVENT_PARAM_VALUE at time 0 (gesture
// begin/end the same way). No allocation, no lock.
// Plugin → host: output PARAM_VALUE / gesture events update the cached value
// on the audio thread and go through a preallocated SPSC ring; the main tick
// drains it and calls the JUCE listeners. JUCE listeners never run on the
// audio thread.
// Idle flush: with nothing processing, pending changes (and request_flush)
// are delivered with params.flush() - on the main thread when inactive, under
// the audio role when active ([active ? audio-thread : main-thread]).

#include "audio/clap/ClapEventLists.h"
#include "audio/clap/ClapHost.h"
#include "audio/clap/ClapLatencyObserver.h"
#include "audio/clap/ClapModule.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace xleth::clap {

class ClapPluginInstance;

// ── ClapParameter ───────────────────────────────────────────────────────────
class ClapParameter final : public juce::AudioPluginInstance::HostedParameter
{
public:
    ClapParameter(ClapPluginInstance& owner, int index, const clap_param_info_t& info, double value);

    float        getValue() const override;
    void         setValue(float newValue) override;   // host → plugin
    float        getDefaultValue() const override;
    juce::String getName(int maximumStringLength) const override;
    juce::String getLabel() const override { return {}; }
    juce::String getText(float normalisedValue, int maximumStringLength) const override;
    float        getValueForText(const juce::String& text) const override;
    int          getNumSteps() const override;
    bool         isDiscrete() const override;
    bool         isBoolean() const override;
    bool         isAutomatable() const override;
    bool         isMetaParameter() const override { return false; }
    juce::String getParameterID() const override { return idString_; }

    clap_id       getClapId() const noexcept { return id_; }
    int           getClapIndex() const noexcept { return index_; }
    std::uint32_t getClapFlags() const noexcept { return flags_.load(std::memory_order_acquire); }
    bool isHidden() const noexcept   { return (getClapFlags() & CLAP_PARAM_IS_HIDDEN) != 0; }
    bool isReadOnly() const noexcept { return (getClapFlags() & CLAP_PARAM_IS_READONLY) != 0; }
    bool isBypass() const noexcept   { return (getClapFlags() & CLAP_PARAM_IS_BYPASS) != 0; }
    bool isStepped() const noexcept  { return (getClapFlags() & CLAP_PARAM_IS_STEPPED) != 0; }

    // ── The one place where CLAP plain values (min..max) and JUCE normalised
    // values (0..1) are converted. Stepped values are whole numbers.
    double toPlain(float normalised) const noexcept;
    float  toNormalised(double plain) const noexcept;

    double getPendingPlain() const noexcept { return pending_.load(std::memory_order_acquire); }
    double getCurrentPlain() const noexcept { return current_.load(std::memory_order_acquire); }
    // Plugin-reported value (process/flush output, get_value). Does not echo
    // back to the plugin.
    void setCurrentPlain(double plain) noexcept { current_.store(plain, std::memory_order_release); }

    // Main thread: params.rescan(INFO/TEXT/ALL) refresh for an id that still exists.
    void updateInfo(const clap_param_info_t& info);
    void clearTextCache();

private:
    ClapPluginInstance&        owner_;
    const int                  index_;
    const clap_id              id_;
    const juce::String         idString_;
    std::atomic<std::uint32_t> flags_;
    std::atomic<double>        min_, max_, default_;
    std::atomic<double>        current_, pending_;

    mutable juce::SpinLock textLock_;          // name_, lastText*
    juce::String           name_;
    mutable double         lastTextPlain_ = 0.0;
    mutable bool           haveLastText_  = false;
    mutable juce::String   lastText_;
};

// ── ClapPluginInstance ──────────────────────────────────────────────────────
class ClapPluginInstance final : public juce::AudioPluginInstance,
                                 private ClapHostDelegate,
                                 private juce::AudioProcessorParameter::Listener
{
public:
    struct PortLayout
    {
        std::vector<std::uint32_t> inChannels;    // per port; index 0 = main
        std::vector<std::uint32_t> outChannels;
        juce::String               mainInName, mainOutName;
        std::uint32_t mainIn() const noexcept  { return inChannels.empty()  ? 0u : inChannels[0]; }
        std::uint32_t mainOut() const noexcept { return outChannels.empty() ? 0u : outChannels[0]; }
    };

    // Main thread. Creates, init()s and wraps `clapId` from `module`'s
    // factory. nullptr + `error` on failure.
    static std::unique_ptr<ClapPluginInstance> create(std::shared_ptr<ClapModule> module,
                                                      const char* clapId,
                                                      const juce::PluginDescription& desc,
                                                      double sampleRate, int blockSize,
                                                      juce::String& error);

    // Main thread: audio ports of an initialised, deactivated plugin.
    static PortLayout queryPorts(const clap_plugin_t* plugin);

    ~ClapPluginInstance() override;

    // ── AudioPluginInstance ──
    void fillInPluginDescription(juce::PluginDescription&) const override;

    // ── AudioProcessor ──
    const juce::String getName() const override { return name_; }
    void   prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void   releaseResources() override;
    void   reset() override;
    void   processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using  juce::AudioPluginInstance::processBlock;
    bool   isBusesLayoutSupported(const BusesLayout&) const override;
    double getTailLengthSeconds() const override;
    bool   acceptsMidi() const override  { return false; }
    bool   producesMidi() const override { return false; }
    bool   isMidiEffect() const override { return false; }
    // P7: true when the plugin has CLAP_EXT_GUI and supports win32 (embedded or
    // floating); decided once, on the main thread, at construction.
    bool   hasEditor() const override    { return guiMode_ != GuiMode::none; }
    // A ClapEditor (ClapEditor.h), or nullptr. Refused in the engine worker:
    // CLAP editors only ever run in xleth-editor-host.exe.
    juce::AudioProcessorEditor* createEditor() override;
    int    getNumPrograms() override { return 1; }
    int    getCurrentProgram() override { return 0; }
    void   setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void   changeProgramName(int, const juce::String&) override {}
    void   getStateInformation(juce::MemoryBlock&) override;
    void   setStateInformation(const void* data, int sizeInBytes) override;
    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam_; }

    // ── Diagnostics ──
    struct Stats
    {
        std::uint64_t processCalls, restarts, flushesMain, flushesAudioRole,
                      stopsOnAudioThread, stopsOnMainThread, sleeps,
                      paramEventsIn, paramNotificationsOut, droppedNotifications;
    };
    Stats getStats() const noexcept;
    bool  isActive() const noexcept { return activeForAudio_.load(std::memory_order_acquire); }
    const clap_plugin_t* getClapPlugin() const noexcept { return plugin_; }

    // Main thread. Told after a request_restart re-activation changed the
    // reported latency (GuardedPluginWrapper → refreshReportedLatency + PDC).
    void setLatencyObserver(LatencyObserver* observer) noexcept { latencyObserver_ = observer; }

    // ── For ClapEditor (P7, main thread) ──
    enum class GuiMode { none, embedded, floating };
    GuiMode                  getGuiMode() const noexcept { return guiMode_; }
    const clap_plugin_gui_t* getGuiExtension() const noexcept { return guiExt_; }
    ClapHost&                getClapHost() noexcept { return *host_; }
    // Compatibility fallback for plugins that never call params.request_flush:
    // called at 30 Hz while the editor is open. Flushes only while nothing is
    // processing and only until the plugin is seen calling request_flush.
    void editorPollFlush();
    // Diagnostics for the editor's close log line.
    struct EditorPollStats { std::uint64_t polls, deliveries; bool requestFlushSeen; };
    EditorPollStats getEditorPollStats() const noexcept;

    // ── For ClapParameter ──
    void markParamDirty(int index) noexcept;
    bool valueToText(clap_id id, double plain, juce::String& out) const;     // main thread
    bool textToValue(clap_id id, const juce::String& text, double& out) const; // main thread

private:
    ClapPluginInstance(std::shared_ptr<ClapModule> module, std::unique_ptr<ClapHost> host,
                       const clap_plugin_t* plugin, const juce::PluginDescription& desc,
                       PortLayout ports);
    static BusesProperties busesFor(const PortLayout& ports);

    // ClapHostDelegate (main thread)
    void clapRescanParams(clap_param_rescan_flags flags) override;
    void clapServiceMainThread(bool restartRequested, bool flushRequested) override;

    // AudioProcessorParameter::Listener (host gestures, any thread)
    void parameterValueChanged(int, float) override {}
    void parameterGestureChanged(int parameterIndex, bool gestureIsStarting) override;

    // Lifecycle (main thread)
    bool activatePlugin();
    void deactivatePlugin();
    bool quiesceAudio();          // stop processing + keep processBlock out of the plugin
    void resumeAudio();
    bool acquireAudioRole(int timeoutMs);
    void releaseAudioRole() noexcept;
    bool audioRanRecently() const noexcept;
    int  blockMs() const noexcept;
    void serviceRestart();
    void allocateBuffers();

    // Parameters
    void buildParameters();
    int  indexForClapId(clap_id id) const noexcept;
    bool anyParamDirty() const noexcept;
    void clearDirtyParams() noexcept;
    void collectHostParamEvents() noexcept;     // role holder
    void handleOutputEvents() noexcept;         // role holder
    void pushNote(int index, int kind, double plain) noexcept;
    void drainParamNotes();                     // main thread
    void refreshParamInfos();                   // main thread
    void refreshParamValues();                  // main thread
    void flushOnThisThread();                   // main thread (inactive) or role holder
    void flushIfIdle(bool countAsIdleFlush = true);   // main thread, non-blocking
    void flushPendingBlocking();                // main thread, before a state save

    // Audio helpers (role holder)
    void passThrough(juce::AudioBuffer<float>& buffer) const noexcept;
    bool mainInputSilent(const juce::AudioBuffer<float>& buffer, int numSamples) const noexcept;
    void bindBuffers(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept;
    void finishOutputs(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept;
    void restoreDry(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept;
    bool fillTransport() noexcept;
    void refreshTail() noexcept;   // main or audio thread, active only

    // ── Plugin ──
    std::shared_ptr<ClapModule>        module_;
    std::unique_ptr<ClapHost>          host_;
    const clap_plugin_t*               plugin_ = nullptr;
    juce::PluginDescription            description_;
    juce::String                       name_;
    PortLayout                         ports_;

    const clap_plugin_params_t*        paramsExt_  = nullptr;
    const clap_plugin_state_t*         stateExt_   = nullptr;
    const clap_plugin_latency_t*       latencyExt_ = nullptr;
    const clap_plugin_tail_t*          tailExt_    = nullptr;
    const clap_plugin_gui_t*           guiExt_     = nullptr;
    GuiMode                            guiMode_    = GuiMode::none;
    LatencyObserver*                   latencyObserver_ = nullptr;   // main thread
    std::uint64_t                      editorPolls_ = 0, editorPollDeliveries_ = 0;   // main thread
    bool                               loggedPollFallback_ = false;                   // main thread

    // ── Parameters (fixed after construction) ──
    std::vector<ClapParameter*>                 params_;      // owned by AudioProcessor
    std::vector<std::pair<clap_id, int>>        idToIndex_;   // sorted by id
    int                                         dirtyWords_ = 0;
    std::unique_ptr<std::atomic<std::uint64_t>[]> dirtyValue_, dirtyBegin_, dirtyEnd_;
    ClapParameter*                              bypassParam_ = nullptr;
    std::vector<std::uint8_t>                   gestureOpen_;  // main thread
    bool                                        loggedStructuralRescan_ = false;

    ClapInputEventList  inEvents_;
    ClapOutputEventList outEvents_;

    // Plugin → host notifications: SPSC, producer = audio-role holder.
    struct ParamNote { std::int32_t index; std::int32_t kind; double plain; };
    std::vector<ParamNote>     notes_;
    std::atomic<std::uint32_t> noteHead_{0}, noteTail_{0};

    // ── Audio buffers (allocated in prepareToPlay, main thread) ──
    double sampleRate_ = 44100.0;
    int    maxBlock_   = 512;
    int    dryChannels_ = 0;
    std::vector<float>               dry_;        // dryChannels_ x maxBlock_ copy of the input
    std::vector<float>               fold_;       // mono fold of a stereo input
    std::vector<float>               zeros_;      // read-only silence for absent inputs
    std::vector<float>               discard_;    // outputs that do not land in the buffer
    std::vector<float*>              inPtrs_, outPtrs_;
    std::vector<clap_audio_buffer_t> inBufs_, outBufs_;
    clap_process_t                   process_{};
    clap_event_transport_t           transport_{};

    // ── Lifecycle state ──
    static constexpr int kRoleFree = 0, kRoleAudio = 1, kRoleMain = 2;
    bool                       activated_ = false;    // main thread
    bool                       wedged_    = false;    // main thread: audio role never released
    std::atomic<bool>          activeForAudio_{false};
    std::atomic<bool>          bypassAudio_{true};
    std::atomic<int>           audioRole_{kRoleFree};
    std::atomic<bool>          processingStarted_{false};
    std::atomic<bool>          resetRequested_{false};
    std::atomic<std::uint32_t> lastAudioMs_{0};
    std::atomic<std::uint32_t> tailSamples_{0};
    // Owned by the audio-role holder:
    std::int64_t steadyTime_       = 0;
    bool         sleeping_         = false;
    std::int64_t silentRunSamples_ = 0;

    // ── Stats ──
    std::atomic<std::uint64_t> processCalls_{0}, restarts_{0}, flushesMain_{0}, flushesAudioRole_{0},
                               stopsOnAudio_{0}, stopsOnMain_{0}, sleeps_{0}, paramEventsIn_{0},
                               notificationsOut_{0}, droppedNotes_{0};

    JUCE_DECLARE_NON_COPYABLE(ClapPluginInstance)
};

} // namespace xleth::clap
