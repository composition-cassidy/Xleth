// XlethSvcColorGrade.h — Color Grade RPC handlers, live grade edits and the grade snapshot, declared for
// XlethEngineService::dispatch(), and the helpers other service files call. Defined in
// XlethSvcColorGrade.cpp.

#pragma once

#include "XlethServiceJsonApi.h"
#include "service/XlethSvcGlobals.h"

#include <mutex>
#include <vector>

void publishColorGradeSnapshot();

// Abandon every in-flight Color Grade drag, restoring each owner's grade: the
// grade counterpart of restoreAndClearClipControlEdit, called at the same
// moments.
void restoreAndClearColorGradeEdits();
void resetColorGradeState();

namespace xleth::svc {

// While one of these is alive, the timeline holds every dragged owner's
// PRE-DRAG grade; its destructor puts the previewed values back. Used around a
// project save: a half-finished drag must never be what gets written, and a
// save (an autosave, most of all) must neither be refused because a drag is
// open nor end that drag under the user's hand. The published snapshot is not
// touched, so the picture does not flicker.
struct ColorGradeEditsSuspended {
    std::vector<ColorGrade> previewed;
    ColorGradeEditsSuspended() {
        if (!g_timeline || g_colorGradeEdits.empty()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        previewed.reserve(g_colorGradeEdits.size());
        for (const auto& e : g_colorGradeEdits) {
            const ColorGrade* current = g_timeline->getColorGrade(e.level, e.id);
            previewed.push_back(current ? *current : e.baseline);
            g_timeline->setColorGrade(e.level, e.id, e.baseline);
        }
    }
    ~ColorGradeEditsSuspended() {
        if (!g_timeline || previewed.size() != g_colorGradeEdits.size()) return;
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (size_t i = 0; i < previewed.size(); ++i)
            g_timeline->setColorGrade(g_colorGradeEdits[i].level, g_colorGradeEdits[i].id, previewed[i]);
    }
    ColorGradeEditsSuspended(const ColorGradeEditsSuspended&) = delete;
    ColorGradeEditsSuspended& operator=(const ColorGradeEditsSuspended&) = delete;
};

} // namespace xleth::svc

JsonApi::Value ColorGrade_Get(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_GetAll(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_Preview(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_Cancel(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_Commit(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_SetMany(const JsonApi::CallbackInfo& info);
void ColorGrade_SetCompare(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_CheckLut(const JsonApi::CallbackInfo& info);
JsonApi::Value ColorGrade_Analyze(const JsonApi::CallbackInfo& info);
