#pragma once

// ─── ClapModule (P6) ─────────────────────────────────────────────────────────
// One loaded .clap DLL: LoadLibrary, clap_entry->init(path), and on release
// clap_entry->deinit() + FreeLibrary.
//
// Ref-counted per path (case-insensitive): every ClapPluginInstance and every
// scan holds a std::shared_ptr. init() runs once when the first owner acquires
// the module, deinit() + FreeLibrary once when the last owner lets go — always
// on the main thread. If the last owner dies on another thread, the release is
// queued and done by the next main-thread tick (pumpMainThread). acquire() is
// main-thread only, so init/deinit are never called concurrently with each
// other (entry.h forbids that).

#include <clap/clap.h>

#include <juce_core/juce_core.h>

#include <memory>

namespace xleth::clap {

class ClapModule
{
public:
    // Main thread. Returns the live module for `path`, loading and init()-ing
    // it if needed. nullptr + `error` on failure (no DLL, no clap_entry,
    // incompatible clap_version, init() returned false).
    static std::shared_ptr<ClapModule> acquire(const juce::String& path, juce::String& error);

    // Main thread: performs releases queued by off-thread owners.
    static void drainDeferredReleases();

    ~ClapModule();

    const clap_plugin_entry_t*   entry() const noexcept { return entry_; }
    const clap_plugin_factory_t* pluginFactory() const noexcept { return factory_; }
    const juce::String&          path() const noexcept { return path_; }
    clap_version_t               entryVersion() const noexcept { return entry_ ? entry_->clap_version : clap_version_t{}; }

private:
    ClapModule() = default;
    static void release(ClapModule* m);

    juce::String                 path_;
    juce::String                 key_;
    void*                        handle_  = nullptr;   // HMODULE
    const clap_plugin_entry_t*   entry_   = nullptr;
    const clap_plugin_factory_t* factory_ = nullptr;
    bool                         initialised_ = false;
};

} // namespace xleth::clap
