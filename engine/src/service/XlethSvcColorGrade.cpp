// XlethSvcColorGrade.cpp — Color Grade RPC handlers, live grade edits and the grade snapshot.

#include "commands/ColorGradeCommands.h"
#include "commands/UndoManager.h"
#include "model/ColorGrade.h"
#include "model/Timeline.h"
#include "render/FrameCollector.h"
#include "video/GradeFrameSampler.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcColorGrade.h"

using namespace xleth::svc;

// ─── Color Grade snapshot (model/ColorGrade.h) ───────────────────────────────
// The render thread never reads a ColorGrade from the Timeline. It reads this
// immutable snapshot of BAKED grades; FrameCollector hands each cell shared
// pointers to the ones it needs. Same life cycle as the Lens/Roam snapshot
// (XlethSvcLensRoam.cpp): built and swapped on the message thread under syncEventsMutex,
// published after every UndoManager mutation and wherever the whole timeline
// is replaced, the previous one released here and never by the video thread.
//
// Only what changed is re-baked: buildColorGradeSnapshot reuses the previous
// snapshot's entry for every owner whose grade is the same.
void publishColorGradeSnapshot() {
    if (!g_timeline) return;
    std::shared_ptr<const xleth::grade::ColorGradeSnapshot> retired;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        std::shared_ptr<const xleth::grade::ColorGradeSnapshot> snap =
            xleth::grade::buildColorGradeSnapshot(*g_timeline, g_colorGradeSnapshot.get(),
                                                  &g_gradeLuts);
        retired = std::move(g_colorGradeSnapshot);
        g_colorGradeSnapshot = snap;
        if (g_previewCollector) g_previewCollector->setColorGradeSnapshot(std::move(snap));
    }
    retired.reset();
}

static int findColorGradeEdit(xleth::grade::Level level, int id) {
    for (size_t i = 0; i < g_colorGradeEdits.size(); ++i) {
        const auto& e = g_colorGradeEdits[i];
        if (e.level == level && (level == xleth::grade::Level::Master || e.id == id))
            return static_cast<int>(i);
    }
    return -1;
}

// Roll one session back and forget it. Returns the baseline it restored.
static bool restoreColorGradeEdit(xleth::grade::Level level, int id, ColorGrade* baselineOut = nullptr) {
    const int idx = findColorGradeEdit(level, id);
    if (idx < 0) return false;
    const ColorGradeEditSession edit = g_colorGradeEdits[static_cast<size_t>(idx)];
    g_colorGradeEdits.erase(g_colorGradeEdits.begin() + idx);
    if (g_timeline) {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_timeline->setColorGrade(edit.level, edit.id, edit.baseline);
    }
    if (baselineOut) *baselineOut = edit.baseline;
    return true;
}

// Abandon EVERY in-flight grade drag, restoring each owner. Called by the
// paths that replace or rewind the timeline underneath one (undo, redo, load,
// new project): a drag must not survive into a timeline it was not started on.
// (A save does not abandon a drag; see ColorGradeEditsSuspended.)
void restoreAndClearColorGradeEdits() {
    if (g_colorGradeEdits.empty()) return;
    if (g_timeline) {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        for (const auto& e : g_colorGradeEdits)
            g_timeline->setColorGrade(e.level, e.id, e.baseline);
    }
    g_colorGradeEdits.clear();
    publishColorGradeSnapshot();
    g_previewDirty = true;
}

// The whole timeline was replaced (new project, project load).
void resetColorGradeState() {
    g_colorGradeEdits.clear();
    g_gradeAnalysisBySource.clear();
    g_gradeCompare.store(false, std::memory_order_release);
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    g_gradeLuts.clear();
}

// ═════════════════════════════════════════════════════════════════════════════
// Color Grade (model/ColorGrade.h)
// ═════════════════════════════════════════════════════════════════════════════
//
// A target is { level: "source" | "clip" | "region" | "layer" | "master", id }.
// `id` is the source / clip / region / track id; Master has none.
//
//   colorGrade_get(target)                -> { level, id, exists, grade, isDefault, lutError }
//   colorGrade_getAll()                   -> every non-default grade, by level
//   colorGrade_preview(target, grade)     live write, no undo entry (a drag in progress)
//   colorGrade_commit(target, grade)      ends the drag as ONE undo step (or writes outright)
//   colorGrade_cancel(target)             drops the drag, restoring what was there
//   colorGrade_setMany(entries, label)    several targets, ONE undo step (bulk apply, paste, reset)
//   colorGrade_analyze(target, opts)      statistics + the grade Auto proposes at full strength
//   colorGrade_setCompare(bool)           preview-only hold-to-compare (all grades off)
//   colorGrade_checkLut(path)             is this a usable .cube file?

