#include "audio/clap/ClapPluginFormat.h"
#include "audio/clap/ClapHost.h"
#include "audio/clap/ClapModule.h"
#include "audio/clap/ClapPluginInstance.h"

#include <map>
#include <string>
#include <vector>

namespace xleth::clap {

namespace {

juce::String featuresOf(const clap_plugin_descriptor_t* d, bool& isInstrument)
{
    isInstrument = false;
    juce::StringArray parts;
    if (d->features != nullptr)
        for (const char* const* f = d->features; *f != nullptr; ++f)
        {
            const auto feature = juce::String::fromUTF8(*f);
            if (feature.isEmpty())
                continue;
            if (feature == CLAP_PLUGIN_FEATURE_INSTRUMENT)
                isInstrument = true;
            parts.add(feature);
        }
    return parts.joinIntoString("|");
}

juce::String str(const char* s)
{
    return s != nullptr ? juce::String::fromUTF8(s) : juce::String();
}

// One description per descriptor (without channel counts).
juce::PluginDescription describe(const clap_plugin_descriptor_t* d, const juce::String& path, int typesInFile)
{
    juce::PluginDescription out;
    bool instrument = false;
    out.pluginFormatName   = ClapPluginFormat::kFormatName;
    out.fileOrIdentifier   = path;
    out.name               = str(d->name);
    out.descriptiveName    = str(d->description).isNotEmpty() ? str(d->description) : out.name;
    out.manufacturerName   = str(d->vendor);
    out.version            = str(d->version);
    out.category           = featuresOf(d, instrument);   // P4 taxonomy splits on '|'
    out.isInstrument       = instrument;
    const auto hash        = static_cast<int>(ClapPluginFormat::idHash(d->id));
    out.uniqueId           = hash;
    out.deprecatedUid      = hash;
    out.lastFileModTime    = juce::File(path).getLastModificationTime();
    out.lastInfoUpdateTime = juce::Time::getCurrentTime();
    out.hasSharedContainer = typesInFile > 1;
    out.hasARAExtension    = false;
    return out;
}

struct FindArgs
{
    ClapPluginFormat*                          format;
    juce::OwnedArray<juce::PluginDescription>* results;
    const juce::String*                        path;
};

} // namespace

std::uint32_t ClapPluginFormat::idHash(const char* clapId) noexcept
{
    std::uint32_t h = 2166136261u;
    if (clapId != nullptr)
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(clapId); *p != 0; ++p)
        {
            h ^= *p;
            h *= 16777619u;
        }
    return h;
}

void ClapPluginFormat::findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& results,
                                           const juce::String& fileOrIdentifier)
{
    if (!fileMightContainThisPluginType(fileOrIdentifier))
        return;

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        findAllTypesOnMainThread(results, fileOrIdentifier);
        return;
    }

    // init/deinit, plugin init and FreeLibrary all belong on the main thread.
    // Only marshal where a JUCE message loop actually runs (the scanner); the
    // engine worker never scans in-process and never pumps JUCE's queue.
    if (isUsingExternalMainThreadPump() || juce::MessageManager::getInstanceWithoutCreating() == nullptr)
    {
        hostLog("[ClapHost] findAllTypesForFile off the main thread without a message loop - %s not scanned",
                fileOrIdentifier.toRawUTF8());
        return;
    }
    FindArgs args{ this, &results, &fileOrIdentifier };
    juce::MessageManager::getInstance()->callFunctionOnMessageThread(
        [](void* p) -> void*
        {
            auto* a = static_cast<FindArgs*>(p);
            a->format->findAllTypesOnMainThread(*a->results, *a->path);
            return nullptr;
        },
        &args);
}

