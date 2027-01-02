#include "project/ProjectManager.h"
#include "project/SourceKey.h"
#include "model/LensRoam.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifdef XLETH_HAS_DECODER
#include "VideoDecoder.h"
#include "ProxyTranscoder.h"
#include "audio/SourcePlayer.h"
#endif

namespace fs = std::filesystem;
using json   = nlohmann::json;

static constexpr const char* XLETH_VERSION = "0.1.0";

namespace {

fs::path utf8FilesystemPath(const std::string& path)
{
#ifdef _WIN32
    std::u8string utf8;
    utf8.reserve(path.size());
    for (const unsigned char ch : path)
        utf8.push_back(static_cast<char8_t>(ch));
    return fs::path(utf8);
#else
    return fs::path(path);
#endif
}

bool fileExistsUtf8(const std::string& path)
{
    std::error_code ec;
    const bool exists = fs::exists(utf8FilesystemPath(path), ec);
    return exists && !ec;
}

std::string filenameFromUtf8Path(const std::string& path)
{
    const auto pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

// True for "C:\...", "C:/...", "\\server\share", or POSIX "/abs". A path that is
// none of these is treated as relative-to-project.
bool isAbsolutePath(const std::string& path)
{
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) &&
        path[1] == ':')
        return true;                              // Windows drive path
    if (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') &&
        (path[1] == '\\' || path[1] == '/'))
        return true;                              // UNC \\server\share
    if (!path.empty() && (path[0] == '/' || path[0] == '\\'))
        return true;                              // POSIX root
    return false;
}

std::string utf8FromPath(const fs::path& path)
{
    const auto u8 = path.u8string();
    return std::string(u8.begin(), u8.end());
}

constexpr const char* kUnsavedPrefix = "xleth-unsaved-";
constexpr std::size_t kUnsavedIdLength = 32;

#ifdef _WIN32
// A process owns its unsaved folders by holding a mutex named after each one.
// Windows drops it when the process ends, also in a crash.
std::wstring ownerMutexName(const fs::path& dir) { return L"Global\\" + dir.filename().wstring(); }

// Never closed: the folder is ours for as long as this process runs.
void claimUnsavedDir(const fs::path& dir) { CreateMutexW(nullptr, FALSE, ownerMutexName(dir).c_str()); }

bool isUnsavedDirOwned(const fs::path& dir)
{
    if (HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, ownerMutexName(dir).c_str())) {
        CloseHandle(h);
        return true;
    }
    return GetLastError() != ERROR_FILE_NOT_FOUND;   // in doubt, somebody owns it
}

bool isLink(const fs::path& path)   // symlinks and junctions
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}
#else
void claimUnsavedDir(const fs::path&) {}
bool isUnsavedDirOwned(const fs::path&) { return true; }   // no owner check here: delete nothing
bool isLink(const fs::path&) { return true; }
#endif

bool isUnsavedDirName(const std::string& name)
{
    const std::size_t prefix = std::char_traits<char>::length(kUnsavedPrefix);
    return name.size() == prefix + kUnsavedIdLength && name.compare(0, prefix, kUnsavedPrefix) == 0
        && name.find_first_not_of("0123456789abcdef", prefix) == std::string::npos;
}

// The last time anything in `dir` was written: work deep inside does not touch
// the folder's own time. Empty if the folder cannot be read.
std::optional<fs::file_time_type> lastWriteInside(const fs::path& dir)
{
    std::error_code ec;
    auto newest = fs::last_write_time(dir, ec);
    if (ec) return std::nullopt;
    fs::recursive_directory_iterator it(dir, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code timeEc;
        const auto time = it->last_write_time(timeEc);
        if (!timeEc) newest = std::max(newest, time);
    }
    if (ec) return std::nullopt;
    return newest;
}

std::string newUnsavedDir()
{
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    if (ec) base = fs::current_path(ec);
    std::random_device rng;
    std::ostringstream name;
    name << kUnsavedPrefix << std::hex << std::setfill('0');
    for (int i = 0; i < 4; ++i) name << std::setw(8) << rng();
    claimUnsavedDir(base / name.str());
    return utf8FromPath(base / name.str());
}

// Windows writes file data later than the rename that puts it in place, so a power
// cut could leave a complete-looking project.json full of zeros.
void flushToDisk([[maybe_unused]] const fs::path& file)
{
#ifdef _WIN32
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool ok = h != INVALID_HANDLE_VALUE && FlushFileBuffers(h);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) throw std::runtime_error("cannot flush " + utf8FromPath(file));
#endif
}

// Writes the new project.json beside the old one and then swaps it in, so a save
// that fails or is cut off leaves the old file whole. The old file is kept as
// project.json.bak. Throws when the save did not happen.
void replaceProjectFile(const fs::path& target, const std::string& text)
{
    fs::path temp = target, backup = target;
    temp   += ".tmp";
    backup += ".bak";
    std::error_code ec;
    try {
        std::ofstream f(temp);
        f << text;
        f.close();
        if (!f) throw std::runtime_error("cannot write " + utf8FromPath(temp) + " (folder not writable or disk full?)");
        flushToDisk(temp);

        if (fs::exists(target)) {
            fs::copy_file(target, backup, fs::copy_options::overwrite_existing, ec);
            if (ec) {   // half a backup is worse than none, and no reason to refuse the save
                std::cerr << "[Project] could not keep a backup: " << ec.message() << "\n";
                fs::remove(backup, ec);
            }
        }

        // A virus scanner or sync tool can hold a file it has just seen change.
        for (int attempt = 0; ; ++attempt) {
            fs::rename(temp, target, ec);
            if (!ec) return;
            if (attempt == 4) throw std::runtime_error("cannot replace " + utf8FromPath(target) + ": " + ec.message());
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    } catch (...) {
        fs::remove(temp, ec);
        throw;
    }
}

// "<region id>.v2.h264.mov" or "<region id>.v2.mxf" (ProxyTranscoder::getRegionProxyPath),
// or the same without the version (project/SourceKey.h).
bool isRegionProxyName(const std::string& name)
{
    const auto end = name.find_first_not_of("0123456789");
    if (end == 0 || end == std::string::npos) return false;
    std::string rest = name.substr(end);
    const std::string tag = xleth::project::kRegionProxyTag;
    if (rest.rfind(tag, 0) == 0) rest.erase(0, tag.size());
    return rest == ".h264.mov" || rest == ".mxf";
}

} // namespace

// ─── Unsaved projects ─────────────────────────────────────────────────────────

ProjectManager::ProjectManager() : unsavedDir_(newUnsavedDir()) {}

ProjectManager::~ProjectManager()
{
    closedUnsavedDirs_.push_back(unsavedDir_);
    deleteClosedUnsavedDirs();
}