static bool parseGradeTarget(const JsonApi::Value& v, xleth::grade::Level& level, int& id) {
    if (!v.IsObject()) return false;
    JsonApi::Object o = v.As<JsonApi::Object>();
    if (!o.Has("level") || !o.Get("level").IsString()) return false;
    if (!xleth::grade::levelFromName(o.Get("level").As<JsonApi::String>().Utf8Value(), level))
        return false;
    id = 0;
    if (level != xleth::grade::Level::Master) {
        if (!o.Has("id") || !o.Get("id").IsNumber()) return false;
        id = o.Get("id").As<JsonApi::Number>().Int32Value();
    }
    return true;
}

static bool colorGradeReady(JsonApi::Env env) {
    if (isInitialised() && g_timeline && g_undoManager) return true;
    JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
    return false;
}

// Why a grade's LUT is not rendering, or "" when it is fine / there is none.
static std::string gradeLutError(const ColorGrade& g) {
    if (g.lutPath.empty()) return {};
    std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
    if (g_gradeLuts.get(g.lutPath)) return {};
    const std::string why = g_gradeLuts.errorFor(g.lutPath);
    return why.empty() ? std::string("the LUT file could not be loaded") : why;
}

static JsonApi::Object gradeStateToJs(JsonApi::Env env, xleth::grade::Level level, int id) {
    const ColorGrade* g = g_timeline->getColorGrade(level, id);
    JsonApi::Object o = JsonApi::Object::New(env);
    o.Set("level",  JsonApi::String::New(env, xleth::grade::levelName(level)));
    o.Set("id",     JsonApi::Number::New(env, id));
    o.Set("exists", JsonApi::Boolean::New(env, g != nullptr));
    const ColorGrade value = g ? *g : ColorGrade{};
    o.Set("grade",     opaqueJsonToValue(env, xleth::grade::colorGradeToJson(value)));
    o.Set("isDefault", JsonApi::Boolean::New(env, value.isDefault()));
    o.Set("isNeutral", JsonApi::Boolean::New(env, value.isNeutral()));
    o.Set("lutError",  JsonApi::String::New(env, gradeLutError(value)));
    return o;
}

JsonApi::Value ColorGrade_Get(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_get({ level, id })").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return gradeStateToJs(env, level, id);
}

// Every grade that is not the default, for the indicators and the stack view.
// A level with nothing graded is an empty list, so the renderer can tell "no
// grades" from "not asked".
JsonApi::Value ColorGrade_GetAll(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();

    nlohmann::json out = nlohmann::json::object();
    auto entry = [](int id, const ColorGrade& g) {
        return nlohmann::json{
            {"id", id},
            {"grade", xleth::grade::colorGradeToJson(g)},
            {"active", g.isActive()},
        };
    };
    nlohmann::json sources = nlohmann::json::array();
    for (const SourceMedia* s : g_timeline->getAllSources())
        if (!s->colorGrade.isDefault()) sources.push_back(entry(s->id, s->colorGrade));
    nlohmann::json clips = nlohmann::json::array();
    for (const Clip* c : g_timeline->getAllClips())
        if (!c->colorGrade.isDefault()) clips.push_back(entry(c->id, c->colorGrade));
    nlohmann::json regions = nlohmann::json::array();
    for (const SampleRegion* r : g_timeline->getAllRegions())
        if (!r->colorGrade.isDefault()) regions.push_back(entry(r->id, r->colorGrade));
    nlohmann::json layers = nlohmann::json::array();
    for (const TrackInfo* t : g_timeline->getAllTracks())
        if (!t->colorGrade.isDefault()) layers.push_back(entry(t->id, t->colorGrade));

    out["sources"] = std::move(sources);
    out["clips"]   = std::move(clips);
    out["regions"] = std::move(regions);
    out["layers"]  = std::move(layers);
    const ColorGrade& master = g_timeline->getMasterColorGrade();
    out["master"]  = master.isDefault() ? nlohmann::json(nullptr) : entry(0, master);
    out["compare"] = g_gradeCompare.load(std::memory_order_acquire);
    return opaqueJsonToValue(env, out);
}

