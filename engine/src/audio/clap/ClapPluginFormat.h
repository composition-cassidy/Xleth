#pragma once

// ─── ClapPluginFormat (P6) ───────────────────────────────────────────────────
// juce::AudioPluginFormat for CLAP effects, format name "CLAP". Registered with
// addFormat(new ClapPluginFormat()) in all three AudioPluginFormatManagers
// (engine PluginRegistry, xleth-plugin-scanner, xleth-editor-host).
//
// Identity: one PluginDescription per clap_plugin_descriptor in the file,
//   pluginFormatName = "CLAP", fileOrIdentifier = the .clap path,
//   uniqueId = deprecatedUid = FNV-1a-32 of the descriptor's id string,
//   category = features joined with '|', isInstrument = "instrument" feature.
// So the P4 stableId is "CLAP:<hex>:<hex>" with the same hash twice.
// Two descriptors of one file with the same hash are an error, never a guess.
//
// Default folders (clap/entry.h): %COMMONPROGRAMFILES%\CLAP,
// %LOCALAPPDATA%\Programs\Common\CLAP, plus every directory in CLAP_PATH
// (';'-separated on Windows). Searched recursively for *.clap files.

#include <juce_audio_processors/juce_audio_processors.h>

#include <cstdint>

namespace xleth::clap {

class ClapPluginFormat final : public juce::AudioPluginFormat
{
public:
    static constexpr const char* kFormatName = "CLAP";

    ClapPluginFormat() = default;

    juce::String getName() const override { return kFormatName; }

    // Loads the DLL (main thread; marshalled there when called from another
    // thread in a process that runs a JUCE message loop - the scanner calls it
    // on its IPC thread). Each descriptor is also created, init()ed and asked
    // for its audio ports, then destroyed, so a plugin that crashes on create
    // is caught by the scanner instead of the engine.
    void findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& results,
                             const juce::String& fileOrIdentifier) override;

    bool fileMightContainThisPluginType(const juce::String& fileOrIdentifier) override;
    juce::String getNameOfPluginFromIdentifier(const juce::String& fileOrIdentifier) override;
    bool pluginNeedsRescanning(const juce::PluginDescription&) override;
    bool doesPluginStillExist(const juce::PluginDescription&) override;
    bool canScanForPlugins() const override { return true; }
    bool isTrivialToScan() const override { return false; }
    juce::StringArray searchPathsForPlugins(const juce::FileSearchPath& directoriesToSearch,
                                            bool recursive,
                                            bool allowPluginsWhichRequireAsynchronousInstantiation = false) override;
    juce::FileSearchPath getDefaultLocationsToSearch() override;
    bool requiresUnblockedMessageThreadDuringCreation(const juce::PluginDescription&) const override { return false; }

    // FNV-1a, 32 bit, over the UTF-8 bytes of a CLAP plugin id.
    static std::uint32_t idHash(const char* clapId) noexcept;

protected:
    void createPluginInstance(const juce::PluginDescription&, double initialSampleRate,
                              int initialBufferSize, PluginCreationCallback) override;

private:
    void findAllTypesOnMainThread(juce::OwnedArray<juce::PluginDescription>& results,
                                  const juce::String& fileOrIdentifier);
};

} // namespace xleth::clap
