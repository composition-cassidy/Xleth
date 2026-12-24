#pragma once

// ─── ClapEditor (P7) ─────────────────────────────────────────────────────────
// juce::AudioProcessorEditor over a CLAP plugin's ext/gui.h window. Returned by
// ClapPluginInstance::createEditor() and shown by xleth-editor-host.exe exactly
// like a VST3/VST2 editor (DocumentWindow content, owned popup of Electron's
// main window, PARM/STAT mirror). Never created in the engine process.
//
// ── Embedding (preferred: is_api_supported(win32, false)) ───────────────────
// The plugin is embedded into a dedicated plain Win32 window ("container", own
// window class) hosted by a juce::HWNDComponent - never the DocumentWindow's
// top-level HWND, so the plugin cannot draw over the frame. The container is
// created as a hidden WS_POPUP; HWNDComponent makes it WS_CHILD of the editor's
// peer when the window is shown, and set_parent(container) + show() follow on
// the next tick once it really is a child (CLAP order: create → set_scale →
// can_resize → get_size → set_parent → show).
//
// ── Floating fallback (is_api_supported(win32, true) only) ──────────────────
// create(win32, true); on show: set_transient(<DocumentWindow HWND>),
// suggest_title(<name>), show(). The JUCE editor is a small placeholder; closing
// it destroys the plugin window.
//
// ── Sizes ───────────────────────────────────────────────────────────────────
// CLAP win32 sizes are PHYSICAL pixels; JUCE component sizes are logical.
// logical = round(physical / scale), scale = the peer's platform scale (the
// primary display's before the window exists). The constrainer (resizable GUIs
// only) applies get_resize_hints() (locked axes, aspect ratio) and adjust_size()
// during a user drag; resized() then calls set_size(). Plugin-initiated
// request_resize: inline on the main thread (the answer must mean "applied"),
// otherwise on the next tick.
//
// ── DPI ─────────────────────────────────────────────────────────────────────
// set_scale(<display scale>) before get_size. When the peer's scale changes
// (moved to another monitor, display setting changed): set_scale(new) and
// re-query get_size. If set_scale returns false the plugin handles DPI itself:
// its sizes are still physical, so no host-side rescale is applied on top.
//
// ── Teardown (main thread) ──────────────────────────────────────────────────
// hide() → destroy() before the container HWND is destroyed and before the
// instance is destroyed: in ~ClapEditor (normal close, including the OS title
// bar: the DocumentWindow deletes its content before its peer), in the
// container's WM_DESTROY if a parent window is destroyed first (children still
// exist at the parent's WM_DESTROY), and from ~ClapPluginInstance if an owner
// deletes the instance with the editor still open.
//
// Threading: everything here is the main (JUCE message) thread. Host gui
// callbacks from other threads only set flags on ClapHost (ClapGuiRequests),
// read by onMainThreadTick().

#include "audio/clap/ClapHost.h"
#include "audio/clap/ClapMainThread.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_extra/juce_gui_extra.h>

#include <cstdint>
#include <memory>
#include <string>

namespace xleth::clap {

class ClapPluginInstance;

class ClapEditor final : public juce::AudioProcessorEditor,
                         private MainThreadClient,
                         private ClapGuiHandler,
                         private juce::Timer
{
public:
    // Main thread. nullptr if the plugin's gui->create() fails.
    static std::unique_ptr<ClapEditor> create(ClapPluginInstance& owner);
    ~ClapEditor() override;

    // Main thread. hide() (unless the plugin already destroyed its window) →
    // destroy(), once; stops all host → plugin GUI traffic. Idempotent.
    void destroyPluginGui(const char* why, bool callHide = true);

    void paint(juce::Graphics&) override;
    void resized() override;

    // Called by the container's window procedure.
    void containerDestroying();

private:
    class HintConstrainer final : public juce::ComponentBoundsConstrainer
    {
    public:
        explicit HintConstrainer(ClapEditor& e) : editor_(e) {}
        void setHints(const clap_gui_resize_hints_t* hints);   // nullptr = no hints
        void checkBounds(juce::Rectangle<int>& bounds, const juce::Rectangle<int>& previous,
                         const juce::Rectangle<int>& limits, bool isStretchingTop, bool isStretchingLeft,
                         bool isStretchingBottom, bool isStretchingRight) override;
    private:
        ClapEditor& editor_;
        bool lockWidth_ = false, lockHeight_ = false;
    };

    explicit ClapEditor(ClapPluginInstance& owner);

    // MainThreadClient: attach, DPI changes, host_gui requests.
    void onMainThreadTick() override;
    // ClapGuiHandler: request_resize on the main thread.
    bool clapGuiResizeNow(std::uint32_t width, std::uint32_t height) override;
    // juce::Timer (30 Hz): the request_flush compatibility fallback.
    void timerCallback() override;

    void tryAttach();
    void rescale(double newScale);
    void refreshHints();
    void applyPluginSize(std::uint32_t width, std::uint32_t height, const char* why);
    void applyPhysicalToComponent(std::uint32_t width, std::uint32_t height);
    void adjustLogicalBounds(juce::Rectangle<int>& bounds) const;   // for the constrainer
    void requestCloseWindow(const char* why);
    bool createContainer(std::uint32_t width, std::uint32_t height);

    int           toLogical(std::uint32_t physical) const noexcept;
    std::uint32_t toPhysical(int logical) const noexcept;

    ClapPluginInstance&      owner_;
    const clap_plugin_t*     plugin_;
    const clap_plugin_gui_t* gui_;
    ClapHost&                host_;
    const bool               floating_;
    std::string              nameUtf8_;

    // The native child window the plugin is embedded into. Windows: an HWND of our
    // own class in a juce::HWNDComponent. Linux: the X11 host window that
    // juce::XEmbedComponent creates and re-parents into the editor's peer.
#ifdef _WIN32
    void*                 container_ = nullptr;   // HWND
    juce::HWNDComponent   hwndComp_;
#else
    unsigned long         container_ = 0;         // X11 Window
    juce::XEmbedComponent hwndComp_ { true, false };
#endif
    void syncContainerBounds();
    HintConstrainer       constrainer_ { *this };

    bool          guiCreated_ = false, attached_ = false, registered_ = false, handlerSet_ = false;
    bool          canResize_ = false, scaleAccepted_ = false, closeRequested_ = false;
    bool          applyingSize_ = false;            // our own setSize: never call the plugin back
    bool          callingSetSize_ = false;          // inside gui->set_size()
    bool          nestedResize_ = false;            // request_resize arrived inside set_size()
    std::uint32_t nestedW_ = 0, nestedH_ = 0;
    double        scale_ = 1.0;                     // scale given to set_scale / used for conversions
    float         pendingScale_ = 0.0f;             // from the notifier, applied on the tick
    std::uint32_t physW_ = 0, physH_ = 0;           // the plugin's current size (physical px)
    int           attachWaitTicks_ = 0;

    juce::NativeScaleFactorNotifier scaleNotifier_;

    JUCE_DECLARE_NON_COPYABLE(ClapEditor)
};

} // namespace xleth::clap