// Live write of a drag in progress. No undo entry: see ColorGradeEditSession.
JsonApi::Value ColorGrade_Preview(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 2 || !parseGradeTarget(info[0], level, id) || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "colorGrade_preview({ level, id }, grade)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const ColorGrade grade = xleth::grade::colorGradeFromJson(valueToJson(info[1]));

    bool ok = false;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        const ColorGrade* current = g_timeline->getColorGrade(level, id);
        if (current) {
            if (findColorGradeEdit(level, id) < 0)
                g_colorGradeEdits.push_back(ColorGradeEditSession{ level, id, *current });
            ok = g_timeline->setColorGrade(level, id, grade);
        }
    }
    if (ok) {
        if (g_undoManager) g_undoManager->noteGestureStep();
        publishColorGradeSnapshot();
        g_previewDirty = true;   // a paused preview redraws with the new look
    }
    return JsonApi::Boolean::New(env, ok);
}

JsonApi::Value ColorGrade_Cancel(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_cancel({ level, id })").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (restoreColorGradeEdit(level, id)) {
        publishColorGradeSnapshot();
        g_previewDirty = true;
    }
    return gradeStateToJs(env, level, id);
}

// The undo boundary. With a drag open on this target it rolls back to the
// value from before the drag and runs ONE command from there to `grade`;
// without one it is a plain undoable write (a typed value, a reset, Auto).
JsonApi::Value ColorGrade_Commit(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 2 || !parseGradeTarget(info[0], level, id) || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "colorGrade_commit({ level, id }, grade, label?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const ColorGrade grade = xleth::grade::colorGradeFromJson(valueToJson(info[1]));
    std::string label;
    if (info.Length() > 2 && info[2].IsString())
        label = info[2].As<JsonApi::String>().Utf8Value();

    BridgeCallLog log("colorGrade.commit");
    restoreColorGradeEdit(level, id);   // back to the pre-drag value, if a drag was open

    if (!g_timeline->getColorGrade(level, id)) {
        log.done("no such target");
        return gradeStateToJs(env, level, id);
    }

    std::vector<SetColorGradesCommand::Target> targets;
    targets.push_back(SetColorGradesCommand::Target{ level, id, grade });
    auto command = std::make_unique<SetColorGradesCommand>(std::move(targets), *g_timeline,
                                                           std::move(label));
    const int changed = command->changedCount();
    g_undoManager->execute(std::move(command), *g_timeline);
    // The post-mutation hook republishes; an unchanged commit that only rolled
    // a drag back did not go through it with anything to do, so publish here
    // as well. Cheap: an unchanged grade is reused, not re-baked.
    publishColorGradeSnapshot();
    g_previewDirty = true;
    log.done(changed ? "changed" : "unchanged");

    JsonApi::Object state = gradeStateToJs(env, level, id);
    state.Set("changed", JsonApi::Boolean::New(env, changed > 0));
    return state;
}

// Several grades, one undo step: bulk apply across sources, Auto over a
// selection, paste, reset. entries = [{ level, id, grade }].
JsonApi::Value ColorGrade_SetMany(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env, "colorGrade_setMany([{ level, id, grade }], label?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::string label;
    if (info.Length() > 1 && info[1].IsString())
        label = info[1].As<JsonApi::String>().Utf8Value();

    std::vector<SetColorGradesCommand::Target> targets;
    targets.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        xleth::grade::Level level; int id = 0;
        if (!parseGradeTarget(v, level, id)) {
            JsonApi::TypeError::New(env, "colorGrade_setMany: every entry needs { level, id, grade }")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        JsonApi::Object o = v.As<JsonApi::Object>();
        if (!o.Has("grade") || !o.Get("grade").IsObject()) {
            JsonApi::TypeError::New(env, "colorGrade_setMany: every entry needs { level, id, grade }")
                .ThrowAsJavaScriptException();
            return env.Undefined();
        }
        targets.push_back(SetColorGradesCommand::Target{
            level, id, xleth::grade::colorGradeFromJson(valueToJson(o.Get("grade"))) });
    }

    BridgeCallLog log("colorGrade.setMany");
    // A drag still open on any of these targets is superseded.
    for (const auto& t : targets) restoreColorGradeEdit(t.level, t.id);

    auto command = std::make_unique<SetColorGradesCommand>(std::move(targets), *g_timeline,
                                                           std::move(label));
    const int changed = command->changedCount();
    g_undoManager->execute(std::move(command), *g_timeline);
    publishColorGradeSnapshot();
    g_previewDirty = true;
    log.done(std::to_string(changed) + " changed");

    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("changed", JsonApi::Number::New(env, changed));
    return out;
}

void ColorGrade_SetCompare(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_gradeCompare.store(info[0].As<JsonApi::Boolean>().Value(), std::memory_order_release);
    g_previewDirty = true;   // a paused preview has to redraw to show the change
}