void ClapPluginFormat::findAllTypesOnMainThread(juce::OwnedArray<juce::PluginDescription>& results,
                                                const juce::String& fileOrIdentifier)
{
    const auto path = juce::File(fileOrIdentifier).getFullPathName();
    juce::String error;
    auto module = ClapModule::acquire(path, error);
    if (module == nullptr)
        return;   // logged by acquire(); the scanner reports no-types-found

    const auto* factory = module->pluginFactory();
    const std::uint32_t count = factory->get_plugin_count != nullptr ? factory->get_plugin_count(factory) : 0u;

    // Collect first so a hash collision can drop BOTH descriptors.
    std::vector<const clap_plugin_descriptor_t*> descriptors;
    std::map<std::uint32_t, int> hashCount;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto* d = factory->get_plugin_descriptor(factory, i);
        if (d == nullptr || d->id == nullptr || d->name == nullptr)
            continue;
        if (!clap_version_is_compatible(d->clap_version))
        {
            hostLog("[ClapHost] %s: descriptor \"%s\" has incompatible clap %u.%u.%u - skipped",
                    path.toRawUTF8(), d->id, d->clap_version.major, d->clap_version.minor,
                    d->clap_version.revision);
            continue;
        }
        descriptors.push_back(d);
        ++hashCount[idHash(d->id)];
    }

    for (const auto* d : descriptors)
    {
        const auto hash = idHash(d->id);
        if (hashCount[hash] > 1)
        {
            hostLog("[ClapHost] %s: FNV-1a-32 collision on id \"%s\" (uid %08x) inside one file - skipped",
                    path.toRawUTF8(), d->id, (unsigned)hash);
            continue;
        }

        auto desc = std::make_unique<juce::PluginDescription>(
            describe(d, path, static_cast<int>(descriptors.size())));

        // Create + init + audio ports + destroy: validates the plugin out of
        // process and fills the channel counts.
        juce::String createError;
        if (auto probe = ClapPluginInstance::create(module, d->id, *desc, 48000.0, 512, createError))
        {
            probe->fillInPluginDescription(*desc);
        }
        else
        {
            hostLog("[ClapHost] %s: \"%s\" could not be instantiated during scan (%s)",
                    path.toRawUTF8(), d->id, createError.toRawUTF8());
        }

        hostLog("[ClapHost] found \"%s\" by %s, id \"%s\" -> uid %08x, version \"%s\", features \"%s\", %d in / %d out%s",
                desc->name.toRawUTF8(), desc->manufacturerName.toRawUTF8(), d->id, (unsigned)hash,
                desc->version.toRawUTF8(), desc->category.toRawUTF8(),
                desc->numInputChannels, desc->numOutputChannels,
                desc->isInstrument ? " [instrument]" : "");
        results.add(desc.release());
    }
}

bool ClapPluginFormat::fileMightContainThisPluginType(const juce::String& fileOrIdentifier)
{
    return juce::File::createFileWithoutCheckingPath(fileOrIdentifier).hasFileExtension(".clap");
}

juce::String ClapPluginFormat::getNameOfPluginFromIdentifier(const juce::String& fileOrIdentifier)
{
    return juce::File::createFileWithoutCheckingPath(fileOrIdentifier).getFileNameWithoutExtension();
}

bool ClapPluginFormat::pluginNeedsRescanning(const juce::PluginDescription& desc)
{
    return juce::File(desc.fileOrIdentifier).getLastModificationTime() != desc.lastFileModTime;
}

bool ClapPluginFormat::doesPluginStillExist(const juce::PluginDescription& desc)
{
    return juce::File(desc.fileOrIdentifier).existsAsFile();
}

juce::StringArray ClapPluginFormat::searchPathsForPlugins(const juce::FileSearchPath& directoriesToSearch,
                                                          bool recursive, bool)
{
    juce::StringArray results;
    for (int i = 0; i < directoriesToSearch.getNumPaths(); ++i)
    {
        const juce::File dir(directoriesToSearch[i]);
        if (!dir.isDirectory())
            continue;
        for (const auto& f : dir.findChildFiles(juce::File::findFiles, recursive, "*.clap"))
            results.addIfNotAlreadyThere(f.getFullPathName(),
#ifdef _WIN32
                                         /*ignoreCase=*/true);
#else
                                         /*ignoreCase=*/false);
#endif
    }
    return results;
}

