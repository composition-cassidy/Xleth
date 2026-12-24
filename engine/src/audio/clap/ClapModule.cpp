#include "audio/clap/ClapModule.h"
#include "audio/clap/ClapHost.h"

#include <juce_events/juce_events.h>

#include <map>
#include <mutex>
#include <vector>

#ifdef _WIN32
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#else
 #include <dlfcn.h>
#endif

namespace xleth::clap {

namespace {

// key (lower-cased full path) → live module. Main thread only.
std::map<juce::String, std::weak_ptr<ClapModule>>& registry()
{
    static std::map<juce::String, std::weak_ptr<ClapModule>> r;
    return r;
}

// Releases whose last owner died off the main thread. Any thread may push.
std::mutex               g_deferredMutex;
std::vector<ClapModule*> g_deferred;

juce::String keyFor(const juce::String& path)
{
    const auto full = juce::File::createFileWithoutCheckingPath(path).getFullPathName();
#ifdef _WIN32
    return full.toLowerCase();   // case-insensitive file system
#else
    return full;
#endif
}

} // namespace

std::shared_ptr<ClapModule> ClapModule::acquire(const juce::String& path, juce::String& error)
{
    XLETH_CLAP_EXPECT_MAIN("ClapModule::acquire");

    const auto key = keyFor(path);
    auto& reg = registry();
    if (auto it = reg.find(key); it != reg.end())
        if (auto live = it->second.lock())
            return live;

    std::unique_ptr<ClapModule> m(new ClapModule());
    m->path_ = juce::File::createFileWithoutCheckingPath(path).getFullPathName();
    m->key_  = key;

#ifdef _WIN32
    // LOAD_WITH_ALTERED_SEARCH_PATH: the DLL's own dependencies are looked up
    // next to it first (plugins commonly ship sibling DLLs).
    HMODULE h = ::LoadLibraryExW(m->path_.toWideCharPointer(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (h == nullptr)
    {
        error = "LoadLibrary failed (Win32 error " + juce::String((int)::GetLastError()) + ")";
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        return nullptr;
    }
    m->handle_ = h;

    auto* entry = reinterpret_cast<const clap_plugin_entry_t*>(::GetProcAddress(h, "clap_entry"));
#else
    // RTLD_LOCAL: two plugins carrying different builds of one library must not
    // resolve into each other.
    void* h = ::dlopen(m->path_.toRawUTF8(), RTLD_NOW | RTLD_LOCAL);
    if (h == nullptr)
    {
        const char* why = ::dlerror();
        error = "dlopen failed (" + juce::String::fromUTF8(why != nullptr ? why : "unknown error") + ")";
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        return nullptr;
    }
    m->handle_ = h;

    auto* entry = static_cast<const clap_plugin_entry_t*>(::dlsym(h, "clap_entry"));
#endif
    if (entry == nullptr)
    {
        error = "no clap_entry export";
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        return nullptr;   // ~ClapModule frees the library
    }
    if (!clap_version_is_compatible(entry->clap_version)
        || entry->init == nullptr || entry->deinit == nullptr || entry->get_factory == nullptr)
    {
        error = juce::String::formatted("incompatible clap_entry (clap %u.%u.%u)",
                                        entry->clap_version.major, entry->clap_version.minor,
                                        entry->clap_version.revision);
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        return nullptr;
    }
    m->entry_ = entry;

    // entry.h: the path of the DSO, UTF-8. A crash in here takes the process
    // down in the scanner (recorded as `crash`) and is SEH-caught in the engine.
    if (!entry->init(m->path_.toRawUTF8()))
    {
        error = "clap_entry.init returned false";
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        m->entry_ = nullptr;   // init failed → deinit must not be called
        return nullptr;
    }
    m->initialised_ = true;

    m->factory_ = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (m->factory_ == nullptr)
    {
        error = "no clap.plugin-factory";
        hostLog("[ClapHost] %s: %s", m->path_.toRawUTF8(), error.toRawUTF8());
        return nullptr;
    }

    hostLog("[ClapHost] loaded %s (clap %u.%u.%u)", m->path_.toRawUTF8(),
            entry->clap_version.major, entry->clap_version.minor, entry->clap_version.revision);

    std::shared_ptr<ClapModule> shared(m.release(), &ClapModule::release);
    reg[key] = shared;
    return shared;
}

void ClapModule::release(ClapModule* m)
{
    if (m == nullptr)
        return;
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        delete m;
        return;
    }
    // Not on the main thread: deinit()/FreeLibrary must wait for the main tick.
    std::lock_guard<std::mutex> lock(g_deferredMutex);
    g_deferred.push_back(m);
}

void ClapModule::drainDeferredReleases()
{
    std::vector<ClapModule*> pending;
    {
        std::lock_guard<std::mutex> lock(g_deferredMutex);
        if (g_deferred.empty())
            return;
        pending.swap(g_deferred);
    }
    for (auto* m : pending)
        delete m;
}

ClapModule::~ClapModule()
{
    // Main thread (release() guarantees it for registered modules; a module
    // that failed inside acquire() is destroyed there, also on the main thread).
    auto& reg = registry();
    if (key_.isNotEmpty())
        if (auto it = reg.find(key_); it != reg.end() && it->second.expired())
            reg.erase(it);

    if (initialised_ && entry_ != nullptr)
        entry_->deinit();
    if (handle_ != nullptr)
    {
#ifdef _WIN32
        ::FreeLibrary(static_cast<HMODULE>(handle_));
#else
        ::dlclose(handle_);
#endif
        if (initialised_)
            hostLog("[ClapHost] unloaded %s", path_.toRawUTF8());
    }
}

} // namespace xleth::clap