JsonApi::Value ColorGrade_CheckLut(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    JsonApi::Object out = JsonApi::Object::New(env);
    if (info.Length() < 1 || !info[0].IsString()) {
        out.Set("ok", JsonApi::Boolean::New(env, false));
        out.Set("error", JsonApi::String::New(env, "no file given"));
        return out;
    }
    const std::string path = info[0].As<JsonApi::String>().Utf8Value();
    std::shared_ptr<const xleth::grade::Lut3D> lut;
    std::string error;
    {
        // Through the library, so the file is read once and a file that has
        // been replaced on disk is picked up by this explicit check.
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_gradeLuts.forget(path);
        lut = g_gradeLuts.get(path);
        if (!lut) error = g_gradeLuts.errorFor(path);
    }
    out.Set("ok", JsonApi::Boolean::New(env, lut != nullptr));
    if (lut) {
        out.Set("size",  JsonApi::Number::New(env, lut->size));
        out.Set("title", JsonApi::String::New(env, lut->title));
    } else {
        out.Set("error", JsonApi::String::New(env, error.empty() ? "could not read the file" : error));
    }
    return out;
}

// ── Auto: analysis ───────────────────────────────────────────────────────────
// One span of one source to look at, and the grade that sits ABOVE the level
// being analysed (so Auto corrects what that level actually receives).
struct GradeAnalysisSpan {
    int         sourceId = 0;
    std::string filePath;
    int         rotation = 0;
    double      startSec = 0.0;
    double      endSec   = 0.0;     // <= startSec: to the end of the file
    std::shared_ptr<const xleth::grade::BakedGrade> upstream;   // nullptr = none
};

static void accumulateGradeSpan(const GradeAnalysisSpan& span, int frames,
                                xleth::grade::GradeAnalysis& out, std::string& error)
{
    xleth::grade::sampleSourceFrames(span.filePath, span.rotation, span.startSec, span.endSec,
        frames, /*maxWidth=*/192, /*maxHeight=*/108,
        [&](const xleth::grade::SampledFrame& f) {
            if (!span.upstream) {
                out.addFrame(f.rgb.data(), f.width, f.height, f.width * 3, 3, 0, 1, 2);
                return;
            }
            // Through the grade above this level, on the CPU reference.
            std::vector<uint8_t> graded(f.rgb.size());
            const size_t n = static_cast<size_t>(f.width) * f.height;
            for (size_t i = 0; i < n; ++i) {
                float c[3] = { f.rgb[i * 3] / 255.0f, f.rgb[i * 3 + 1] / 255.0f, f.rgb[i * 3 + 2] / 255.0f };
                xleth::grade::applyBakedGrade(*span.upstream, c);
                graded[i * 3]     = static_cast<uint8_t>(std::lround(c[0] * 255.0f));
                graded[i * 3 + 1] = static_cast<uint8_t>(std::lround(c[1] * 255.0f));
                graded[i * 3 + 2] = static_cast<uint8_t>(std::lround(c[2] * 255.0f));
            }
            out.addFrame(graded.data(), f.width, f.height, f.width * 3, 3, 0, 1, 2);
        },
        error);
}

