// XlethSvcAutosave.cpp — see XlethSvcAutosave.h.

#include "AudioEngine.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"
#include "project/ProjectManager.h"

#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcEvents.h"
#include "service/XlethSvcExport.h"
#include "service/XlethSvcAutosave.h"

using namespace xleth::svc;

// Defined in XlethEngineService.cpp.
JsonApi::Value Project_IsDirty(const JsonApi::CallbackInfo& info);
bool saveOpenProject(const char* logName);

namespace {

using Clock = std::chrono::steady_clock;
using Minutes = std::chrono::duration<double, std::ratio<60>>;

constexpr auto kLook = std::chrono::seconds(1);
// A drag that has not moved anything for this long belongs to a window that froze or
// crashed with the button down, and must not stop the saving for good.
constexpr auto kDragGone = std::chrono::seconds(30);

Minutes           g_interval{5};     // 0 = off
Clock::time_point g_restarted = Clock::now();
Clock::time_point g_nextLook{};
bool              g_safeLastLook = false;

bool dragging()
{
    return (g_undoManager->isGestureActive() || g_undoManager->isGroupOpen()
            || !g_clipControlEdits.empty() || !g_colorGradeEdits.empty())
        && Clock::now() - g_undoManager->lastGestureStep() < kDragGone;
}

// The same as ColorGradeEditsSuspended for the clip controls. A half-finished drag must
// not be what gets written.
struct ClipControlEditsSuspended {
    std::vector<std::pair<int, Clip>> previewed;   // by clip id
    ClipControlEditsSuspended() {
        if (g_clipControlEdits.empty()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (const auto& [session, edit] : g_clipControlEdits) {
            Clip* clip = g_timeline->getClipMutable(edit.clipId);
            if (!clip) continue;
            previewed.emplace_back(edit.clipId, *clip);
            clip->velocity       = edit.initialVelocity;
            clip->pan            = edit.initialPan;
            clip->fadeInPercent  = edit.initialFadeInPercent;
            clip->fadeOutPercent = edit.initialFadeOutPercent;
        }
    }
    ~ClipControlEditsSuspended() {
        if (previewed.empty()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (const auto& [id, was] : previewed)
            if (Clip* clip = g_timeline->getClipMutable(id)) *clip = was;
    }
    ClipControlEditsSuspended(const ClipControlEditsSuspended&) = delete;
    ClipControlEditsSuspended& operator=(const ClipControlEditsSuspended&) = delete;
};

} // namespace

void restartAutosave()
{
    g_restarted    = Clock::now();
    g_safeLastLook = false;
}

void autosave()
{
    const auto now = Clock::now();
    if (g_interval.count() <= 0 || now - g_restarted < g_interval || now < g_nextLook) return;
    g_nextLook = now + kLook;
    if (!g_projectManager || !g_undoManager || !audioEngine) return;

    if (!g_projectManager->hasProjectDir()
        || !Project_IsDirty(JsonApi::CallbackInfo(nlohmann::json::array())).raw().get<bool>()) {
        restartAutosave();
        return;
    }
    // Due. Wait here until it is safe, and has been for two looks: not in the middle of
    // a quick stop and play, or between two drags.
    const bool safe    = !audioEngine->getTransport().isPlaying() && !exportBusy() && !dragging();
    const bool wasSafe = std::exchange(g_safeLastLook, safe);
    if (!safe || !wasSafe) return;

    std::string error;
    try {
        // What a dead window was still dragging is saved as it was before the drag.
        const ClipControlEditsSuspended dragsSuspended;
        if (!saveOpenProject("autosave")) error = g_projectManager->lastSaveError();
    } catch (const std::exception& e) {
        error = e.what();
    }
    if (!error.empty()) {
        xleth::events::reportError("autosave", "Autosave failed. The project file is as it was. " + error);
    }
    restartAutosave();   // from the end of the save, and a failed one waits its turn too
}

// project_setAutosaveInterval(minutes) → true. 0 or less turns it off.
JsonApi::Value Project_SetAutosaveInterval(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    const double minutes = info.Length() > 0 && info[0].IsNumber()
        ? info[0].As<JsonApi::Number>().DoubleValue() : std::nan("");
    if (!std::isfinite(minutes)) {
        JsonApi::TypeError::New(env, "project_setAutosaveInterval(minutes: number)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    g_interval = Minutes(minutes);
    restartAutosave();
    return JsonApi::Boolean::New(env, true);
}