void ProjectManager::closeUnsavedDir()
{
    closedUnsavedDirs_.push_back(unsavedDir_);
    unsavedDir_ = newUnsavedDir();
}

void ProjectManager::deleteClosedUnsavedDirs()
{
    std::vector<std::string> stillInUse;
    for (const std::string& dir : closedUnsavedDirs_) {
        std::error_code ec;
        fs::remove_all(utf8FilesystemPath(dir), ec);
        if (!ec) continue;
        std::cerr << "[Project] unsaved project folder still in use, will retry: " << dir << "\n";
        stillInUse.push_back(dir);
    }
    closedUnsavedDirs_ = std::move(stillInUse);
}

void ProjectManager::deleteAbandonedUnsavedDirs() noexcept
{
    try {
        std::error_code ec;
        const fs::path temp = fs::temp_directory_path(ec);
        if (ec) return;
        const auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24 * 7);
        std::vector<fs::path> abandoned;
        for (fs::directory_iterator it(temp, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& dir = it->path();
            std::error_code dirEc;
            if (!isUnsavedDirName(utf8FromPath(dir.filename())) || isLink(dir)
                    || !it->is_directory(dirEc) || isUnsavedDirOwned(dir))
                continue;
            const auto lastWrite = lastWriteInside(dir);
            if (lastWrite && *lastWrite < cutoff) abandoned.push_back(dir);
        }
        for (const fs::path& dir : abandoned) {
            std::error_code dirEc;
            fs::remove_all(dir, dirEc);   // removes a link inside, not what it points to
            std::cout << "[Project] " << (dirEc ? "could not delete" : "deleted")
                      << " an old unsaved project folder: " << utf8FromPath(dir) << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "[Project] cleaning up old unsaved projects failed: " << e.what() << "\n";
    }
}

// Where a file of the unsaved project lives once it is saved. Any other path is
// returned as it is.
std::string ProjectManager::savedPathFor(const std::string& path) const
{
    const std::size_t n = unsavedDir_.size();
    if (projectDir_.empty() || path.size() <= n + 1 || path.compare(0, n, unsavedDir_) != 0
            || (path[n] != '/' && path[n] != '\\'))
        return path;
    return utf8FromPath(utf8FilesystemPath(projectDir_) / utf8FilesystemPath(path.substr(n + 1)));
}

// First save: copy everything in the temp folder into the project folder. A
// proxy that cannot be copied is rebuilt later; anything else fails the save.
bool ProjectManager::copyUnsavedFiles() const
{
    const fs::path from = utf8FilesystemPath(unsavedDir_);
    const fs::path to   = utf8FilesystemPath(projectDir_);
    std::error_code ec;
    if (!fs::exists(from, ec)) return !ec;

    fs::recursive_directory_iterator it(from, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        std::error_code fileEc;
        if (!it->is_regular_file(fileEc) || it->path().extension() == ".tmp") continue;
        const fs::path rel    = it->path().lexically_relative(from);
        const fs::path target = to / rel;
        fs::create_directories(target.parent_path(), fileEc);
        fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, fileEc);
        const bool copied = !fileEc
            && fs::file_size(target, fileEc) == fs::file_size(it->path(), fileEc) && !fileEc;
        if (copied) continue;
        std::cerr << "[Project] could not copy " << utf8FromPath(rel) << " into the project folder\n";
        if (*rel.begin() != "proxies") return false;
        fs::remove(target, fileEc);   // a half-written proxy would be taken for a good one
    }
    return !ec;
}