// colorGrade_analyze(target, { refresh? }) -> { ok, analysis, auto, error }
//
// What Auto looks at, by level:
//   source  the whole source file
//   clip    the clip's region of its source, through the Source grade
//   region  the region of its source, through the Source grade
//   layer   every source the track plays (clips and patterns), each through
//           its Source grade
//   master  every video source in the project, each through its Source grade
// Always whole spans, many frames, one set of statistics: one steady grade.
JsonApi::Value ColorGrade_Analyze(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!colorGradeReady(env)) return env.Undefined();
    xleth::grade::Level level; int id = 0;
    if (info.Length() < 1 || !parseGradeTarget(info[0], level, id)) {
        JsonApi::TypeError::New(env, "colorGrade_analyze({ level, id }, opts?)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    bool refresh = false;
    if (info.Length() > 1 && info[1].IsObject()) {
        JsonApi::Object opts = info[1].As<JsonApi::Object>();
        if (opts.Has("refresh") && opts.Get("refresh").IsBoolean())
            refresh = opts.Get("refresh").As<JsonApi::Boolean>().Value();
    }
    BridgeCallLog log("colorGrade.analyze");

    using xleth::grade::Level;
    auto fail = [&](const std::string& why) {
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("ok", JsonApi::Boolean::New(env, false));
        o.Set("error", JsonApi::String::New(env, why));
        log.done(why.c_str());
        return o;
    };

    // The Source grade a span is seen through. Baked here, on the RPC thread,
    // from the timeline's current value (which includes a drag in progress).
    auto sourceGradeFor = [&](const SourceMedia& s) -> std::shared_ptr<const xleth::grade::BakedGrade> {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        return xleth::grade::bakeColorGrade(s.colorGrade, &g_gradeLuts);
    };
    auto spanForRegion = [&](const SampleRegion& r, GradeAnalysisSpan& span) -> bool {
        const SourceMedia* s = g_timeline->getSource(r.sourceId);
        if (!s || !s->hasVideo || s->filePath.empty()) return false;
        span.sourceId = s->id;
        span.filePath = s->filePath;
        span.rotation = s->turn();
        span.startSec = r.startTime;
        span.endSec   = r.endTime;
        span.upstream = sourceGradeFor(*s);
        return true;
    };

    xleth::grade::GradeAnalysis analysis;
    std::string error;

    if (level == Level::Source) {
        const SourceMedia* s = g_timeline->getSource(id);
        if (!s) return fail("no such source");
        if (!s->hasVideo || s->filePath.empty()) return fail("this source has no picture");
        auto cached = g_gradeAnalysisBySource.find(id);
        if (!refresh && cached != g_gradeAnalysisBySource.end()
            && cached->second.filePath == s->filePath) {
            analysis = cached->second.analysis;
        } else {
            GradeAnalysisSpan span;
            span.sourceId = s->id;
            span.filePath = s->filePath;
            span.rotation = s->turn();
            accumulateGradeSpan(span, /*frames=*/24, analysis, error);
            if (!analysis.empty())
                g_gradeAnalysisBySource[id] = CachedGradeAnalysis{ s->filePath, analysis };
        }
    } else if (level == Level::Clip || level == Level::Region) {
        const SampleRegion* r = nullptr;
        if (level == Level::Clip) {
            const Clip* c = g_timeline->getClip(id);
            if (!c) return fail("no such clip");
            r = g_timeline->getRegion(c->regionId);
        } else {
            r = g_timeline->getRegion(id);
        }
        if (!r) return fail("no such region");
        GradeAnalysisSpan span;
        if (!spanForRegion(*r, span)) return fail("this region has no picture");
        accumulateGradeSpan(span, /*frames=*/12, analysis, error);
    } else {
        // Layer: the regions this track plays. Master: every video source.
        std::vector<GradeAnalysisSpan> spans;
        if (level == Level::Layer) {
            if (!g_timeline->getTrack(id)) return fail("no such track");
            std::vector<int> regionIds;
            auto addRegion = [&](int regionId) {
                if (std::find(regionIds.begin(), regionIds.end(), regionId) == regionIds.end())
                    regionIds.push_back(regionId);
            };
            for (const Clip* c : g_timeline->getClipsOnTrack(id)) addRegion(c->regionId);
            for (const PatternBlock* b : g_timeline->getPatternBlocksOnTrack(id))
                if (const Pattern* p = g_timeline->getPattern(b->patternId)) addRegion(p->regionId);
            std::sort(regionIds.begin(), regionIds.end());   // a fixed order: a fixed result
            for (int regionId : regionIds) {
                const SampleRegion* r = g_timeline->getRegion(regionId);
                GradeAnalysisSpan span;
                if (r && spanForRegion(*r, span)) spans.push_back(std::move(span));
            }
        } else {
            for (const SourceMedia* s : g_timeline->getAllSources()) {
                if (!s->hasVideo || s->filePath.empty()) continue;
                GradeAnalysisSpan span;
                span.sourceId = s->id;
                span.filePath = s->filePath;
                span.rotation = s->turn();
                span.upstream = sourceGradeFor(*s);
                spans.push_back(std::move(span));
            }
        }
        if (spans.empty()) return fail("nothing with a picture to analyse here");
        // Keep the wait bounded on a big project: at most 16 spans, and fewer
        // frames from each as there are more of them.
        if (spans.size() > 16) spans.resize(16);
        const int framesEach = std::max(4, 48 / static_cast<int>(spans.size()));
        for (const auto& span : spans) {
            std::string spanError;
            accumulateGradeSpan(span, framesEach, analysis, spanError);
            if (error.empty()) error = spanError;
        }
    }

    if (analysis.empty())
        return fail(error.empty() ? "no frame could be analysed" : error);

    const ColorGrade proposal = xleth::grade::autoGradeFromAnalysis(analysis);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("ok", JsonApi::Boolean::New(env, true));
    out.Set("analysis", opaqueJsonToValue(env, xleth::grade::gradeAnalysisToJson(analysis)));
    out.Set("auto", opaqueJsonToValue(env, xleth::grade::colorGradeToJson(proposal)));
    log.done("ok");
    return out;
}