juce::FileSearchPath ClapPluginFormat::getDefaultLocationsToSearch()
{
    // clap/entry.h, "CLAP plugins standard search path", Windows:
    //   %COMMONPROGRAMFILES%\CLAP
    //   %LOCALAPPDATA%\Programs\Common\CLAP
    // "a CLAP host must query the environment for a CLAP_PATH variable, which
    // is a list of directories formatted in the same manner as the host OS
    // binary search path (... Path on Windows, separated by ';')".
    juce::FileSearchPath paths;
    auto addDir = [&paths](const juce::String& dir)
    {
        const auto trimmed = dir.trim().unquoted();
        if (trimmed.isNotEmpty() && juce::File::isAbsolutePath(trimmed))
            paths.addIfNotAlreadyThere(juce::File(trimmed));
    };

#ifdef _WIN32
    const auto common = juce::SystemStats::getEnvironmentVariable("COMMONPROGRAMFILES", {});
    if (common.isNotEmpty())
        addDir(juce::File(common).getChildFile("CLAP").getFullPathName());

    const auto local = juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA", {});
    if (local.isNotEmpty())
        addDir(juce::File(local).getChildFile("Programs").getChildFile("Common").getChildFile("CLAP").getFullPathName());

    const char* const separator = ";";
#else
    // clap/entry.h, Linux: ~/.clap, /usr/lib/clap; CLAP_PATH is ':'-separated.
    addDir(juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile(".clap").getFullPathName());
    addDir("/usr/lib/clap");
    const char* const separator = ":";
#endif

    juce::StringArray fromEnv;
    fromEnv.addTokens(juce::SystemStats::getEnvironmentVariable("CLAP_PATH", {}), separator, "\"");
    for (const auto& d : fromEnv)
        addDir(d);

    return paths;
}

void ClapPluginFormat::createPluginInstance(const juce::PluginDescription& desc, double initialSampleRate,
                                            int initialBufferSize, PluginCreationCallback callback)
{
    // JUCE guarantees the message thread here.
    juce::String error;
    auto module = ClapModule::acquire(desc.fileOrIdentifier, error);
    if (module == nullptr)
    {
        callback(nullptr, "CLAP: " + error);
        return;
    }

    const auto* factory = module->pluginFactory();
    const std::uint32_t count = factory->get_plugin_count != nullptr ? factory->get_plugin_count(factory) : 0u;
    const auto wanted = static_cast<std::uint32_t>(desc.uniqueId);

    const clap_plugin_descriptor_t* match = nullptr;
    int matches = 0;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const auto* d = factory->get_plugin_descriptor(factory, i);
        if (d == nullptr || d->id == nullptr || idHash(d->id) != wanted)
            continue;
        if (match == nullptr)
            match = d;
        ++matches;
    }

    if (match == nullptr)
    {
        callback(nullptr, juce::String::formatted("CLAP: no plugin with uid %08x in ", (unsigned)wanted)
                          + desc.fileOrIdentifier);
        return;
    }
    if (matches > 1)
    {
        hostLog("[ClapHost] %s: %d descriptors hash to uid %08x - refusing to guess",
                desc.fileOrIdentifier.toRawUTF8(), matches, (unsigned)wanted);
        callback(nullptr, juce::String::formatted("CLAP: uid %08x is ambiguous in this file", (unsigned)wanted));
        return;
    }

    // Refresh the description from the descriptor (a project may carry an old one).
    auto fresh = describe(match, desc.fileOrIdentifier, static_cast<int>(count));
    hostLog("[ClapHost] creating \"%s\" (id \"%s\", uid %08x) at %.1f Hz / %d",
            fresh.name.toRawUTF8(), match->id, (unsigned)wanted, initialSampleRate, initialBufferSize);

    auto instance = ClapPluginInstance::create(std::move(module), match->id, fresh,
                                               initialSampleRate, initialBufferSize, error);
    if (instance == nullptr)
    {
        callback(nullptr, "CLAP: " + error);
        return;
    }
    callback(std::move(instance), {});
}

} // namespace xleth::clap