// Region proxies are named by region id alone. One already in the chosen folder
// belongs to the project that was saved there before, and shows its video.
void ProjectManager::removeForeignRegionProxies() const
{
    const fs::path ours = utf8FilesystemPath(unsavedDir_) / "proxies";
    std::vector<fs::path> foreign;
    std::error_code ec;
    for (fs::directory_iterator it(utf8FilesystemPath(getProxiesDir()), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code existsEc;
        const fs::path name = it->path().filename();
        if (isRegionProxyName(utf8FromPath(name)) && !fs::exists(ours / name, existsEc))
            foreign.push_back(it->path());
    }
    for (const fs::path& file : foreign) fs::remove(file, ec);
}

void ProjectManager::relocateUnsavedPaths(Timeline& timeline) const
{
    const auto move = [this](std::string& path) {
        const std::string saved = savedPathFor(path);
        if (saved != path && fileExistsUtf8(saved)) path = saved;
    };
    for (const SourceMedia* s : timeline.getAllSources()) {
        SourceMedia* src = timeline.getSourceMutable(s->id);
        if (!src) continue;
        move(src->proxyPath);
        move(src->posterPath);
        move(src->previewProxyPath);
        for (auto& [bucket, path] : src->thumbnailPaths) move(path);
    }
    for (SampleRegion* region : timeline.getAllRegionsMutable()) {
        if (!region) continue;
        move(region->audioFilePath);
        move(region->swappedAudioPath);
        move(region->swappedVideoPath);
        move(region->proxyPath);
        for (SampleSlot& slot : region->slots) move(slot.audioFilePath);
    }
}

// ─── Helpers ──────────────────────────────────────────────────────────────────

std::string ProjectManager::currentTimestamp() {
    auto now   = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm_buf{};
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_buf, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

std::string ProjectManager::projectFilePath() const {
    return (fs::path(projectDir_) / "project.json").string();
}

void ProjectManager::ensureDirectories() {
    fs::create_directories(projectDir_);
    fs::create_directories(getProxiesDir());
    fs::create_directories(getExportsDir());
    fs::create_directories(getSwappedDir());
    fs::create_directories(getSlotsDir());
    fs::create_directories(getAudioCacheDir());
}

// ─── Directory Accessors ──────────────────────────────────────────────────────

std::string ProjectManager::getProjectDir()  const { return projectDir_; }

std::string ProjectManager::getProjectName() const { return projectName_; }

std::string ProjectManager::getProxiesDir()  const {
    return (fs::path(filesDir()) / "proxies").string();
}

std::string ProjectManager::getExportsDir()  const {
    return (fs::path(filesDir()) / "exports").string();
}

std::string ProjectManager::getSwappedDir()  const {
    return (fs::path(filesDir()) / "swapped").string();
}

std::string ProjectManager::getMediaDir()    const {
    return (fs::path(filesDir()) / "media").string();
}

std::string ProjectManager::getSlotsDir()    const {
    return (fs::path(filesDir()) / "slots").string();
}

std::string ProjectManager::getAudioCacheDir() const {
    // Empty when no project directory is set, which the bake cache reads as
    // "memory only" — an untitled project has nowhere to write yet.
    if (projectDir_.empty()) return {};
    return (fs::path(projectDir_) / "cache" / "audio").string();
}

// ─── createProject ────────────────────────────────────────────────────────────

bool ProjectManager::createProject(const std::string& projectDir,
                                   const std::string& projectName,
                                   int videoWidth, int videoHeight,
                                   double videoFps, const std::string& aspectRatio,
                                   int globalStretchMethod) {
    std::cout << "[Project] Creating project '" << projectName
              << "' at: " << projectDir << "\n";

    projectDir_  = projectDir;
    projectName_ = projectName;
    createdAt_   = currentTimestamp();
    videoWidth_  = videoWidth;
    videoHeight_ = videoHeight;
    videoFps_    = videoFps;
    aspectRatio_ = aspectRatio;

    try {
        ensureDirectories();
    } catch (const std::exception& e) {
        std::cerr << "[Project] ERROR creating directories: " << e.what() << "\n";
        return false;
    }

    Timeline emptyTimeline;
    emptyTimeline.setGlobalStretchMethod(globalStretchMethod);
    if (!saveProject(emptyTimeline)) {
        std::cerr << "[Project] ERROR writing initial project.json\n";
        return false;
    }

    std::cout << "[Project] Created project structure: proxies/ exports/ swapped/\n";
    return true;
}

// ─── saveProject ──────────────────────────────────────────────────────────────

bool ProjectManager::saveProject(const Timeline& timeline,
                                  const nlohmann::json& effectChains,
                                  const nlohmann::json& masterEffectChain,
                                  float masterVolume,
                                  const nlohmann::json& sandboxWorkspace,
                                  const nlohmann::json& motionViewState) {
    // NOTE (Prompt 11): Preview performance settings (previewResolutionScale,
    // previewEffectsBypass) are workstation-local by design and persisted via
    // the Electron settings store (xleth-settings.json), NOT in project.json.
    // This keeps project files portable across machines with different GPUs.
    if (projectDir_.empty()) {
        std::cerr << "[Project] ERROR saveProject: no project directory set"
                     " (call createProject or loadProject first)\n";
        return false;
    }

    // Collect unique custom label names from all regions
    std::vector<std::string> customLabels;
    for (const SampleRegion* region : timeline.getAllRegions()) {
        if (region->label == SampleLabel::Custom && !region->customLabelName.empty()) {
            if (std::find(customLabels.begin(), customLabels.end(),
                          region->customLabelName) == customLabels.end()) {
                customLabels.push_back(region->customLabelName);
            }
        }
    }

    // Delegate array serialization to Timeline's own serializer
    json tl = timeline.toJSON();

    json j;
    j["xleth_version"]  = XLETH_VERSION;
    j["schema_version"] = XLETH_PROJECT_SCHEMA_VERSION;
    j["project_name"]   = projectName_;
    j["created_at"]     = createdAt_.empty() ? currentTimestamp() : createdAt_;
    j["modified_at"]    = currentTimestamp();
    j["bpm"]            = timeline.getBPM();
    j["sample_rate"]    = timeline.getSampleRate();
    j["time_signature"] = json::array({timeline.getTimeSigNum(), timeline.getTimeSigDen()});
    j["sources"]        = tl.value("sources", json::array());
    j["regions"]        = tl.value("regions", json::array());
    j["tracks"]         = tl.value("tracks",  json::array());
    j["clips"]          = tl.value("clips",   json::array());
    j["patterns"]       = tl.value("patterns",      json::array());
    j["patternBlocks"]  = tl.value("patternBlocks", json::array());
    // Automation clips. project.json is a hand-copied key WHITELIST, so a key
    // Timeline::toJSON writes but this function does not name is silently
    // dropped on save. Four keys, always written.
    j["automationLanes"]      = tl.value("automationLanes", json::array());
    j["automationClips"]      = tl.value("automationClips", json::array());
    j["automationEnvelopes"]  = tl.value("automationEnvelopes", json::array());
    j["automationBaseValues"] = tl.value("automationBaseValues", json::array());
    j["gridLayout"]     = tl.value("gridLayout", json::object());
    j["trackLayout"]    = tl.value("trackLayout", json::object());
    j["declickMs"]      = tl.value("declickMs", 0.0);
    j["globalStretchMethod"] = tl.value("globalStretchMethod", 1);
    // Project-wide motion blur. Whitelisted here AND below: ProjectManager
    // hand-copies keys, so a key missing from either list is silently lost.
    j["motionBlur"]     = tl.value("motionBlur", json::object());
    // Loop region and Tempo lock. Same rule: whitelisted here AND below.
    j["loopRegion"]     = tl.at("loopRegion");
    j["tempoLocked"]    = tl.at("tempoLocked");
    // Master Color Grade. Same rule: whitelisted here AND below. Written only
    // when the timeline wrote one (it omits a default grade).
    if (tl.contains("masterColorGrade")) j["masterColorGrade"] = tl.at("masterColorGrade");
    // Master video channel. Whitelisted here AND below, like the grade.
    if (tl.contains("masterFx")) j["masterFx"] = tl.at("masterFx");
    j["custom_labels"]  = customLabels;
    // Master fader gain. Always written (unlike the master effect chain, which is
    // omitted when empty) so loading a project always restores a definite value
    // instead of inheriting the previously-open project's master level.
    j["masterVolume"]   = masterVolume;
    j["video_width"]    = videoWidth_;
    j["video_height"]   = videoHeight_;
    j["video_fps"]      = videoFps_;
    j["aspect_ratio"]   = aspectRatio_;

    // Effect chains — only written when non-empty (keeps project files clean)
    if (effectChains.is_object() && !effectChains.empty())
        j["effectChains"] = effectChains;
    if (masterEffectChain.is_object() && !masterEffectChain.is_null()
            && masterEffectChain.contains("nodes")
            && !masterEffectChain["nodes"].empty())
        j["masterEffectChain"] = masterEffectChain;

    // Sample Sandbox workspace (schema v7). Same "only when non-empty" rule as
    // the effect chains: a project that never opened the Sandbox gets no key,
    // so its file does not grow an empty object it will never read back.
    if (sandboxWorkspace.is_object()
            && sandboxWorkspace.contains("layers")
            && sandboxWorkspace["layers"].is_array()
            && !sandboxWorkspace["layers"].empty())
        j["sandboxWorkspace"] = sandboxWorkspace;

    // Motion view UI state (schema v9). Whitelisted here AND in loadProject.
    // Opaque to the engine; written only when it is a non-empty object, so a
    // project that never opened Motion view gets no key.
    if (motionViewState.is_object() && !motionViewState.empty())
        j["motionView"] = motionViewState;

    // After a first save, undo can bring back a path into the temp folder, which
    // is deleted when the project closes. The file must only name the saved copy.
    const std::function<void(json&)> useSavedPaths = [&](json& v) {
        if (v.is_string()) {
            const std::string& stored = v.get_ref<const std::string&>();
            if (std::string saved = savedPathFor(stored); saved != stored) v = std::move(saved);
        } else if (v.is_structured()) {
            for (json& child : v) useSavedPaths(child);
        }
    };
    if (fileExistsUtf8(unsavedDir_)) useSavedPaths(j);

    const std::string path = projectFilePath();
    try {
        replaceProjectFile(path, j.dump(4));
    } catch (const std::exception& e) {
        lastSaveError_ = e.what();
        std::cerr << "[Project] ERROR saveProject: " << e.what() << "\n";
        return false;
    }

    std::cout << "[Project] Saved '" << projectName_ << "' → " << path
              << " (" << timeline.getAllSources().size() << " sources, "
              << timeline.getAllRegions().size() << " regions, "
              << timeline.getAllTracks().size()  << " tracks, "
              << timeline.getAllClips().size()   << " clips)\n";
    return true;
}

// ─── saveProjectAs ────────────────────────────────────────────────────────────

bool ProjectManager::saveProjectAs(const std::string& newProjectDir,
                                   const std::string& newProjectName,
                                   const Timeline& timeline,
                                   const nlohmann::json& effectChains,
                                   const nlohmann::json& masterEffectChain,
                                   float masterVolume,
                                   const nlohmann::json& sandboxWorkspace,
                                   const nlohmann::json& motionViewState) {
    if (newProjectDir.empty()) {
        std::cerr << "[Project] ERROR saveProjectAs: empty directory\n";
        return false;
    }

    std::cout << "[Project] Save As '" << newProjectName
              << "' → " << newProjectDir << "\n";

    const std::string dirBefore  = projectDir_;
    const std::string nameBefore = projectName_;
    const bool        firstSave  = dirBefore.empty();
    projectDir_  = newProjectDir;
    projectName_ = newProjectName;
    if (createdAt_.empty())
        createdAt_ = currentTimestamp();

    bool ok = false;
    try {
        ensureDirectories();
        ok = (!firstSave || copyUnsavedFiles())
          && saveProject(timeline, effectChains, masterEffectChain, masterVolume, sandboxWorkspace,
                         motionViewState);
    } catch (const std::exception& e) {
        std::cerr << "[Project] ERROR saveProjectAs: " << e.what() << "\n";
    }
    if (!ok) {
        projectDir_  = dirBefore;
        projectName_ = nameBefore;
        return false;
    }
    if (firstSave) removeForeignRegionProxies();
    return true;
}

bool ProjectManager::hasProjectDir() const {
    return !projectDir_.empty();
}

void ProjectManager::resetToBlank() {
    std::cout << "[Project] Reset to blank (was '"
              << projectName_ << "' at '" << projectDir_ << "')\n";
    projectDir_.clear();
    closeUnsavedDir();
    projectName_.clear();
    createdAt_.clear();
    loadedEffectChains_      = nlohmann::json::object();
    loadedMasterEffectChain_ = nlohmann::json();
    loadedMasterVolume_      = 1.0f;
    loadedSandboxWorkspace_  = nlohmann::json::object();
    loadedMotionViewState_   = nlohmann::json();
    videoWidth_  = 1920;
    videoHeight_ = 1080;
    videoFps_    = 30.0;
    aspectRatio_ = "16:9";
}

// ─── loadProject ──────────────────────────────────────────────────────────────

std::optional<Timeline> ProjectManager::loadProject(const std::string& projectDir) {
    std::cout << "[Project] Loading project from: " << projectDir << "\n";

    // Reset so stale data from a previous load is never returned on failure.
    loadedEffectChains_      = nlohmann::json::object();
    loadedMasterEffectChain_ = nlohmann::json();
    loadedMasterVolume_      = 1.0f;
    loadedMotionViewState_   = nlohmann::json();

    // A load that fails must leave this ProjectManager describing the project that
    // is STILL OPEN. It used to overwrite projectDir_ first and only then check
    // that project.json existed, so a failed open left the manager pointing at the
    // bad folder while the timeline was still the old project's — later saves,
    // Clean up and purge-on-close would then act on the wrong folder. It also
    // created the whole folder tree for a path that was never a project.
    struct Identity {
        std::string dir, name, createdAt, aspect;
        int         width, height, schema;
        double      fps;
    };
    const Identity before{ projectDir_, projectName_, createdAt_, aspectRatio_,
                           videoWidth_, videoHeight_, loadedSchemaVersion_, videoFps_ };
    struct Rollback {
        ProjectManager*  self;
        const Identity&  id;
        bool             committed = false;
        ~Rollback() {
            if (committed) return;
            self->projectDir_          = id.dir;
            self->projectName_         = id.name;
            self->createdAt_           = id.createdAt;
            self->aspectRatio_         = id.aspect;
            self->videoWidth_          = id.width;
            self->videoHeight_         = id.height;
            self->videoFps_            = id.fps;
            self->loadedSchemaVersion_ = id.schema;
        }
    } rollback{ this, before };

    projectDir_ = projectDir;                    // projectFilePath() reads it
    const std::string path = projectFilePath();

    if (!fs::exists(path)) {
        std::cerr << "[Project] ERROR loadProject: project.json not found: "
                  << path << "\n";
        return std::nullopt;
    }
    // Only a folder that really holds a project gets its (possibly newer) subfolders.
    ensureDirectories();

    json j;
    try {
        std::ifstream f(path);
        if (!f.is_open()) {
            std::cerr << "[Project] ERROR loadProject: cannot open: " << path << "\n";
            return std::nullopt;
        }
        f >> j;
    } catch (const std::exception& e) {
        std::cerr << "[Project] ERROR loadProject: JSON parse error: "
                  << e.what() << "\n";
        return std::nullopt;
    }

    projectName_ = j.value("project_name", "Untitled");
    createdAt_   = j.value("created_at", "");
    // Frame buffers are width * height * 4 bytes in int arithmetic.
    videoWidth_  = std::clamp(j.value("video_width", 1920), 2, 16384);
    videoHeight_ = std::clamp(j.value("video_height", 1080), 2, 16384);
    videoFps_    = std::clamp(j.value("video_fps", 30.0), 1.0, 1000.0);
    aspectRatio_ = j.value("aspect_ratio", std::string("16:9"));

    // Schema version. Absent ⇒ 1 (pre-slot, single-sample sampler): every
    // region's per-sample state is migrated into slot 0 by
    // from_json(SampleRegion) and the project re-saves at the current version.
    loadedSchemaVersion_ = j.value("schema_version", 1);
    if (loadedSchemaVersion_ > XLETH_PROJECT_SCHEMA_VERSION) {
        std::cerr << "[Project] WARNING loadProject: project schema v"
                  << loadedSchemaVersion_ << " is newer than this build (v"
                  << XLETH_PROJECT_SCHEMA_VERSION
                  << ") — unknown fields will be dropped on save\n";
    } else if (loadedSchemaVersion_ < XLETH_PROJECT_SCHEMA_VERSION) {
        std::cout << "[Project] migrating project schema v" << loadedSchemaVersion_
                  << " → v" << XLETH_PROJECT_SCHEMA_VERSION << "\n";
    }

    // Translate project.json keys → the format Timeline::fromJSON expects
    json tl;
    tl["bpm"]        = j.value("bpm", 140.0);
    tl["sampleRate"] = j.value("sample_rate", 44100.0);

    if (j.contains("time_signature") &&
        j["time_signature"].is_array() &&
        j["time_signature"].size() >= 2) {
        tl["timeSigNum"] = j["time_signature"][0].get<int>();
        tl["timeSigDen"] = j["time_signature"][1].get<int>();
    } else {
        tl["timeSigNum"] = 4;
        tl["timeSigDen"] = 4;
    }

    tl["sources"]       = j.value("sources", json::array());
    tl["regions"]       = j.value("regions", json::array());
    tl["tracks"]        = j.value("tracks",  json::array());
    tl["clips"]         = j.value("clips",   json::array());
    tl["patterns"]      = j.value("patterns",      json::array());
    tl["patternBlocks"] = j.value("patternBlocks", json::array());
    tl["automationLanes"]      = j.value("automationLanes", json::array());
    tl["automationClips"]      = j.value("automationClips", json::array());
    tl["automationEnvelopes"]  = j.value("automationEnvelopes", json::array());
    tl["automationBaseValues"] = j.value("automationBaseValues", json::array());
    if (j.contains("gridLayout")) tl["gridLayout"] = j["gridLayout"];
    if (j.contains("trackLayout")) tl["trackLayout"] = j["trackLayout"];
    tl["declickMs"] = j.value("declickMs", 0.0);
    tl["globalStretchMethod"] = j.value("globalStretchMethod", 1);
    if (j.contains("motionBlur")) tl["motionBlur"] = j["motionBlur"];
    // Missing (every project before they were saved) = the defaults.
    if (j.contains("loopRegion") && j["loopRegion"].is_object()) tl["loopRegion"] = j["loopRegion"];
    if (j.contains("tempoLocked") && j["tempoLocked"].is_boolean()) tl["tempoLocked"] = j["tempoLocked"];
    if (j.contains("masterColorGrade")) tl["masterColorGrade"] = j.at("masterColorGrade");
    if (j.contains("masterFx")) tl["masterFx"] = j.at("masterFx");

    // Compute nextId = max(all entity ids) + 1 so the timeline counter is correct
    int maxId = 0;
    // Automation lanes/clips/envelopes draw on the SAME id space as everything
    // else, so they must be in this scan or a reloaded project would mint
    // colliding ids on the next add.
    for (const auto& arr : { tl["sources"], tl["regions"], tl["tracks"], tl["clips"],
                              tl["patterns"], tl["patternBlocks"],
                              tl["automationLanes"], tl["automationClips"],
                              tl["automationEnvelopes"] }) {
        for (const auto& item : arr) {
            if (item.contains("id"))
                maxId = std::max(maxId, item["id"].get<int>());
        }
    }
    tl["nextId"] = maxId + 1;

    Timeline timeline;
    if (!timeline.fromJSON(tl)) {
        std::cerr << "[Project] ERROR loadProject: failed to deserialize timeline\n";
        return std::nullopt;
    }

    // v7 -> v8: Lens + Roam. Old projects keep today's stretched framing; see
    // the v8 entry in ProjectManager.h.
    if (loadedSchemaVersion_ < 8) {
        const lensroam::MigrationStats m = lensroam::migratePreLensProject(timeline);
        std::cout << "[Lens] schema v" << loadedSchemaVersion_ << " project: "
                  << m.clips << " clip lens(es) and " << m.patternSources
                  << " pattern source lens(es) loaded as fit=Stretch (identity)\n";
        std::cout << "[Roam] schema v" << loadedSchemaVersion_ << " project: "
                  << m.tracks << " track(s) loaded with identity Roam\n";
    }

    // v10 -> v11: free layers. Cells, fullscreen layers, snapshots, cues and
    // Landings become layers placed by Track Motion; see the v11 entry in
    // ProjectManager.h.
    if (loadedSchemaVersion_ < 11) {
        const Timeline::FreeLayerMigration m = timeline.migrateToFreeLayers(
            tl.value("gridLayout", nlohmann::json::object()));
        std::cout << "[FreeLayers] schema v" << loadedSchemaVersion_ << " project: "
                  << m.layers << " layer(s) from " << m.snapshots << " snapshot(s), "
                  << m.cues << " cue(s) and " << m.landings << " Landing(s) turned into Track Motion keys\n";
    }

    // Stash effect chain JSON for the caller (bridge) to apply after track routing
    // is fully set up. Graceful no-op for older projects that lack these keys.
    if (j.contains("effectChains") && j["effectChains"].is_object())
        loadedEffectChains_ = j["effectChains"];
    if (j.contains("masterEffectChain") && j["masterEffectChain"].is_object())
        loadedMasterEffectChain_ = j["masterEffectChain"];
    // Absent in projects saved before master volume was persisted → 1.0 (0 dB).
    if (j.contains("masterVolume") && j["masterVolume"].is_number())
        loadedMasterVolume_ = j["masterVolume"].get<float>();
    // Sample Sandbox workspace (v7+). Reset first: a project WITHOUT the key
    // must not inherit the previously-open project's sandbox — the same trap
    // the master effect chain hit before it was always-written.
    loadedSandboxWorkspace_ = nlohmann::json::object();
    if (j.contains("sandboxWorkspace") && j["sandboxWorkspace"].is_object())
        loadedSandboxWorkspace_ = j["sandboxWorkspace"];
    // Motion view UI state (v9). Same rule: a project without the key gets
    // null, never the previous project's state. (Also reset at the top of
    // every load, so a FAILED load leaves none either.)
    loadedMotionViewState_ = nlohmann::json();
    if (j.contains("motionView") && j["motionView"].is_object() && !j["motionView"].empty())
        loadedMotionViewState_ = j["motionView"];

    // Heal in-project asset paths (swapped/exports/media/proxies) that broke
    // because the project moved. External sources that can't be found here stay
    // missing and surface to the relink UI via validateMedia().
    resolveMediaPaths(timeline);

    rollback.committed = true;                   // the load succeeded: keep the new identity
    closeUnsavedDir();
    std::cout << "[Project] Loaded '" << projectName_
              << "': BPM=" << timeline.getBPM()
              << ", SR=" << timeline.getSampleRate()
              << ", " << timeline.getAllSources().size() << " sources"
              << ", " << timeline.getAllRegions().size() << " regions"
              << ", " << timeline.getAllTracks().size()  << " tracks"
              << ", " << timeline.getAllClips().size()   << " clips\n";
    return timeline;
}

// ─── Effect chain getters ─────────────────────────────────────────────────────

const nlohmann::json& ProjectManager::getLoadedEffectChains() const {
    return loadedEffectChains_;
}

const nlohmann::json& ProjectManager::getLoadedSandboxWorkspace() const {
    return loadedSandboxWorkspace_;
}

const nlohmann::json& ProjectManager::getLoadedMotionViewState() const {
    return loadedMotionViewState_;
}

const nlohmann::json& ProjectManager::getLoadedMasterEffectChain() const {
    return loadedMasterEffectChain_;
}

float ProjectManager::getLoadedMasterVolume() const {
    return loadedMasterVolume_;
}

// ─── Path resolution (relink-on-load) ─────────────────────────────────────────

std::optional<std::string>
ProjectManager::resolveMediaPath(const std::string& stored) const {
    if (stored.empty() || projectDir_.empty())
        return std::nullopt;

    // 1. Stored path exists as-is (the normal same-machine case).
    if (fileExistsUtf8(stored))
        return stored;

    // 2. Stored path is project-relative (written by Export ZIP) → join to dir.
    if (!isAbsolutePath(stored)) {
        const std::string joined = projectDir_ + "/" + stored;
        if (fileExistsUtf8(joined))
            return joined;
    }

    // Normalize separators for the substring scans below.
    std::string norm = stored;
    std::replace(norm.begin(), norm.end(), '\\', '/');

    // 3. In-project subfolder tail: an absolute path from another machine still
    //    carries ".../swapped/foo.wav"; rebuild that tail from the current dir.
    static const char* kSubdirs[] = { "media", "swapped", "exports", "proxies", "slots" };
    for (const char* sub : kSubdirs) {
        const std::string needle = std::string("/") + sub + "/";
        size_t tailStart = std::string::npos;
        if (const auto pos = norm.rfind(needle); pos != std::string::npos)
            tailStart = pos + 1;                                  // keep "<sub>/..."
        else if (norm.rfind(std::string(sub) + "/", 0) == 0)
            tailStart = 0;                                        // begins with "<sub>/"
        if (tailStart != std::string::npos) {
            const std::string joined = projectDir_ + "/" + norm.substr(tailStart);
            if (fileExistsUtf8(joined))
                return joined;
        }
    }

    // 4. Last resort: basename match inside the in-project asset folders.
    const std::string base = filenameFromUtf8Path(stored);
    for (const std::string& dir : { getMediaDir(), getSwappedDir(), getExportsDir(), getSlotsDir() }) {
        const std::string candidate = dir + "/" + base;
        if (fileExistsUtf8(candidate))
            return candidate;
    }

    return std::nullopt;
}

void ProjectManager::resolveMediaPaths(Timeline& timeline) {
    int relinked = 0;

    for (const SourceMedia* csrc : timeline.getAllSources()) {
        SourceMedia* src = timeline.getSourceMutable(csrc->id);
        if (!src) continue;
        if (auto r = resolveMediaPath(src->filePath); r && *r != src->filePath) {
            std::cout << "[Project] Auto-relinked source id=" << src->id
                      << ": " << src->filePath << " -> " << *r << "\n";
            src->filePath = *r;
            ++relinked;
        }
        if (auto r = resolveMediaPath(src->proxyPath); r && *r != src->proxyPath)
            src->proxyPath = *r;
        // Whole-file proxies are no longer made, and the ones old projects have do
        // not say what their colours mean. Kept only while they are the last copy.
        if (!src->proxyPath.empty() && fileExistsUtf8(src->filePath)) src->proxyPath.clear();

        // ── Poster re-validation against disk (cross-session persistence) ────
        // Lazy poster self-heal (engine, video thread) writes a JPEG sidecar to
        // proxies/ but deliberately does NOT rewrite project.json from a
        // background thread. So a poster generated in a previous session lands
        // on disk while project.json still says posterReady=false. Re-detect it
        // here at load so the work persists without a background save: if the
        // sidecar exists (and is newer than the source), mark it ready; if a
        // claimed poster is gone, clear the stale flag so it regenerates. Uses
        // the same getProxiesDir()/getPosterPath() pair the writer uses, so the
        // write and read paths can never diverge.
        // Guarded by XLETH_HAS_DECODER — ProxyTranscoder (and its header) only
        // exist in decoder-enabled builds; the model-only build skips this.
#ifdef XLETH_HAS_DECODER
        if (src->hasVideo) {
            const std::string proxiesDir = getProxiesDir();
            if (ProxyTranscoder::posterExists(src->filePath, proxiesDir)) {
                const std::string poster =
                    ProxyTranscoder::getPosterPath(src->filePath, proxiesDir);
                if (!src->posterReady || src->posterPath != poster) {
                    std::cout << "[Project] Poster re-validated on disk for source id="
                              << src->id << " -> " << poster << "\n";
                }
                src->posterPath  = poster;
                src->posterReady = true;
            } else if (src->posterReady) {
                std::cout << "[Project] Poster marked ready but missing on disk "
                             "for source id=" << src->id
                          << " — clearing (will self-heal)\n";
                src->posterReady = false;
                src->posterPath.clear();
            }

            // ── Whole-source preview proxy re-validation (cross-session) ──────
            // Same rationale as poster re-validation above: the engine writes the
            // proxy to proxies/ from a background thread but does NOT rewrite
            // project.json, so a proxy built last session lands on disk while the
            // JSON may say previewProxyReady=false. Re-detect it here against the
            // height the JSON recorded; if the file is gone, clear the stale flag
            // so the preview self-heal regenerates it.
            //
            // The path is RE-DERIVED from disk, never trusted from the JSON: it
            // resolves to the H.264 proxy when one exists, else the legacy intra
            // one. So a project.json saved while a codec migration was still
            // running (naming the legacy file, since deleted) opens onto the H.264
            // file, and a reference to a missing file is never engaged.
            if (src->hasVideo && src->previewProxyHeight > 0) {
                if (const auto found = ProxyTranscoder::findSourcePreviewProxy(
                        src->filePath, proxiesDir, src->previewProxyHeight);
                        found.found) {
                    const std::string& proxy = found.path;
                    if (!src->previewProxyReady || src->previewProxyPath != proxy) {
                        std::cout << "[Project] Preview proxy re-validated on disk for "
                                     "source id=" << src->id << " -> " << proxy << "\n";
                    }
                    src->previewProxyPath  = proxy;
                    src->previewProxyReady = true;
                } else if (src->previewProxyReady) {
                    std::cout << "[Project] Preview proxy marked ready but missing on "
                                 "disk for source id=" << src->id
                              << " — clearing (will self-heal)\n";
                    src->previewProxyReady = false;
                    src->previewProxyPath.clear();
                }
            }
        }
#endif // XLETH_HAS_DECODER
    }

    for (SampleRegion* reg : timeline.getAllRegionsMutable()) {
        if (auto r = resolveMediaPath(reg->swappedAudioPath);
                r && *r != reg->swappedAudioPath) {
            std::cout << "[Project] Auto-relinked region id=" << reg->id
                      << " swapped audio -> " << *r << "\n";
            reg->swappedAudioPath = *r;
            ++relinked;
        }
        if (auto r = resolveMediaPath(reg->audioFilePath);
                r && *r != reg->audioFilePath) {
            reg->audioFilePath = *r;
            ++relinked;
        }
        if (auto r = resolveMediaPath(reg->swappedVideoPath);
                r && *r != reg->swappedVideoPath) {
            reg->swappedVideoPath = *r;
            ++relinked;
        }
        for (SampleSlot& slot : reg->slots)
            if (auto r = resolveMediaPath(slot.audioFilePath); r && *r != slot.audioFilePath) {
                slot.audioFilePath = *r;
                ++relinked;
            }
#ifdef XLETH_HAS_DECODER
        // Like the sources' proxies above: only a file this region generates, in
        // this project's proxies folder, never the path the JSON gives.
        if (!reg->proxyPath.empty()) {
            const std::string name = filenameFromUtf8Path(reg->proxyPath);
            reg->proxyPath.clear();
            const bool swapped = reg->hasSwappedVideo && !reg->swappedVideoPath.empty();
            const SourceMedia* source = timeline.getSource(reg->sourceId);
            const bool canRebuild = swapped ? fileExistsUtf8(reg->swappedVideoPath)
                                            : source && fileExistsUtf8(source->filePath);
            for (ProxyCodec c : { ProxyCodec::H264, ProxyCodec::Intra }) {
                const std::string own = ProxyTranscoder::getRegionProxyPath(getProxiesDir(), reg->id, c);
                if (filenameFromUtf8Path(own) == name && fileExistsUtf8(own)) reg->proxyPath = own;
                // An unversioned file has the wrong colours: used only when it is the last copy.
                const std::string old = std::to_string(reg->id) + (c == ProxyCodec::H264 ? ".h264.mov" : ".mxf");
                const std::string oldPath = (fs::path(getProxiesDir()) / old).string();
                if (!canRebuild && name == old && fileExistsUtf8(oldPath)) reg->proxyPath = oldPath;
            }
            if (reg->proxyPath.empty()) reg->proxyReady = false;
        }
#endif
    }

    if (relinked > 0)
        std::cout << "[Project] resolveMediaPaths: auto-relinked "
                  << relinked << " in-project path(s)\n";
}

// ─── relinkSource / relinkRegionAudio ─────────────────────────────────────────

bool ProjectManager::relinkSource(Timeline& timeline, int sourceId,
                                  const std::string& newPath) {
    SourceMedia* src = timeline.getSourceMutable(sourceId);
    if (!src) {
        std::cerr << "[Project] relinkSource: unknown source id=" << sourceId << "\n";
        return false;
    }
    if (!fileExistsUtf8(newPath)) {
        std::cerr << "[Project] relinkSource: new path not found: " << newPath << "\n";
        return false;
    }

    // A still's clips share one region named after its file, and that name is
    // what they are labelled with. A region the user renamed keeps its name.
    if (src->hasVideo && src->fps > 0.0 && src->duration * src->fps < 1.5) {
        for (SampleRegion* r : timeline.getAllRegionsMutable())
            if (r->sourceId == sourceId && r->name == src->fileName)
                r->name = filenameFromUtf8Path(newPath);
    }

    src->filePath   = newPath;
    src->fileName   = filenameFromUtf8Path(newPath);
    // The old proxy belongs to the old file — clear so it regenerates on demand.
    src->proxyPath  = "";
    src->proxyReady = true;
    // The whole-source preview proxy + poster also belong to the old file —
    // clear so the preview self-heal regenerates them for the new source.
    src->previewProxyPath.clear();
    src->previewProxyReady  = false;
    src->previewProxyHeight = 0;
    src->posterPath.clear();
    src->posterReady = false;
    src->thumbnailPaths.clear();
    ++src->mediaRevision;

#ifdef XLETH_HAS_DECODER
    // Best-effort re-probe so resolution/fps/duration match the new file.
    // A source from before rotation was supported stays as filmed.
    VideoDecoder decoder;
    if (src->rotation < 0 ? decoder.open(newPath) : decoder.openUpright(newPath)) {
        if (src->rotation >= 0) src->rotation = decoder.getRotation();
        src->width       = decoder.getWidth();
        src->height      = decoder.getHeight();
        src->fps         = decoder.getFPS();
        src->duration    = decoder.getDuration();
        src->totalFrames = decoder.getTotalFrames();
        src->hasVideo    = (src->width > 0 && src->height > 0);
        decoder.close();
    } else {
        double audioDuration = 0.0;
        if (SourcePlayer::probeAudio(newPath, audioDuration)) {
            src->width = src->height = src->totalFrames = 0;
            src->fps = 0.0;
            src->duration = audioDuration;
            src->hasVideo = false;
        }
    }
#endif

    std::cout << "[Project] Relinked source id=" << sourceId
              << " -> " << newPath << "\n";
    return true;
}

bool ProjectManager::relinkRegionAudio(Timeline& timeline, int regionId,
                                       const std::string& newPath) {
    SampleRegion* reg = timeline.getRegionMutable(regionId);
    if (!reg) {
        std::cerr << "[Project] relinkRegionAudio: unknown region id="
                  << regionId << "\n";
        return false;
    }
    if (!fileExistsUtf8(newPath)) {
        std::cerr << "[Project] relinkRegionAudio: new path not found: "
                  << newPath << "\n";
        return false;
    }

    reg->swappedAudioPath = newPath;
    reg->hasSwappedAudio  = true;
    std::cout << "[Project] Relinked region id=" << regionId
              << " swapped audio -> " << newPath << "\n";
    return true;
}

// ─── validateMedia ────────────────────────────────────────────────────────────

std::vector<ProjectManager::MediaStatus>
ProjectManager::validateMedia(const Timeline& timeline) {
    std::cout << "[Project] Validating " << timeline.getAllSources().size()
              << " source(s)\n";

    std::vector<MediaStatus> results;
    results.reserve(timeline.getAllSources().size());

    for (const SourceMedia* src : timeline.getAllSources()) {
        MediaStatus status;
        status.sourceId    = src->id;
        status.kind        = "source";
        status.filePath    = src->filePath;
        status.displayName = src->fileName.empty()
                                 ? filenameFromUtf8Path(src->filePath)
                                 : src->fileName;
        status.found       = fileExistsUtf8(src->filePath);

        if (!status.found) {
            status.error = "Source file not found: " + src->filePath;
            std::cerr << "[Project] WARNING source id=" << src->id
                      << " missing: " << src->filePath << "\n";
        } else if (src->proxyReady && !src->proxyPath.empty() &&
                   !fileExistsUtf8(src->proxyPath)) {
            // Original exists but proxy was lost — note it and optionally re-transcode
            status.error = "Proxy missing (original OK): " + src->proxyPath;
            std::cout << "[Project] WARNING proxy missing for source id=" << src->id
                      << ": " << src->proxyPath << "\n";

#ifdef XLETH_HAS_DECODER
            std::string proxiesDir = getProxiesDir();
            std::string srcPath    = src->filePath;
            std::thread([srcPath, proxiesDir]() {
                std::cout << "[Project] Re-transcoding proxy for: " << srcPath << "\n";
                std::string result = ProxyTranscoder::transcode(srcPath, proxiesDir);
                if (result.empty())
                    std::cerr << "[Project] ERROR re-transcode failed for: "
                              << srcPath << "\n";
                else
                    std::cout << "[Project] Re-transcoded proxy → " << result << "\n";
            }).detach();
#endif
        } else {
            std::cout << "[Project] OK source id=" << src->id
                      << ": " << src->filePath << "\n";
        }

        results.push_back(std::move(status));
    }

    // Per-region swapped audio lives inside the project folder (swapped/).
    // resolveMediaPaths() heals the in-project ones on load; anything still
    // missing here is a genuine relink candidate. (audioFilePath is intentionally
    // not validated: it is not used by the playback load path — audio_loadRegionAudio
    // reads swappedAudioPath or the source filePath — so reporting it would only
    // produce false-positive relink prompts.)
    for (const SampleRegion* reg : timeline.getAllRegions()) {
        if (!reg->hasSwappedAudio || reg->swappedAudioPath.empty())
            continue;
        MediaStatus status;
        status.regionId    = reg->id;
        status.kind        = "swappedAudio";
        status.filePath    = reg->swappedAudioPath;
        status.displayName = filenameFromUtf8Path(reg->swappedAudioPath);
        status.found       = fileExistsUtf8(reg->swappedAudioPath);
        if (!status.found) {
            status.error = "Swapped audio not found: " + reg->swappedAudioPath;
            std::cerr << "[Project] WARNING region id=" << reg->id
                      << " swapped audio missing: " << reg->swappedAudioPath << "\n";
        }
        results.push_back(std::move(status));
    }

    std::cout << "[Project] Validated " << results.size() << " media reference(s)\n";
    return results;
}

// ─── importSource ─────────────────────────────────────────────────────────────

int ProjectManager::importSource(Timeline& timeline,
                                 const std::string& filePath,
                                 std::function<void(float)> progressCallback) {
#ifdef XLETH_HAS_DECODER
    (void)progressCallback; // reserved for future on-demand proxy progress reporting
    std::cout << "[Project] Importing source: " << filePath << "\n";

    if (!fileExistsUtf8(filePath)) {
        std::cerr << "[Project] ERROR importSource: file not found: " << filePath << "\n";
        return -1;
    }

    VideoDecoder decoder;
    const bool hasVideoStream = decoder.openUpright(filePath);

    if (!hasVideoStream) {
        // No video stream — try audio-only path.
        double audioDuration = 0.0;
        if (!SourcePlayer::probeAudio(filePath, audioDuration)) {
            std::cerr << "[Project] ERROR importSource: no video or audio streams: "
                      << filePath << "\n";
            return -1;
        }

        SourceMedia media;
        media.filePath    = filePath;
        media.fileName    = filenameFromUtf8Path(filePath);
        media.width       = 0;
        media.height      = 0;
        media.fps         = 0.0;
        media.duration    = audioDuration;
        media.totalFrames = 0;
        media.hasVideo    = false;
        media.proxyPath   = "";
        media.proxyReady  = true;   // nothing to transcode

        int srcId = timeline.addSource(media);
        std::cout << "[Project] Importing source id=" << srcId
                  << " '" << media.fileName << "'"
                  << " duration=" << media.duration << "s"
                  << " hasVideo=0 (audio-only)\n";
        return srcId;
    }

    SourceMedia media;
    media.filePath    = filePath;
    media.fileName    = filenameFromUtf8Path(filePath);
    media.width       = decoder.getWidth();
    media.height      = decoder.getHeight();
    media.rotation    = decoder.getRotation();
    media.fps         = decoder.getFPS();
    // Persist the EXACT rate alongside the float. Everything downstream that
    // converts time <-> frame <-> PTS reads the rational; the float is kept only
    // for backward compatibility. See engine/src/render/FrameRateMath.h.
    media.fpsNum      = decoder.getFrameRateRational().num;
    media.fpsDen      = decoder.getFrameRateRational().den;
    media.duration    = decoder.getDuration();
    media.totalFrames = decoder.getTotalFrames();
    media.hasVideo    = (media.width > 0 && media.height > 0);
    media.proxyPath   = "";    // no proxy at import time; generated on-demand
    media.proxyReady  = true;  // original file used directly — no transcode needed
    decoder.close();

    // ── Poster fast-preview frame ────────────────────────────────────────────
    // Extract ONE representative frame now so poster preview mode has a resident
    // texture without per-frame decoding. Reuses the proxies/ sidecar dir. This
    // is preview-only data; the render/export path never consults it. Failure is
    // non-fatal — poster mode simply falls back to live frames for this source.
    if (media.hasVideo) {
        const std::string proxiesDir = getProxiesDir();
        std::error_code ec;
        fs::create_directories(proxiesDir, ec);
        const std::string posterPath =
            ProxyTranscoder::getPosterPath(filePath, proxiesDir);
        if (ProxyTranscoder::posterExists(filePath, proxiesDir) ||
            ProxyTranscoder::extractPoster(filePath, posterPath)) {
            media.posterPath  = posterPath;
            media.posterReady = true;
        } else {
            std::cerr << "[Project] Poster extraction failed for '"
                      << media.fileName << "' — poster preview will use live frames\n";
        }
    }

    int srcId = timeline.addSource(media);
    std::cout << "[Project] Importing source id=" << srcId
              << " '" << media.fileName << "' "
              << media.width << "x" << media.height
              << " rotation=" << media.rotation
              << " fps=" << media.fps
              << " duration=" << media.duration << "s"
              << " hasVideo=" << media.hasVideo << "\n";

    return srcId;
#else
    std::cerr << "[Project] ERROR importSource: not available"
                 " (build with XLETH_HAS_DECODER)\n";
    (void)timeline;
    (void)filePath;
    (void)progressCallback;
    return -1;
#endif
}
