// XlethSvcLensRoam.cpp — Lens, Roam, Parent, mask and Clone RPC handlers, and the Lens/Roam snapshot.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Clone.h"
#include "model/KeyCurve.h"
#include "model/LensHitPresets.h"
#include "model/LensRoam.h"
#include "model/ParentMath.h"
#include "model/Timeline.h"
#include "render/FrameCollector.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcLensRoam.h"

using namespace xleth::svc;

// ─── Lens + Roam snapshot (model/LensRoam.h) ─────────────────────────────────
// The render thread never reads Lens/Roam from the Timeline. It reads this
// immutable snapshot of resolved values, which FrameCollector copies into each
// cell's request as plain PODs (two binary searches, no allocation, no lock of
// its own).
//
// MESSAGE THREAD ONLY. Built and swapped here under syncEventsMutex, the lock
// the video tick already holds around collectRequests, so the swap can never
// land mid-collect. The previous snapshot is released at the end of this
// function, on this thread: the video thread never drops the last reference,
// so it never frees one.
//
// Published after every UndoManager mutation (post-mutation hook) and wherever
// the whole timeline is replaced without one (init, new project, load).
void publishLensRoamSnapshot(const char* reason) {
    if (!g_timeline) return;
    std::shared_ptr<const LensRoamSnapshot> retired;
    LensRoamSnapshot::Counts c;
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        std::shared_ptr<const LensRoamSnapshot> snap = buildLensRoamSnapshot(*g_timeline);
        c = snap->counts();
        retired = std::move(g_lensRoamSnapshot);
        g_lensRoamSnapshot = snap;
        if (g_previewCollector) g_previewCollector->setLensRoamSnapshot(std::move(snap));
    }
    retired.reset();

    // One line per CHANGE, not per edit: this runs after every command.
    if (g_lensRoamEverLogged && c == g_lensRoamLoggedCounts) return;
    g_lensRoamLoggedCounts = c;
    g_lensRoamEverLogged = true;
    std::fprintf(stderr,
        "[Lens] snapshot (%s): %d clip lens(es), %d non-identity; "
        "%d pattern source lens(es), %d non-identity; note overrides %d Nudge, %d Own\n",
        reason, c.clips, c.clipLensNonIdentity, c.sources, c.sourceLensNonIdentity,
        c.noteNudge, c.noteOwn);
    std::fprintf(stderr,
        "[Roam] snapshot (%s): %d track(s), %d non-identity; %d mask(s) on %d track(s); "
        "%d parented track(s)\n",
        reason, c.tracks, c.roamNonIdentity, c.masks, c.maskTracks, c.parentedTracks);
}

// ─── Lens + Roam editing (docs/XLETH_LENS_ROAM_SPEC.md, phase P3) ─────────────
//
// Every setter is ONE UndoManager command, built only when the value really
// changes (a mouseup that lands where the drag started leaves no undo entry).
// The UI previews a drag locally and sends one call on mouseup: there is no
// streaming path here, by design (spec "Threading").
//
// `params` is a PATCH over the current base: absent fields keep their value.
// Parsing is STRICT, unlike the tolerant project-load reader: an unknown field,
// a wrong type, a non-finite number or an unknown enum string throws, so a
// typo in the renderer surfaces as a rejected call instead of a silent no-op.
//
// The post-mutation hook republishes the Lens/Roam snapshot the compositor
// reads, so the next preview frame (and its undo/redo) shows the change.
//
// Return value of every setter/reset: the post-state, so the caller never
// refetches: { ..ids, changed, lens|roam }.

namespace {

bool lensRoamReadFinite(const JsonApi::Object& o, const char* key, float& out, std::string& err)
{
    JsonApi::Value v = o.Get(key);
    if (!v.IsNumber()) { err = std::string(key) + " must be a number"; return false; }
    const double d = v.As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(d)) { err = std::string(key) + " must be finite"; return false; }
    out = static_cast<float>(d);
    return true;
}

bool lensRoamReadString(const JsonApi::Object& o, const char* key, std::string& out, std::string& err)
{
    JsonApi::Value v = o.Get(key);
    if (!v.IsString()) { err = std::string(key) + " must be a string"; return false; }
    out = v.As<JsonApi::String>().Utf8Value();
    return true;
}

// Applies a Lens patch onto `p`. False + err on the first bad field.
bool applyLensPatch(const JsonApi::Object& o, LensParams& p, std::string& err)
{
    JsonApi::Array keys = o.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const std::string k = keys.Get(i).As<JsonApi::String>().Utf8Value();
        if (k == "fit") {
            std::string s;
            if (!lensRoamReadString(o, "fit", s, err)) return false;
            if      (s == "Stretch") p.fit = LensFit::Stretch;
            else if (s == "Cover")   p.fit = LensFit::Cover;
            else if (s == "Contain") p.fit = LensFit::Contain;
            else { err = "fit must be Stretch | Cover | Contain, got '" + s + "'"; return false; }
        } else if (k == "flip") {
            std::string s;
            if (!lensRoamReadString(o, "flip", s, err)) return false;
            if      (s == "FollowTrack") p.flip = LensFlip::FollowTrack;
            else if (s == "None")        p.flip = LensFlip::None;
            else if (s == "Horizontal")  p.flip = LensFlip::Horizontal;
            else if (s == "Vertical")    p.flip = LensFlip::Vertical;
            else { err = "flip must be FollowTrack | None | Horizontal | Vertical, got '" + s + "'"; return false; }
        } else if (k == "centerX" || k == "centerY") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, k.c_str(), v, err)) return false;
            // Spec: 0..1, source-normalized.
            (k == "centerX" ? p.centerX : p.centerY) = std::clamp(v, 0.0f, 1.0f);
        } else if (k == "zoom") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "zoom", v, err)) return false;
            if (v <= 0.0f) { err = "zoom must be > 0"; return false; }
            p.zoom = std::clamp(v, 1e-3f, 1e3f);   // the evaluator's own bounds
        } else if (k == "rotationDeg") {
            if (!lensRoamReadFinite(o, "rotationDeg", p.rotationDeg, err)) return false;
        } else {
            err = "unknown Lens field '" + k + "' (fit, centerX, centerY, zoom, rotationDeg, flip)";
            return false;
        }
    }
    return true;
}

bool applyRoamPatch(const JsonApi::Object& o, RoamParams& p, std::string& err)
{
    JsonApi::Array keys = o.GetPropertyNames();
    for (uint32_t i = 0; i < keys.Length(); ++i) {
        const std::string k = keys.Get(i).As<JsonApi::String>().Utf8Value();
        if (k == "bounds") {
            std::string s;
            if (!lensRoamReadString(o, "bounds", s, err)) return false;
            if      (s == "Clip")  p.bounds = RoamBounds::Clip;
            else if (s == "Float") p.bounds = RoamBounds::Float;
            else { err = "bounds must be Clip | Float, got '" + s + "'"; return false; }
        } else if (k == "layer") {
            std::string s;
            if (!lensRoamReadString(o, "layer", s, err)) return false;
            if      (s == "GridOrder")       p.layer = RoamLayer::GridOrder;
            else if (s == "AboveNeighbours") p.layer = RoamLayer::AboveNeighbours;
            else if (s == "Top")             p.layer = RoamLayer::Top;
            else { err = "layer must be GridOrder | AboveNeighbours | Top, got '" + s + "'"; return false; }
        } else if (k == "offsetX") {
            if (!lensRoamReadFinite(o, "offsetX", p.offsetX, err)) return false;
        } else if (k == "offsetY") {
            if (!lensRoamReadFinite(o, "offsetY", p.offsetY, err)) return false;
        } else if (k == "scale") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "scale", v, err)) return false;
            if (v <= 0.0f) { err = "scale must be > 0"; return false; }
            p.scale = std::clamp(v, 1e-3f, 1e3f);  // the evaluator's own bounds
        } else if (k == "scaleY") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, "scaleY", v, err)) return false;
            if (v <= 0.0f) { err = "scaleY must be > 0"; return false; }
            p.scaleY = std::clamp(v, 1e-3f, 1e3f);
        } else if (k == "scaleLinked") {
            JsonApi::Value v = o.Get("scaleLinked");
            if (!v.IsBoolean()) { err = "scaleLinked must be a boolean"; return false; }
            p.scaleLinked = v.As<JsonApi::Boolean>().Value();
        } else if (k == "cropLeft" || k == "cropRight" || k == "cropTop" || k == "cropBottom") {
            float v = 0.0f;
            if (!lensRoamReadFinite(o, k.c_str(), v, err)) return false;
            v = std::clamp(v, 0.0f, 0.99f);
            if      (k == "cropLeft")  p.cropLeft  = v;
            else if (k == "cropRight") p.cropRight = v;
            else if (k == "cropTop")   p.cropTop   = v;
            else                       p.cropBottom = v;
        } else if (k == "rotationDeg") {
            if (!lensRoamReadFinite(o, "rotationDeg", p.rotationDeg, err)) return false;
        } else if (k == "opacity") {
            float v = 1.0f;
            if (!lensRoamReadFinite(o, "opacity", v, err)) return false;
            p.opacity = std::clamp(v, 0.0f, 1.0f);
        } else {
            err = "unknown Roam field '" + k + "' (offsetX, offsetY, scale, scaleY, scaleLinked, rotationDeg, cropLeft, cropRight, cropTop, cropBottom, opacity, bounds, layer)";
            return false;
        }
    }
    return true;
}

std::string describeLens(const LensParams& p)
{
    char buf[192];
    std::snprintf(buf, sizeof(buf), "fit=%s center=(%.4g,%.4g) zoom=%.4g rot=%.4g flip=%s",
                  lensroam::lensFitToString(p.fit), p.centerX, p.centerY, p.zoom,
                  p.rotationDeg, lensroam::lensFlipToString(p.flip));
    return buf;
}

std::string describeRoam(const RoamParams& p)
{
    char buf[192];
    std::snprintf(buf, sizeof(buf), "offset=(%.4g,%.4g) scale=%.4g,%.4g rot=%.4g bounds=%s layer=%s",
                  p.offsetX, p.offsetY, p.scale, p.scaleYEff(), p.rotationDeg,
                  lensroam::roamBoundsToString(p.bounds), lensroam::roamLayerToString(p.layer));
    return buf;
}

// Reset keeps the fit (Stretch stays Stretch, Cover stays Cover) and returns
// everything else to neutral: a reset re-frames, it does not change how the
// source is fitted, so an old Stretch clip does not suddenly crop.
LensParams resetLens(const LensParams& current)
{
    LensParams p;
    p.fit = current.fit;
    return p;
}

bool lensRoamReady(JsonApi::Env env)
{
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return false;
    }
    return true;
}

JsonApi::Value clipLensResult(JsonApi::Env env, int clipId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("clipId",  JsonApi::Number::New(env, clipId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const Clip* c = g_timeline->getClip(clipId);
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(c ? c->lens.base : LensParams{})));
    // P9: the event's keys (EventTicks), so a keys write needs no refetch.
    r.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(c ? c->lens : LensTrack{}, "keys").at("keys")));
    return r;
}

JsonApi::Value trackLensResult(JsonApi::Env env, int trackId, int regionId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId",  JsonApi::Number::New(env, trackId));
    r.Set("regionId", JsonApi::Number::New(env, regionId));
    r.Set("changed",  JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const bool explicitEntry = t && t->trackLens.count(regionId) != 0;
    r.Set("explicit", JsonApi::Boolean::New(env, explicitEntry));
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
        t ? lensroam::resolveSourceLens(*t, regionId) : LensParams{})));
    return r;
}

JsonApi::Value trackRoamResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("roam", opaqueJsonToValue(env, lensroam::roamParamsToJson(t ? t->roam.base : RoamParams{})));
    // P10: the track's keys (TimelineTicks), so a keys write needs no refetch.
    r.Set("keys", opaqueJsonToValue(env, lensroam::roamTrackToJson(t ? t->roam : RoamTrack{}).at("keys")));
    return r;
}

// P11: the track's Sweep keys (Lens channels, TimelineTicks), so a keys write
// needs no refetch.
JsonApi::Value trackSweepResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("keys", opaqueJsonToValue(env, lensroam::sweepTrackToJson(t ? t->sweep : SweepTrack{}).at("keys")));
    return r;
}

JsonApi::Value trackFxKeysResult(JsonApi::Env env, int trackId, bool changed)
{
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("fxKeys", opaqueJsonToValue(env, lensroam::fxKeysToJson(t ? t->fxKeys : std::vector<FxKey>{})));
    return r;
}

// Shared body of setClipLens / resetClipLens. `patch` null = reset.
JsonApi::Value applyClipLens(JsonApi::Env env, int clipId, const JsonApi::Object* patch,
                             const char* logName)
{
    BridgeCallLog log(logName);
    const Clip* c = g_timeline->getClip(clipId);
    if (!c) {
        JsonApi::Error::New(env, std::string(logName) + ": no clip " + std::to_string(clipId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LensParams before = c->lens.base;
    LensParams after = before;
    if (patch) {
        std::string err;
        if (!applyLensPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = resetLens(before);
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetClipLensCommand>(clipId, after, *g_timeline, patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("clip " + std::to_string(clipId) + (changed ? " " : " unchanged ") + describeLens(after));
    return clipLensResult(env, clipId, changed);
}

JsonApi::Value applyTrackLens(JsonApi::Env env, int trackId, int regionId,
                              const JsonApi::Object* patch, const char* logName)
{
    BridgeCallLog log(logName);
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, std::string(logName) + ": no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    // Track Lens is the Pattern Track source default ({trackId, regionId});
    // a Clip track's clips each carry their own (setClipLens).
    if (t->type != TrackInfo::Type::Pattern) {
        JsonApi::Error::New(env, std::string(logName) + ": track " + std::to_string(trackId)
            + " is not a Pattern track (use setClipLens for clips)").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!g_timeline->getRegion(regionId)) {
        JsonApi::Error::New(env, std::string(logName) + ": no region " + std::to_string(regionId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const LensParams before = lensroam::resolveSourceLens(*t, regionId);
    LensParams after = before;
    if (patch) {
        std::string err;
        if (!applyLensPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = resetLens(before);
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetTrackLensCommand>(trackId, regionId, after, *g_timeline,
                                                  patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("track " + std::to_string(trackId) + " region " + std::to_string(regionId)
             + (changed ? " " : " unchanged ") + describeLens(after));
    return trackLensResult(env, trackId, regionId, changed);
}

JsonApi::Value applyTrackRoam(JsonApi::Env env, int trackId, const JsonApi::Object* patch,
                              const char* logName)
{
    BridgeCallLog log(logName);
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) {
        JsonApi::Error::New(env, std::string(logName) + ": no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const RoamParams before = t->roam.base;
    RoamParams after = before;
    if (patch) {
        std::string err;
        if (!applyRoamPatch(*patch, after, err)) {
            JsonApi::TypeError::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
            return env.Undefined();
        }
    } else {
        after = RoamParams{};
    }
    const bool changed = after != before;
    if (changed) {
        g_undoManager->execute(
            std::make_unique<SetTrackRoamCommand>(trackId, after, *g_timeline, patch == nullptr),
            *g_timeline);
        g_previewDirty = true;
    }
    log.done("track " + std::to_string(trackId) + (changed ? " " : " unchanged ") + describeRoam(after));
    return trackRoamResult(env, trackId, changed);
}

} // namespace

// timeline_setClipLens(clipId, params) -> { clipId, changed, lens }
// clipId is the Clip Track event id (the spec's eventId).
JsonApi::Value Timeline_SetClipLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setClipLens(clipId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    return applyClipLens(env, info[0].As<JsonApi::Number>().Int32Value(), &patch,
                         "timeline.setClipLens");
}

// timeline_resetClipLens(clipId) -> { clipId, changed, lens }
JsonApi::Value Timeline_ResetClipLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetClipLens(clipId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyClipLens(env, info[0].As<JsonApi::Number>().Int32Value(), nullptr,
                         "timeline.resetClipLens");
}

// timeline_setTrackLens(trackId, regionId, params) -> { trackId, regionId, changed, explicit, lens }
JsonApi::Value Timeline_SetTrackLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackLens(trackId: number, regionId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[2].As<JsonApi::Object>();
    return applyTrackLens(env, info[0].As<JsonApi::Number>().Int32Value(),
                          info[1].As<JsonApi::Number>().Int32Value(), &patch,
                          "timeline.setTrackLens");
}

// timeline_resetTrackLens(trackId, regionId) -> { trackId, regionId, changed, explicit, lens }
JsonApi::Value Timeline_ResetTrackLens(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetTrackLens(trackId: number, regionId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyTrackLens(env, info[0].As<JsonApi::Number>().Int32Value(),
                          info[1].As<JsonApi::Number>().Int32Value(), nullptr,
                          "timeline.resetTrackLens");
}

// timeline_setTrackRoam(trackId, params) -> { trackId, changed, roam }
JsonApi::Value Timeline_SetTrackRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setTrackRoam(trackId: number, params: object)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object patch = info[1].As<JsonApi::Object>();
    return applyTrackRoam(env, info[0].As<JsonApi::Number>().Int32Value(), &patch,
                          "timeline.setTrackRoam");
}

// timeline_resetTrackRoam(trackId) -> { trackId, changed, roam }
JsonApi::Value Timeline_ResetTrackRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_resetTrackRoam(trackId: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return applyTrackRoam(env, info[0].As<JsonApi::Number>().Int32Value(), nullptr,
                          "timeline.resetTrackRoam");
}

// timeline_getLensRoam({ clipIds?, sources?: [{trackId, regionId}], trackIds? })
//   -> { clips:   [{ clipId, lens, keys }],
//        sources: [{ trackId, regionId, explicit, lens, hitCurve, zones }],
//        tracks:  [{ trackId, roam, keys, sweep, parentTrackId, masks }],
//        missing: { clipIds: [], sources: [], trackIds: [] } }
// `lens`/`roam` are the static bases (what the UI edits). A source with no
// entry reports the value it renders with (newContentDefault) and
// explicit=false. Ids that do not resolve go to `missing`, never a hole.
JsonApi::Value Timeline_GetLensRoam(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env,
            "timeline_getLensRoam({ clipIds?: number[], sources?: {trackId, regionId}[], trackIds?: number[] })")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    JsonApi::Object sel = info[0].As<JsonApi::Object>();
    auto arrayOf = [&](const char* key) -> JsonApi::Array {
        if (sel.Has(key) && sel.Get(key).IsArray()) return sel.Get(key).As<JsonApi::Array>();
        return JsonApi::Array::New(env);
    };

    JsonApi::Array clips = JsonApi::Array::New(env), sources = JsonApi::Array::New(env),
                   tracks = JsonApi::Array::New(env);
    JsonApi::Array missClips = JsonApi::Array::New(env), missSources = JsonApi::Array::New(env),
                   missTracks = JsonApi::Array::New(env);
    uint32_t nc = 0, ns = 0, nt = 0, mc = 0, ms = 0, mt = 0;

    JsonApi::Array clipIds = arrayOf("clipIds");
    for (uint32_t i = 0; i < clipIds.Length(); ++i) {
        JsonApi::Value v = clipIds.Get(i);
        const int id = v.IsNumber() ? v.As<JsonApi::Number>().Int32Value() : -1;
        const Clip* c = id >= 0 ? g_timeline->getClip(id) : nullptr;
        if (!c) { missClips.Set(mc++, v); continue; }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("clipId", JsonApi::Number::New(env, id));
        e.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(c->lens.base)));
        e.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(c->lens, "keys").at("keys")));
        clips.Set(nc++, e);
    }

    JsonApi::Array srcSel = arrayOf("sources");
    for (uint32_t i = 0; i < srcSel.Length(); ++i) {
        JsonApi::Value v = srcSel.Get(i);
        const TrackInfo* t = nullptr;
        int trackId = -1, regionId = -1;
        if (v.IsObject()) {
            JsonApi::Object so = v.As<JsonApi::Object>();
            if (so.Get("trackId").IsNumber())  trackId  = so.Get("trackId").As<JsonApi::Number>().Int32Value();
            if (so.Get("regionId").IsNumber()) regionId = so.Get("regionId").As<JsonApi::Number>().Int32Value();
            t = g_timeline->getTrack(trackId);
        }
        if (!t || t->type != TrackInfo::Type::Pattern || !g_timeline->getRegion(regionId)) {
            missSources.Set(ms++, v);
            continue;
        }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("trackId",  JsonApi::Number::New(env, trackId));
        e.Set("regionId", JsonApi::Number::New(env, regionId));
        e.Set("explicit", JsonApi::Boolean::New(env, t->trackLens.count(regionId) != 0));
        e.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
            lensroam::resolveSourceLens(*t, regionId))));
        // P8: the hit curve and its zones (an absent entry: none, the defaults).
        {
            const auto it = t->trackLens.find(regionId);
            const LensTrack entry = it != t->trackLens.end() ? it->second : LensTrack{};
            e.Set("hitCurve", opaqueJsonToValue(env,
                lensroam::lensTrackToJson(entry, "hitCurve").at("hitCurve")));
            e.Set("zones", opaqueJsonToValue(env, lensroam::noteZonesToJson(entry.zones)));
        }
        sources.Set(ns++, e);
    }

    JsonApi::Array trackIds = arrayOf("trackIds");
    for (uint32_t i = 0; i < trackIds.Length(); ++i) {
        JsonApi::Value v = trackIds.Get(i);
        const TrackInfo* t = v.IsNumber() ? g_timeline->getTrack(v.As<JsonApi::Number>().Int32Value())
                                          : nullptr;
        if (!t) { missTracks.Set(mt++, v); continue; }
        JsonApi::Object e = JsonApi::Object::New(env);
        e.Set("trackId", JsonApi::Number::New(env, t->id));
        e.Set("roam", opaqueJsonToValue(env, lensroam::roamParamsToJson(t->roam.base)));
        e.Set("keys", opaqueJsonToValue(env, lensroam::roamTrackToJson(t->roam).at("keys")));
        // P11: the track's Sweep keys (Lens channels, TimelineTicks).
        e.Set("sweep", opaqueJsonToValue(env, lensroam::sweepTrackToJson(t->sweep).at("keys")));
        // Motion view: video effect param keys (uid + params index, TimelineTicks).
        e.Set("fxKeys", opaqueJsonToValue(env, lensroam::fxKeysToJson(t->fxKeys)));
        // Motion view: the parent (-1 = none / dangling / self) and the masks ([] = none).
        e.Set("parentTrackId", JsonApi::Number::New(env, reportedParentTrackId(*t)));
        e.Set("masks", opaqueJsonToValue(env, lensroam::masksToJson(t->roam.masks)));
        // Clones: -1 = an ordinary track; a Clone also carries its settings
        // (Motion view's Trail rows read the opacity keys from here).
        e.Set("cloneOf", JsonApi::Number::New(env, t->cloneOf));
        if (t->isClone()) e.Set("clone", cloneToJs(env, *t));
        tracks.Set(nt++, e);
    }

    JsonApi::Object missing = JsonApi::Object::New(env);
    missing.Set("clipIds", missClips);
    missing.Set("sources", missSources);
    missing.Set("trackIds", missTracks);
    JsonApi::Object out = JsonApi::Object::New(env);
    out.Set("clips", clips);
    out.Set("sources", sources);
    out.Set("tracks", tracks);
    out.Set("missing", missing);
    return out;
}

// ─── Lens + Roam P8: per-note overrides, hit curve, presets ──────────────────
// docs/XLETH_LENS_ROAM_SPEC.md. Same contract as the P3 setters above: one
// UndoManager command per call, built only when something changes; STRICT
// parsing (unknown field, wrong type, non-finite number, unknown enum string
// or an id that does not resolve rejects the whole call, so the four-layer
// bridge cannot swallow a typo); the post-state comes back so the caller
// never refetches.
//
// Notes are addressed by the spec's override key {patternId, noteId} (note
// ids are unique only inside one pattern), so one call can span several
// patterns (a Reel lane selection) and still be ONE undo step.

namespace {

const char* noteLensModeOf(const LensNoteOverridePtr& o) {
    if (!o) return "Follow";
    return o->mode == LensOverrideMode::Own ? "Own" : "Nudge";
}

bool isIntegral(const nlohmann::json& v) {
    return v.is_number_integer() || v.is_number_unsigned()
        || (v.is_number_float() && std::isfinite(v.get<double>())
            && v.get<double>() == std::floor(v.get<double>()));
}

// [{patternId, noteId}, ...] -> refs. Every ref must name an existing note.
bool parseNoteRefs(const nlohmann::json& arr, std::vector<NoteLensRef>& out, std::string& err) {
    if (!arr.is_array()) { err = "notes must be an array of {patternId, noteId}"; return false; }
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "notes[" + std::to_string(i) + "]";
        if (!e.is_object()) { err = at + " must be {patternId, noteId}"; return false; }
        for (auto it = e.begin(); it != e.end(); ++it) {
            if (it.key() != "patternId" && it.key() != "noteId") {
                err = at + ": unknown field '" + it.key() + "' (patternId, noteId)";
                return false;
            }
        }
        if (!e.contains("patternId") || !isIntegral(e["patternId"])
            || !e.contains("noteId") || !isIntegral(e["noteId"])) {
            err = at + ": patternId and noteId must be integers";
            return false;
        }
        NoteLensRef r;
        r.patternId = static_cast<int>(e["patternId"].get<double>());
        r.noteId    = static_cast<int>(e["noteId"].get<double>());
        if (r.noteId <= 0) {   // not an address (old data); the renderer never plays it
            err = at + ": noteId must be > 0";
            return false;
        }
        const Pattern* p = g_timeline->getPattern(r.patternId);
        bool found = false;
        if (p) for (const PatternNote& n : p->notes) if (n.id == r.noteId) { found = true; break; }
        if (!found) {
            err = at + ": no note " + std::to_string(r.noteId) + " in pattern "
                + std::to_string(r.patternId);
            return false;
        }
        out.push_back(r);
    }
    if (out.empty()) { err = "notes is empty"; return false; }
    return true;
}

// A Lens / Roam / Sweep key's optional `interp` and, for a Bezier key, its
// optional `bez` handles [x1, y1, x2, y2] (missing = the default ease-in-out).
// Strict: an unknown interp, or a `bez` that is not four finite numbers, is an
// error. `bez` on a non-Bezier key is accepted and ignored (a key switched to
// Linear may still carry its old handles), so it never makes two keys differ.
bool parseKeyInterp(const nlohmann::json& e, const std::string& at,
                    xleth::keycurve::Interp& interp, xleth::keycurve::BezierHandles& bez,
                    std::string& err) {
    interp = xleth::keycurve::Interp::Linear;
    bez    = xleth::keycurve::BezierHandles{};
    if (e.contains("interp")) {
        const std::string in = e["interp"].is_string() ? e["interp"].get<std::string>() : "";
        if      (in == "Hold")    interp = xleth::keycurve::Interp::Hold;
        else if (in == "Linear")  interp = xleth::keycurve::Interp::Linear;
        else if (in == "EaseOut") interp = xleth::keycurve::Interp::EaseOut;
        else if (in == "Bezier")  interp = xleth::keycurve::Interp::Bezier;
        else { err = at + ": interp must be Hold | Linear | EaseOut | Bezier"; return false; }
    }
    if (e.contains("bez") && !e["bez"].is_null()) {
        xleth::keycurve::BezierHandles b;
        if (!lensroam::bezierFromJson(e["bez"], b)) {
            err = at + ": bez must be [x1, y1, x2, y2], four finite numbers";
            return false;
        }
        if (interp == xleth::keycurve::Interp::Bezier) bez = b;
    }
    return true;
}

// One note-anchored key {channel, anchor, pos, value, interp?, bez?}. Hit curves
// and note overrides hold note anchors only (Head ticks | Body fraction | Tail ticks).
bool parseNoteKey(const nlohmann::json& e, const std::string& at, LensKey& k, std::string& err) {
    if (!e.is_object()) { err = at + " must be an object"; return false; }
    for (auto it = e.begin(); it != e.end(); ++it) {
        const std::string& f = it.key();
        if (f != "channel" && f != "anchor" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
            err = at + ": unknown field '" + f + "' (channel, anchor, pos, value, interp, bez)";
            return false;
        }
    }
    const std::string ch = e.contains("channel") && e["channel"].is_string() ? e["channel"].get<std::string>() : "";
    if      (ch == "centerX")     k.channel = LensChannel::CenterX;
    else if (ch == "centerY")     k.channel = LensChannel::CenterY;
    else if (ch == "zoom")        k.channel = LensChannel::Zoom;
    else if (ch == "rotationDeg") k.channel = LensChannel::RotationDeg;
    else { err = at + ": channel must be centerX | centerY | zoom | rotationDeg"; return false; }
    const std::string an = e.contains("anchor") && e["anchor"].is_string() ? e["anchor"].get<std::string>() : "";
    if      (an == "Head") k.anchor = KeyAnchor::Head;
    else if (an == "Body") k.anchor = KeyAnchor::Body;
    else if (an == "Tail") k.anchor = KeyAnchor::Tail;
    else { err = at + ": anchor must be Head | Body | Tail"; return false; }
    if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())) {
        err = at + ": pos must be a finite number"; return false;
    }
    if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
        err = at + ": value must be a finite number"; return false;
    }
    k.pos   = e["pos"].get<double>();
    k.value = e["value"].get<double>();
    if (k.pos < 0.0) { err = at + ": pos must be >= 0"; return false; }
    if (k.anchor == KeyAnchor::Body && k.pos > 1.0) { err = at + ": a Body pos is a fraction 0..1"; return false; }
    if (k.channel == LensChannel::Zoom && !(k.value > 0.0)) { err = at + ": a zoom value must be > 0"; return false; }
    return parseKeyInterp(e, at, k.interp, k.bez, err);
}

bool parseNoteKeys(const nlohmann::json& arr, const char* what, std::vector<LensKey>& out,
                   std::string& err) {
    if (!arr.is_array()) { err = std::string(what) + " must be an array of keys"; return false; }
    for (std::size_t i = 0; i < arr.size(); ++i) {
        LensKey k;
        if (!parseNoteKey(arr[i], std::string(what) + "[" + std::to_string(i) + "]", k, err))
            return false;
        out.push_back(k);
    }
    return true;
}

// A zones PATCH {headTicks?, tailTicks?, shortNote?} over `z`.
bool parseZonesPatch(const nlohmann::json& j, xleth::keycurve::NoteZones& z, std::string& err) {
    if (!j.is_object()) { err = "zones must be an object"; return false; }
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string& f = it.key();
        if (f == "headTicks" || f == "tailTicks") {
            if (!it->is_number() || !std::isfinite(it->get<double>()) || it->get<double>() < 0.0) {
                err = "zones." + f + " must be a finite number >= 0"; return false;
            }
            (f == "headTicks" ? z.headTicks : z.tailTicks) = it->get<double>();
        } else if (f == "shortNote") {
            const std::string s = it->is_string() ? it->get<std::string>() : "";
            if      (s == "Squash") z.rule = xleth::keycurve::ShortNoteRule::Squash;
            else if (s == "Cut")    z.rule = xleth::keycurve::ShortNoteRule::Cut;
            else { err = "zones.shortNote must be Squash | Cut"; return false; }
        } else {
            err = "zones: unknown field '" + f + "' (headTicks, tailTicks, shortNote)";
            return false;
        }
    }
    return true;
}

JsonApi::Value noteLensResult(JsonApi::Env env, const std::vector<NoteLensRef>& refs, bool changed) {
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    JsonApi::Array notes = JsonApi::Array::New(env);
    uint32_t i = 0;
    for (const NoteLensRef& ref : refs) {
        const LensNoteOverridePtr o = noteLensOverrideOf(*g_timeline, ref);
        JsonApi::Object n = JsonApi::Object::New(env);
        n.Set("patternId", JsonApi::Number::New(env, ref.patternId));
        n.Set("noteId",    JsonApi::Number::New(env, ref.noteId));
        n.Set("mode",      JsonApi::String::New(env, noteLensModeOf(o)));
        n.Set("lensOverride", o ? opaqueJsonToValue(env, lensroam::lensNoteOverrideToJson(*o))
                                : env.Null());
        notes.Set(i++, n);
    }
    r.Set("notes", notes);
    return r;
}

// Runs a note command (already built) when it changes anything.
JsonApi::Value runNoteLensCommand(JsonApi::Env env, std::unique_ptr<NoteLensOverrideCommand> cmd,
                                  BridgeCallLog& log) {
    const std::vector<NoteLensRef> refs = cmd->notes();
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return noteLensResult(env, refs, changed);
}

JsonApi::Value hitCurveResult(JsonApi::Env env, int trackId, int regionId, bool changed,
                              const char* preset) {
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId",  JsonApi::Number::New(env, trackId));
    r.Set("regionId", JsonApi::Number::New(env, regionId));
    r.Set("changed",  JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto it = t ? t->trackLens.find(regionId) : std::map<int, LensTrack>::const_iterator{};
    const bool explicitEntry = t && it != t->trackLens.end();
    r.Set("explicit", JsonApi::Boolean::New(env, explicitEntry));
    r.Set("lens", opaqueJsonToValue(env, lensroam::lensParamsToJson(
        t ? lensroam::resolveSourceLens(*t, regionId) : LensParams{})));
    const LensTrack entry = explicitEntry ? it->second : LensTrack{};
    const nlohmann::json j = lensroam::lensTrackToJson(entry, "hitCurve");
    r.Set("hitCurve", opaqueJsonToValue(env, j.at("hitCurve")));
    r.Set("zones", opaqueJsonToValue(env, lensroam::noteZonesToJson(entry.zones)));
    if (preset) r.Set("preset", JsonApi::String::New(env, preset));
    return r;
}

// Validates {trackId, regionId} as a Pattern Track source; throws otherwise.
bool checkPatternSource(JsonApi::Env env, int trackId, int regionId, const char* logName) {
    const TrackInfo* t = g_timeline->getTrack(trackId);
    std::string err;
    if (!t)                                       err = "no track " + std::to_string(trackId);
    else if (t->type != TrackInfo::Type::Pattern) err = "track " + std::to_string(trackId) + " is not a Pattern track";
    else if (!g_timeline->getRegion(regionId))    err = "no region " + std::to_string(regionId);
    if (err.empty()) return true;
    JsonApi::Error::New(env, std::string(logName) + ": " + err).ThrowAsJavaScriptException();
    return false;
}

JsonApi::Value runHitCurveCommand(JsonApi::Env env, int trackId, int regionId,
                                  std::vector<LensKey> keys, const xleth::keycurve::NoteZones* zones,
                                  std::string label, const char* preset, BridgeCallLog& log) {
    auto cmd = std::make_unique<SetHitCurveCommand>(trackId, regionId, std::move(keys), zones,
                                                    *g_timeline, label);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(label + (changed ? "" : " (unchanged)"));
    return hitCurveResult(env, trackId, regionId, changed, preset);
}

void throwType(JsonApi::Env env, const std::string& msg) {
    JsonApi::TypeError::New(env, msg).ThrowAsJavaScriptException();
}

} // namespace

// timeline_setNoteLensMode(notes: [{patternId, noteId}], mode: 'Follow'|'Nudge'|'Own')
//   -> { changed, notes: [{ patternId, noteId, mode, lensOverride|null }] }
// Switching between Nudge and Own keeps the note's keys; Follow drops them
// (undo brings them back).
JsonApi::Value Timeline_SetNoteLensMode(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNoteLensMode(notes: {patternId, noteId}[], mode: 'Follow'|'Nudge'|'Own')";
    if (info.Length() < 2 || !info[0].IsArray() || !info[1].IsString()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNoteLensMode");
    std::vector<NoteLensRef> refs;
    std::string err;
    if (!parseNoteRefs(valueToJson(info[0]), refs, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
    const std::string m = info[1].As<JsonApi::String>().Utf8Value();
    NoteLensMode mode;
    if      (m == "Follow") mode = NoteLensMode::Follow;
    else if (m == "Nudge")  mode = NoteLensMode::Nudge;
    else if (m == "Own")    mode = NoteLensMode::Own;
    else { throwType(env, std::string(sig) + ": unknown mode '" + m + "'"); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensModeCommand>(refs, mode, *g_timeline), log);
}

// timeline_setNoteLensKeys(note: {patternId, noteId}, keys: [{channel, anchor, pos, value, interp?, bez?}])
//   -> { changed, notes: [one] }
// Replaces the note's keys (note anchors only). A Follow note becomes Nudge.
JsonApi::Value Timeline_SetNoteLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNoteLensKeys(note: {patternId, noteId}, keys: object[])";
    if (info.Length() < 2 || !info[0].IsObject() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNoteLensKeys");
    std::vector<NoteLensRef> refs;
    std::vector<LensKey> keys;
    std::string err;
    nlohmann::json one = nlohmann::json::array();
    one.push_back(valueToJson(info[0]));
    if (!parseNoteRefs(one, refs, err) || !parseNoteKeys(valueToJson(info[1]), "keys", keys, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensKeysCommand>(refs[0], std::move(keys),
                                                                             *g_timeline), log);
}

// timeline_setNotesLensKeys(entries: [{patternId, noteId, keys: [...]}]) -> { changed, notes }
// P9. The multi-select form of setNoteLensKeys: each listed note gets its own
// new key list, all as ONE UndoManager command (one undo step). A Follow note
// becomes Nudge; a Nudge or Own note keeps its mode.
JsonApi::Value Timeline_SetNotesLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setNotesLensKeys(entries: {patternId, noteId, keys: object[]}[])";
    if (info.Length() < 1 || !info[0].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setNotesLensKeys");
    const nlohmann::json arr = valueToJson(info[0]);
    std::vector<std::pair<NoteLensRef, std::vector<LensKey>>> entries;
    std::vector<NoteLensRef> asRefs;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "entries[" + std::to_string(i) + "]";
        if (!e.is_object() || !e.contains("keys")) { throwType(env, std::string(sig) + ": " + at + " needs patternId, noteId, keys"); return env.Undefined(); }
        nlohmann::json ref = nlohmann::json::object();
        for (auto it = e.begin(); it != e.end(); ++it) {
            if (it.key() == "keys") continue;
            ref[it.key()] = *it;   // unknown fields are rejected by parseNoteRefs
        }
        nlohmann::json one = nlohmann::json::array();
        one.push_back(ref);
        std::vector<NoteLensRef> r;
        std::vector<LensKey> keys;
        if (!parseNoteRefs(one, r, err) || !parseNoteKeys(e["keys"], (at + ".keys").c_str(), keys, err)) {
            throwType(env, std::string(sig) + ": " + err);
            return env.Undefined();
        }
        entries.emplace_back(r[0], std::move(keys));
    }
    if (entries.empty()) { throwType(env, std::string(sig) + ": entries is empty"); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<SetNoteLensKeysCommand>(entries, *g_timeline), log);
}

// timeline_getHitPresets() -> [{ name, keys: [...], zones: {headTicks, tailTicks} }]
// P9. The presets' keys, straight from model/LensHitPresets.h (the one data
// file), so the UI lists and scales them without keeping a copy.
JsonApi::Value Timeline_GetHitPresets(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    JsonApi::Array out = JsonApi::Array::New(env);
    uint32_t i = 0;
    for (const lensroam::HitPreset& p : lensroam::kHitPresets) {
        LensTrack t;
        t.keys = lensroam::hitPresetKeys(p);
        const xleth::keycurve::NoteZones z = lensroam::hitPresetZones(xleth::keycurve::NoteZones{});
        JsonApi::Object o = JsonApi::Object::New(env);
        o.Set("name", JsonApi::String::New(env, p.name));
        o.Set("keys", opaqueJsonToValue(env, lensroam::lensTrackToJson(t, "keys").at("keys")));
        JsonApi::Object zo = JsonApi::Object::New(env);
        zo.Set("headTicks", JsonApi::Number::New(env, z.headTicks));
        zo.Set("tailTicks", JsonApi::Number::New(env, z.tailTicks));
        o.Set("zones", zo);
        out.Set(i++, o);
    }
    return out;
}

// timeline_revertNotesToFollow(notes: [{patternId, noteId}]) -> { changed, notes }
JsonApi::Value Timeline_RevertNotesToFollow(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_revertNotesToFollow(notes: {patternId, noteId}[])";
    if (info.Length() < 1 || !info[0].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.revertNotesToFollow");
    std::vector<NoteLensRef> refs;
    std::string err;
    if (!parseNoteRefs(valueToJson(info[0]), refs, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
    return runNoteLensCommand(env, std::make_unique<RevertNotesToFollowCommand>(refs, *g_timeline), log);
}

// timeline_setHitCurve(trackId, regionId, curve: { keys: [...], zones?: {headTicks?, tailTicks?, shortNote?} })
//   -> { trackId, regionId, changed, explicit, lens, hitCurve, zones }
// Replaces the source's hit curve (and patches its zones). Follow and Nudge
// notes play it; Own notes never do.
JsonApi::Value Timeline_SetHitCurve(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setHitCurve(trackId: number, regionId: number, curve: { keys: object[], zones?: object })";
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsObject()) {
        throwType(env, sig); return env.Undefined();
    }
    const int trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int regionId = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setHitCurve");
    if (!checkPatternSource(env, trackId, regionId, "timeline.setHitCurve")) return env.Undefined();
    const nlohmann::json curve = valueToJson(info[2]);
    std::string err;
    for (auto it = curve.begin(); it != curve.end(); ++it) {
        if (it.key() != "keys" && it.key() != "zones") {
            throwType(env, std::string(sig) + ": unknown field '" + it.key() + "' (keys, zones)");
            return env.Undefined();
        }
    }
    std::vector<LensKey> keys;
    if (!curve.contains("keys") || !parseNoteKeys(curve["keys"], "keys", keys, err)) {
        throwType(env, std::string(sig) + ": " + (err.empty() ? "keys is required" : err));
        return env.Undefined();
    }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto entry = t->trackLens.find(regionId);
    xleth::keycurve::NoteZones zones = entry != t->trackLens.end() ? entry->second.zones
                                                                     : xleth::keycurve::NoteZones{};
    const bool hasZones = curve.contains("zones");
    if (hasZones && !parseZonesPatch(curve["zones"], zones, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    const std::string label = "Set hit curve (track=" + std::to_string(trackId)
                            + ", region=" + std::to_string(regionId) + ", "
                            + std::to_string(keys.size()) + " keys)";
    return runHitCurveCommand(env, trackId, regionId, std::move(keys), hasZones ? &zones : nullptr,
                              label, nullptr, log);
}

// timeline_applyHitPreset(trackId, regionId, name: 'Still'|'Punch'|'Punch + drift'|'Zoom pulse')
//   -> { trackId, regionId, changed, explicit, lens, hitCurve, zones, preset }
// The preset's keys come from model/LensHitPresets.h (the one data file); the
// source's head/tail lengths are set to the ones its keys are written in.
JsonApi::Value Timeline_ApplyHitPreset(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_applyHitPreset(trackId: number, regionId: number, name: string)";
    if (info.Length() < 3 || !info[0].IsNumber() || !info[1].IsNumber() || !info[2].IsString()) {
        throwType(env, sig); return env.Undefined();
    }
    const int trackId  = info[0].As<JsonApi::Number>().Int32Value();
    const int regionId = info[1].As<JsonApi::Number>().Int32Value();
    const std::string name = info[2].As<JsonApi::String>().Utf8Value();
    BridgeCallLog log("timeline.applyHitPreset");
    if (!checkPatternSource(env, trackId, regionId, "timeline.applyHitPreset")) return env.Undefined();
    const lensroam::HitPreset* preset = lensroam::findHitPreset(name.c_str());
    if (!preset) {
        std::string names;
        for (const auto& p : lensroam::kHitPresets) names += std::string(names.empty() ? "" : ", ") + p.name;
        JsonApi::Error::New(env, std::string("timeline.applyHitPreset: unknown preset '") + name
                                 + "' (" + names + ")").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    const auto entry = t->trackLens.find(regionId);
    const xleth::keycurve::NoteZones zones = lensroam::hitPresetZones(
        entry != t->trackLens.end() ? entry->second.zones : xleth::keycurve::NoteZones{});
    const std::string label = std::string("Apply hit preset '") + preset->name + "' (track="
                            + std::to_string(trackId) + ", region=" + std::to_string(regionId) + ")";
    return runHitCurveCommand(env, trackId, regionId, lensroam::hitPresetKeys(*preset), &zones,
                              label, preset->name, log);
}

// timeline_setClipLensKeys(clipId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { clipId, changed, lens, keys }
// P9. Replaces a Clip Track event's Lens keys. A clip's keys are ABSOLUTE
// (a keyed channel follows its keys, an unkeyed one holds the base) and sit on
// EventTicks: pos = ticks from the event start, so they move with the event.
// Same contract as the other setters: strict parse, one UndoManager command
// only when something changes, post-state returned.
JsonApi::Value Timeline_SetClipLensKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setClipLensKeys(clipId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setClipLensKeys");
    const int clipId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getClip(clipId)) {
        JsonApi::Error::New(env, "timeline.setClipLensKeys: no clip " + std::to_string(clipId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<LensKey> keys;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        // Reuse the note-key parser on a copy whose anchor is a placeholder it
        // accepts, then insist the real anchor was Origin.
        if (!e.is_object() || !e.contains("anchor") || !e["anchor"].is_string()
            || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a clip key is ticks from the event start)");
            return env.Undefined();
        }
        nlohmann::json asHead = e;
        asHead["anchor"] = "Head";
        LensKey k;
        if (!parseNoteKey(asHead, at, k, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        k.anchor = KeyAnchor::Origin;
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetClipLensKeysCommand>(clipId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return clipLensResult(env, clipId, changed);
}

// timeline_setTrackRoamKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { trackId, changed, roam, keys }
// P10. Replaces a track's Roam keys. Roam keys are ABSOLUTE (a keyed channel
// follows its keys, an unkeyed one holds the base) and sit on TimelineTicks:
// pos = ticks from timeline tick 0. Same contract as the other setters: strict
// parse (unknown field, unknown channel/enum, non-finite number, a scale <= 0,
// a negative pos), ONE UndoManager command only when something changes, the
// post-state returned. A drag in the UI previews locally and calls this once.
JsonApi::Value Timeline_SetTrackRoamKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackRoamKeys(trackId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackRoamKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackRoamKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<RoamKey> keys;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        if (!e.is_object()) { throwType(env, std::string(sig) + ": " + at + " must be an object"); return env.Undefined(); }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& f = it.key();
            if (f != "channel" && f != "anchor" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
                throwType(env, std::string(sig) + ": " + at + ": unknown field '" + f + "' (channel, anchor, pos, value, interp, bez)");
                return env.Undefined();
            }
        }
        RoamKey k;
        const std::string ch = e.contains("channel") && e["channel"].is_string() ? e["channel"].get<std::string>() : "";
        if      (ch == "offsetX")     k.channel = RoamChannel::OffsetX;
        else if (ch == "offsetY")     k.channel = RoamChannel::OffsetY;
        else if (ch == "scale")       k.channel = RoamChannel::Scale;
        else if (ch == "rotationDeg") k.channel = RoamChannel::RotationDeg;
        else if (ch == "scaleY")      k.channel = RoamChannel::ScaleY;
        else if (ch == "cropLeft")    k.channel = RoamChannel::CropLeft;
        else if (ch == "cropRight")   k.channel = RoamChannel::CropRight;
        else if (ch == "cropTop")     k.channel = RoamChannel::CropTop;
        else if (ch == "cropBottom")  k.channel = RoamChannel::CropBottom;
        else if (ch == "opacity")     k.channel = RoamChannel::Opacity;
        else { throwType(env, std::string(sig) + ": " + at + ": channel must be offsetX | offsetY | scale | scaleY | rotationDeg | cropLeft | cropRight | cropTop | cropBottom | opacity"); return env.Undefined(); }
        if (!e.contains("anchor") || !e["anchor"].is_string() || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a Roam key is timeline ticks)");
            return env.Undefined();
        }
        k.anchor = KeyAnchor::Origin;
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())
            || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
            throwType(env, std::string(sig) + ": " + at + ": value must be a finite number"); return env.Undefined();
        }
        k.pos   = e["pos"].get<double>();
        k.value = e["value"].get<double>();
        if ((k.channel == RoamChannel::Scale || k.channel == RoamChannel::ScaleY) && !(k.value > 0.0)) {
            throwType(env, std::string(sig) + ": " + at + ": a scale value must be > 0"); return env.Undefined();
        }
        if (k.channel == RoamChannel::Opacity && (k.value < 0.0 || k.value > 1.0)) {
            throwType(env, std::string(sig) + ": " + at + ": an opacity value must be within 0..1"); return env.Undefined();
        }
        if (k.channel >= RoamChannel::CropLeft && k.channel <= RoamChannel::CropBottom
            && (k.value < 0.0 || k.value > 0.99)) {
            throwType(env, std::string(sig) + ": " + at + ": a crop value must be within 0..0.99"); return env.Undefined();
        }
        {
            std::string err;
            if (!parseKeyInterp(e, at, k.interp, k.bez, err)) {
                throwType(env, std::string(sig) + ": " + err); return env.Undefined();
            }
        }
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackRoamKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackRoamResult(env, trackId, changed);
}

// timeline_setTrackSweepKeys(trackId, keys: [{channel, anchor: 'Origin', pos, value, interp?, bez?}])
//   -> { trackId, changed, keys }
// P11 (spec "Sweep lane"). Replaces a track's Sweep keys: a timeline-absolute
// Lens OFFSET for moves that span several notes. Channels are the Lens ones
// (centerX, centerY, zoom, rotationDeg); the keys are a LAYER on the track's
// Lens (an unkeyed channel is the layer identity: zoom x1, centre +0, rotation
// +0), blended after the note animation: zoom multiplies, centre and rotation
// add. They sit on TimelineTicks: pos = ticks from timeline tick 0. Same
// contract as every setter: strict parse (unknown field, unknown channel /
// interp, non-finite number, a zoom <= 0, a negative pos, an anchor other than
// Origin), ONE UndoManager command only when something changes, the post-state
// returned. A drag in the UI previews locally and calls this once.
JsonApi::Value Timeline_SetTrackSweepKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackSweepKeys(trackId: number, keys: {channel, anchor:'Origin', pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackSweepKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackSweepKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<LensKey> keys;
    std::string err;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        // Same trick as setClipLensKeys: the note-key parser (strict on fields,
        // channel, numbers, interp, zoom > 0) on a copy with an anchor it
        // accepts, after insisting the real anchor was Origin.
        if (!e.is_object() || !e.contains("anchor") || !e["anchor"].is_string()
            || e["anchor"].get<std::string>() != "Origin") {
            throwType(env, std::string(sig) + ": " + at + ": anchor must be 'Origin' (a Sweep key is timeline ticks)");
            return env.Undefined();
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>())
            || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        nlohmann::json asHead = e;
        asHead["anchor"] = "Head";
        LensKey k;
        if (!parseNoteKey(asHead, at, k, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        k.anchor = KeyAnchor::Origin;
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackSweepKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackSweepResult(env, trackId, changed);
}

// timeline_setTrackFxKeys(trackId, keys: [{uid, param, pos, value, interp?, bez?}])
//   -> { trackId, changed, fxKeys }
// Motion view: replaces a track's video effect param keys (the whole list). `uid` is
// a chain effect's VisualEffect::uid (timeline_getTracks lists it on each chain
// entry), `param` an animatable params[] index of that effect's type (see
// fxparam::range), `pos` timeline ticks >= 0, `value` the param's own units (held
// to its range when rendered). Strict like every setter: unknown field, wrong type,
// non-finite number, a uid not in the track's chain, a param that cannot be
// animated -> throw. ONE command only when something changes; the post-state back.
JsonApi::Value Timeline_SetTrackFxKeys(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackFxKeys(trackId: number, keys: {uid, param, pos, value, interp?, bez?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackFxKeys");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    const TrackInfo* track = g_timeline->getTrack(trackId);
    if (!track) {
        JsonApi::Error::New(env, "timeline.setTrackFxKeys: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const nlohmann::json arr = valueToJson(info[1]);
    std::vector<FxKey> keys;
    for (std::size_t i = 0; i < arr.size(); ++i) {
        const nlohmann::json& e = arr[i];
        const std::string at = "keys[" + std::to_string(i) + "]";
        if (!e.is_object()) { throwType(env, std::string(sig) + ": " + at + " must be an object"); return env.Undefined(); }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& f = it.key();
            if (f != "uid" && f != "param" && f != "pos" && f != "value" && f != "interp" && f != "bez") {
                throwType(env, std::string(sig) + ": " + at + ": unknown field '" + f + "' (uid, param, pos, value, interp, bez)");
                return env.Undefined();
            }
        }
        FxKey k;
        // JS numbers arrive as doubles: accept any whole number.
        auto wholeNumber = [&](const char* f, int& out) {
            if (!e.contains(f) || !e[f].is_number()) return false;
            const double d = e[f].get<double>();
            if (!std::isfinite(d) || d != std::floor(d) || std::fabs(d) > 1e9) return false;
            out = static_cast<int>(d);
            return true;
        };
        if (!wholeNumber("uid", k.uid) || !wholeNumber("param", k.param)) {
            throwType(env, std::string(sig) + ": " + at + ": uid and param must be integers"); return env.Undefined();
        }
        const VisualEffect* fx = nullptr;
        for (const VisualEffect& c : track->visualEffectChain) if (c.uid == k.uid) { fx = &c; break; }
        double lo = 0.0, hi = 1.0;
        if (!fx) { throwType(env, std::string(sig) + ": " + at + ": no effect with that uid in the track's chain"); return env.Undefined(); }
        if (!fxparam::range(static_cast<int>(fx->type), k.param, lo, hi)) {
            throwType(env, std::string(sig) + ": " + at + ": that param cannot be animated"); return env.Undefined();
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !std::isfinite(e["pos"].get<double>()) || e["pos"].get<double>() < 0.0) {
            throwType(env, std::string(sig) + ": " + at + ": pos must be a finite number >= 0"); return env.Undefined();
        }
        if (!e.contains("value") || !e["value"].is_number() || !std::isfinite(e["value"].get<double>())) {
            throwType(env, std::string(sig) + ": " + at + ": value must be a finite number"); return env.Undefined();
        }
        k.pos   = e["pos"].get<double>();
        k.value = e["value"].get<double>();
        std::string err;
        if (!parseKeyInterp(e, at, k.interp, k.bez, err)) { throwType(env, std::string(sig) + ": " + err); return env.Undefined(); }
        keys.push_back(k);
    }
    auto cmd = std::make_unique<SetTrackFxKeysCommand>(trackId, std::move(keys), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    return trackFxKeysResult(env, trackId, changed);
}

// ─── Motion view: Parent and Masks (docs/XLETH_MOTION_VIEW_DESIGN.md 3.1) ────
// Same contract as every Lens/Roam setter: STRICT parse (unknown field, wrong
// type, non-finite number -> throw), ONE UndoManager command built only when
// something changes, g_previewDirty, the post-state returned. SEMANTIC refusals
// (a loop, a chain deeper than 4, the track itself, an unknown track) are not
// errors: they return changed:false plus `rejected`.

namespace {

const char* const kRoamChannelNames[kLensRoamChannels] = {
    "offsetX", "offsetY", "scale", "rotationDeg", "scaleY", "cropLeft", "cropRight", "cropTop", "cropBottom",
    "opacity" };

JsonApi::Array roamChannelList(JsonApi::Env env, const bool (&flags)[kLensRoamChannels]) {
    JsonApi::Array a = JsonApi::Array::New(env);
    uint32_t n = 0;
    for (int c = 0; c < kLensRoamChannels; ++c)
        if (flags[c]) a.Set(n++, JsonApi::String::New(env, kRoamChannelNames[c]));
    return a;
}

} // namespace

// timeline_setTrackParent(trackId, parentTrackId /* -1 = none */, opts?)
//   opts (strict): { keepOnScreen?: boolean, tick?: number >= 0 }
//   -> { trackId, changed, parentTrackId, roam, keys, compensated: string[],
//        uncompensated: string[], rejected?: 'unknown_track'|'self'|'cycle'|'too_deep',
//        keepOnScreenSkipped?: 'not_placed' }
// keepOnScreen (R6): the child's Roam BASE is solved at `tick` (default 0) so
// its on-screen centre, scale and rotation stay put under the new chain; only
// UNKEYED channels change (offset as a pair). `compensated` lists the channels
// kept, `uncompensated` the ones that could not be (keyed). A child with no
// placement at that tick has nothing to keep: both lists are empty and
// keepOnScreenSkipped = 'not_placed'. Setting the parent it already has is a
// no-op (changed:false) even with keepOnScreen.
JsonApi::Value Timeline_SetTrackParent(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackParent(trackId: number, parentTrackId: number /* -1 = none */, "
                      "opts?: { keepOnScreen?: boolean, tick?: number })";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) { throwType(env, sig); return env.Undefined(); }
    const double trackD  = info[0].As<JsonApi::Number>().DoubleValue();
    const double parentD = info[1].As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(trackD) || trackD != std::floor(trackD) || std::fabs(trackD) > 2147483647.0) {
        throwType(env, std::string(sig) + ": trackId must be an integer"); return env.Undefined();
    }
    if (!std::isfinite(parentD) || parentD != std::floor(parentD) || parentD < -1.0 || parentD > 2147483647.0) {
        throwType(env, std::string(sig) + ": parentTrackId must be an integer >= -1"); return env.Undefined();
    }
    const int trackId  = static_cast<int>(trackD);
    const int parentId = static_cast<int>(parentD);
    bool   keepOnScreen = false;
    double tick = 0.0;
    if (info.Length() >= 3 && !info[2].IsUndefined() && !info[2].IsNull()) {
        if (!info[2].IsObject() || info[2].IsArray()) { throwType(env, std::string(sig) + ": opts must be an object"); return env.Undefined(); }
        const nlohmann::json opts = valueToJson(info[2]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            if (it.key() != "keepOnScreen" && it.key() != "tick") {
                throwType(env, std::string(sig) + ": unknown field '" + it.key() + "' (keepOnScreen, tick)");
                return env.Undefined();
            }
        }
        if (opts.contains("keepOnScreen")) {
            if (!opts["keepOnScreen"].is_boolean()) { throwType(env, std::string(sig) + ": keepOnScreen must be a boolean"); return env.Undefined(); }
            keepOnScreen = opts["keepOnScreen"].get<bool>();
        }
        if (opts.contains("tick")) {
            const nlohmann::json& t = opts["tick"];
            // Upper bound 2^53 (exact integers in a double): the solve casts the
            // tick to int64, which is undefined past its range.
            if (!t.is_number() || !std::isfinite(t.get<double>()) || t.get<double>() < 0.0
                || t.get<double>() > 9007199254740992.0) {
                throwType(env, std::string(sig) + ": tick must be a finite number in [0, 2^53]"); return env.Undefined();
            }
            tick = t.get<double>();
        }
    }
    BridgeCallLog log("timeline.setTrackParent");

    bool compensated[kLensRoamChannels]   = {};
    bool uncompensated[kLensRoamChannels] = {};
    bool changed = false;
    bool notPlaced = false;
    const parentmath::ParentReject reject = parentmath::validateParent(*g_timeline, trackId, parentId);
    std::string what = "rejected";
    // Clones: a Trail clone always follows its source; it can be neither a
    // parent nor a child (Motion view spec "Parent").
    const TrackInfo* trailChild  = g_timeline->getTrack(trackId);
    const TrackInfo* trailParent = parentId >= 0 ? g_timeline->getTrack(parentId) : nullptr;
    const bool trailInvolved = (trailChild && trailChild->isTrailClone())
                            || (trailParent && trailParent->isTrailClone());
    if (trailInvolved) {
        JsonApi::Value base0 = trackRoamResult(env, trackId, false);
        JsonApi::Object r0 = base0.As<JsonApi::Object>();
        r0.Set("parentTrackId", JsonApi::Number::New(env, trailChild ? reportedParentTrackId(*trailChild) : -1));
        r0.Set("compensated",   roamChannelList(env, compensated));
        r0.Set("uncompensated", roamChannelList(env, uncompensated));
        r0.Set("rejected", JsonApi::String::New(env, "trail_clone"));
        log.done("rejected (trail_clone)");
        return r0;
    }
    if (reject == parentmath::ParentReject::None) {
        const TrackInfo* t = g_timeline->getTrack(trackId);
        if (t && t->parentTrackId != parentId) {
            std::optional<RoamParams> newBase;
            if (keepOnScreen) {
                const parentmath::KeepOnScreen k = parentmath::keepOnScreen(*g_timeline, trackId, parentId, tick);
                if (k.placed) {
                    newBase = k.solve.base;
                    for (int c = 0; c < kLensRoamChannels; ++c) {
                        compensated[c]   = k.solve.compensated[c];
                        uncompensated[c] = k.solve.uncompensated[c];
                    }
                } else {
                    notPlaced = true;
                }
            }
            auto cmd = std::make_unique<SetTrackParentCommand>(trackId, parentId, *g_timeline, newBase);
            what = cmd->describe();
            if (cmd->changesAnything()) {
                g_undoManager->execute(std::move(cmd), *g_timeline);
                changed = true;
                g_previewDirty = true;
            }
        } else {
            what = "unchanged";
        }
    }
    JsonApi::Value base = trackRoamResult(env, trackId, changed);
    JsonApi::Object r = base.As<JsonApi::Object>();
    const TrackInfo* after = g_timeline->getTrack(trackId);
    r.Set("parentTrackId", JsonApi::Number::New(env, after ? reportedParentTrackId(*after) : -1));
    r.Set("compensated",   roamChannelList(env, compensated));
    r.Set("uncompensated", roamChannelList(env, uncompensated));
    if (reject != parentmath::ParentReject::None)
        r.Set("rejected", JsonApi::String::New(env, parentmath::parentRejectToString(reject)));
    if (notPlaced) r.Set("keepOnScreenSkipped", JsonApi::String::New(env, "not_placed"));
    log.done(what + (reject != parentmath::ParentReject::None
                     ? std::string(" (") + parentmath::parentRejectToString(reject) + ")" : std::string()));
    return r;
}

// timeline_setTrackMasks(trackId, masks[]) -> { trackId, changed, masks }
// Replaces the track's whole mask list (design 2.2; strict parse:
// lensroam::masksFromJsonStrict, caps from the motion schema: 8 masks, 3..32
// vertices each, 64 per track). An unknown track throws, like every Roam
// setter. Shape keys come back sorted by pos.
JsonApi::Value Timeline_SetTrackMasks(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!lensRoamReady(env)) return env.Undefined();
    const char* sig = "timeline_setTrackMasks(trackId: number, masks: {id, name?, kind?, base, keys?, shapeKeys?}[])";
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    BridgeCallLog log("timeline.setTrackMasks");
    const int trackId = info[0].As<JsonApi::Number>().Int32Value();
    if (!g_timeline->getTrack(trackId)) {
        JsonApi::Error::New(env, "timeline.setTrackMasks: no track " + std::to_string(trackId))
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }
    std::vector<RoamMask> masks;
    std::string err;
    if (!lensroam::masksFromJsonStrict(valueToJson(info[1]), masks, err)) {
        throwType(env, std::string(sig) + ": " + err);
        return env.Undefined();
    }
    auto cmd = std::make_unique<SetTrackMasksCommand>(trackId, std::move(masks), *g_timeline);
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    const TrackInfo* t = g_timeline->getTrack(trackId);
    r.Set("masks", opaqueJsonToValue(env, lensroam::masksToJson(t ? t->roam.masks : std::vector<RoamMask>{})));
    return r;
}

// ─── Clones (docs/XLETH_CLONE_SPEC.md, model/Clone.h) ────────────────────────

namespace {

bool cloneRpcReady(JsonApi::Env env) {
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return false;
    }
    return true;
}

bool intArg(const JsonApi::Value& v, int& out, double lo = -2147483648.0, double hi = 2147483647.0) {
    if (!v.IsNumber()) return false;
    const double d = v.As<JsonApi::Number>().DoubleValue();
    if (!std::isfinite(d) || d != std::floor(d) || d < lo || d > hi) return false;
    out = static_cast<int>(d);
    return true;
}

// The next free "<source> · <Clone|Trail> N" number for a source.
int nextCloneNumber(const TrackInfo& src, CloneKind kind) {
    const std::string prefix = src.name + (kind == CloneKind::Trail ? " \xC2\xB7 Trail " : " \xC2\xB7 Clone ");
    int n = 0;
    for (const TrackInfo* c : clones::allClonesOf(*g_timeline, src.id)) {
        if (c->cloneKind != kind) continue;
        ++n;
        if (c->name.rfind(prefix, 0) == 0) {
            try { n = std::max(n, std::stoi(c->name.substr(prefix.size()))); } catch (...) {}
        }
    }
    return n + 1;
}

constexpr uint32_t kTrailTints[] = { 0xF07A2Au, 0x9B7BF0u, 0x8FE8C4u, 0xE9B949u, 0x6F8FD0u };

// Strict Trail opacity keys: [{pos >= 0, value in [0, 1], interp?, bez?}].
bool parseOpacityKeysStrict(const nlohmann::json& arr, std::vector<xleth::keycurve::Key>& out,
                            std::string& err) {
    out.clear();
    if (!arr.is_array()) { err = "opacityKeys must be an array"; return false; }
    for (const auto& e : arr) {
        if (!e.is_object()) { err = "an opacity key must be an object"; return false; }
        for (auto it = e.begin(); it != e.end(); ++it) {
            const std::string& k = it.key();
            if (k != "pos" && k != "value" && k != "interp" && k != "bez") {
                err = "unknown opacity key field '" + k + "' (pos, value, interp, bez)"; return false;
            }
        }
        if (!e.contains("pos") || !e["pos"].is_number() || !e.contains("value") || !e["value"].is_number()) {
            err = "an opacity key needs numeric pos and value"; return false;
        }
        const double pos = e["pos"].get<double>(), value = e["value"].get<double>();
        if (!std::isfinite(pos) || pos < 0.0) { err = "opacity key pos must be a finite number >= 0"; return false; }
        if (!std::isfinite(value) || value < 0.0 || value > 1.0) { err = "opacity key value must be in [0, 1]"; return false; }
        xleth::keycurve::Key key;
        key.position = xleth::keycurve::Position::timelineTicks(pos);
        key.value    = value;
        key.interp   = xleth::keycurve::Interp::Linear;
        if (e.contains("interp")) {
            if (!e["interp"].is_string()) { err = "interp must be a string"; return false; }
            const std::string s = e["interp"].get<std::string>();
            if (s == "Hold") key.interp = xleth::keycurve::Interp::Hold;
            else if (s == "Linear") key.interp = xleth::keycurve::Interp::Linear;
            else if (s == "EaseOut") key.interp = xleth::keycurve::Interp::EaseOut;
            else if (s == "Bezier") key.interp = xleth::keycurve::Interp::Bezier;
            else { err = "unknown interp '" + s + "' (Hold, Linear, EaseOut, Bezier)"; return false; }
        }
        if (e.contains("bez") && !lensroam::bezierFromJson(e["bez"], key.bez)) {
            err = "bez must be [x1, y1, x2, y2] (finite numbers)"; return false;
        }
        out.push_back(key);
    }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.position.v < b.position.v;
    });
    return true;
}

} // namespace

// timeline_addClone(sourceTrackId, kind: 'Voice'|'Trail', opts?)
//   opts (strict): { name?, autoPlace? (Voice, default true), delayTicks?, tint?, opacity? (Trail) }
//   -> { trackId, placed, track }
// The source must be a Pattern track that is not itself a Clone. The Clone is a
// video-only (visualOnly) Pattern track named "<source> · Clone N" / "· Trail N",
// placed directly under the source's Clones. A Voice clone starts from a copy of
// the source's video settings (effects, flip, ZPR, note fade, grade, corner
// radius, gap, opacity) and, with autoPlace, a layer of its own on top; its Lens
// is Linked. A Trail starts 1/8 x (number of Trails + 1) behind with the next
// tint of a fixed stack and falling opacity. One undo step.
JsonApi::Value Timeline_AddClone(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_addClone(sourceTrackId: number, kind: 'Voice'|'Trail', "
                      "opts?: { name?, autoPlace?, delayTicks?, tint?, opacity? })";
    int sourceId = -1;
    if (info.Length() < 2 || !intArg(info[0], sourceId) || !info[1].IsString()) { throwType(env, sig); return env.Undefined(); }
    CloneKind kind = CloneKind::Voice;
    if (!clones::cloneKindFromString(info[1].As<JsonApi::String>().Utf8Value(), kind)) {
        throwType(env, std::string(sig) + ": kind must be 'Voice' or 'Trail'"); return env.Undefined();
    }
    const TrackInfo* src = g_timeline->getTrack(sourceId);
    if (!src) { JsonApi::Error::New(env, "timeline.addClone: no track " + std::to_string(sourceId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (src->isClone()) { JsonApi::Error::New(env, "timeline.addClone: a Clone cannot have Clones").ThrowAsJavaScriptException(); return env.Undefined(); }
    if (src->type != TrackInfo::Type::Pattern) { JsonApi::Error::New(env, "timeline.addClone: Clones exist only for Pattern tracks").ThrowAsJavaScriptException(); return env.Undefined(); }

    TrackInfo c;
    c.type       = TrackInfo::Type::Pattern;
    c.visualOnly = true;
    c.cloneOf    = src->id;
    c.cloneKind  = kind;
    c.trackColorMode   = src->trackColorMode;
    c.trackColorSlot   = src->trackColorSlot;
    c.trackColorCustom = src->trackColorCustom;
    bool autoPlace = true;
    const int existingTrails = static_cast<int>(clones::trailClonesOf(*g_timeline, src->id).size());
    if (kind == CloneKind::Voice) {
        c.videoFlipConfig   = src->videoFlipConfig;
        c.videoOpacity      = src->videoOpacity;
        c.gapScaleOverride  = src->gapScaleOverride;
        c.cornerRadius      = src->cornerRadius;
        c.bounce            = src->bounce;
        c.pingPong          = src->pingPong;
        c.zoomPanRot        = src->zoomPanRot;
        c.slideNoteEffect   = src->slideNoteEffect;
        c.noteFade          = src->noteFade;
        c.visualEffectChain = src->visualEffectChain;
        c.colorGrade        = src->colorGrade;
        c.subdivisionFactor = src->subdivisionFactor;
    } else {
        c.trail.delayTicks = 480.0 * (existingTrails + 1);
        c.trail.tintRgb    = kTrailTints[existingTrails % (sizeof(kTrailTints) / sizeof(kTrailTints[0]))];
        c.trail.opacity    = std::max(0.3, 0.9 - 0.15 * existingTrails);
    }
    c.name = src->name + (kind == CloneKind::Trail ? " \xC2\xB7 Trail " : " \xC2\xB7 Clone ")
           + std::to_string(nextCloneNumber(*src, kind));

    if (info.Length() >= 3 && !info[2].IsUndefined() && !info[2].IsNull()) {
        if (!info[2].IsObject() || info[2].IsArray()) { throwType(env, std::string(sig) + ": opts must be an object"); return env.Undefined(); }
        const nlohmann::json opts = valueToJson(info[2]);
        for (auto it = opts.begin(); it != opts.end(); ++it) {
            const std::string& k = it.key();
            const bool voiceKey = k == "autoPlace";
            const bool trailKey = k == "delayTicks" || k == "tint" || k == "opacity";
            if (k != "name" && !voiceKey && !trailKey) { throwType(env, std::string(sig) + ": unknown field '" + k + "'"); return env.Undefined(); }
            if ((voiceKey && kind != CloneKind::Voice) || (trailKey && kind != CloneKind::Trail)) {
                throwType(env, std::string(sig) + ": '" + k + "' does not apply to a " + clones::cloneKindToString(kind) + " clone");
                return env.Undefined();
            }
        }
        if (opts.contains("name")) {
            if (!opts["name"].is_string() || opts["name"].get<std::string>().empty()) { throwType(env, std::string(sig) + ": name must be a non-empty string"); return env.Undefined(); }
            c.name = opts["name"].get<std::string>();
        }
        if (opts.contains("autoPlace")) {
            if (!opts["autoPlace"].is_boolean()) { throwType(env, std::string(sig) + ": autoPlace must be a boolean"); return env.Undefined(); }
            autoPlace = opts["autoPlace"].get<bool>();
        }
        if (opts.contains("delayTicks")) {
            const auto& d = opts["delayTicks"];
            if (!d.is_number() || !std::isfinite(d.get<double>()) || d.get<double>() < clones::kMinTrailDelayTicks
                || d.get<double>() > clones::kMaxTrailDelayTicks) { throwType(env, std::string(sig) + ": delayTicks must be in [1, 245760]"); return env.Undefined(); }
            c.trail.delayTicks = d.get<double>();
        }
        if (opts.contains("tint")) {
            if (!opts["tint"].is_string() || !clones::tintFromString(opts["tint"].get<std::string>(), c.trail.tintRgb)) {
                throwType(env, std::string(sig) + ": tint must be '#RRGGBB'"); return env.Undefined();
            }
        }
        if (opts.contains("opacity")) {
            const auto& o = opts["opacity"];
            if (!o.is_number() || !std::isfinite(o.get<double>()) || o.get<double>() < 0.0 || o.get<double>() > 1.0) {
                throwType(env, std::string(sig) + ": opacity must be in [0, 1]"); return env.Undefined();
            }
            c.trail.opacity = o.get<double>();
        }
    }

    BridgeCallLog log("timeline.addClone");
    auto cmd = std::make_unique<AddCloneCommand>(c, autoPlace, *g_timeline);
    AddCloneCommand* raw = cmd.get();
    g_undoManager->execute(std::move(cmd), *g_timeline);
    const int newId = raw->trackId();
    const bool placed = raw->placed();
    g_previewDirty = true;
    log.done(std::to_string(newId) + (placed ? " (placed)" : ""));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, newId));
    r.Set("placed",  JsonApi::Boolean::New(env, placed));
    if (const TrackInfo* t = g_timeline->getTrack(newId)) r.Set("track", trackToJs(env, *t));
    return r;
}

// timeline_setCloneSettings(trackId, patch) -> { trackId, changed, clone }
//   Voice patch (strict): { lensMode?: 'Linked'|'Own' }. Linked -> Own seeds the
//     clone's Track Lens with a copy of the source's (every source entry).
//   Trail patch (strict): { delayTicks?, tint?: '#RRGGBB', opacity?, opacityKeys? }
//     opacityKeys = the WHOLE list: [{pos >= 0, value in [0, 1], interp?, bez?}].
// A field that does not apply to the clone's kind throws. No-op = no undo entry.
JsonApi::Value Timeline_SetCloneSettings(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_setCloneSettings(trackId: number, patch: { lensMode? } | "
                      "{ delayTicks?, tint?, opacity?, opacityKeys? })";
    int trackId = -1;
    if (info.Length() < 2 || !intArg(info[0], trackId) || !info[1].IsObject() || info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) { JsonApi::Error::New(env, "timeline.setCloneSettings: no track " + std::to_string(trackId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (!t->isClone()) { JsonApi::Error::New(env, "timeline.setCloneSettings: track " + std::to_string(trackId) + " is not a Clone").ThrowAsJavaScriptException(); return env.Undefined(); }
    const nlohmann::json patch = valueToJson(info[1]);
    CloneLensMode mode = t->cloneLensMode;
    std::map<int, LensTrack> lens = t->trackLens;
    TrailSettings trail = t->trail;
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const std::string& k = it.key();
        const bool voiceKey = k == "lensMode";
        const bool trailKey = k == "delayTicks" || k == "tint" || k == "opacity" || k == "opacityKeys";
        if (!voiceKey && !trailKey) { throwType(env, std::string(sig) + ": unknown field '" + k + "'"); return env.Undefined(); }
        if ((voiceKey && !t->isVoiceClone()) || (trailKey && !t->isTrailClone())) {
            throwType(env, std::string(sig) + ": '" + k + "' does not apply to a " + clones::cloneKindToString(t->cloneKind) + " clone");
            return env.Undefined();
        }
    }
    if (patch.contains("lensMode")) {
        if (!patch["lensMode"].is_string() || !clones::cloneLensModeFromString(patch["lensMode"].get<std::string>(), mode)) {
            throwType(env, std::string(sig) + ": lensMode must be 'Linked' or 'Own'"); return env.Undefined();
        }
        if (mode == CloneLensMode::Own && t->cloneLensMode != CloneLensMode::Own) {
            if (const TrackInfo* src = clones::sourceOf(*g_timeline, *t)) lens = src->trackLens;
        }
    }
    if (patch.contains("delayTicks")) {
        const auto& d = patch["delayTicks"];
        if (!d.is_number() || !std::isfinite(d.get<double>()) || d.get<double>() < clones::kMinTrailDelayTicks
            || d.get<double>() > clones::kMaxTrailDelayTicks) { throwType(env, std::string(sig) + ": delayTicks must be in [1, 245760]"); return env.Undefined(); }
        trail.delayTicks = d.get<double>();
    }
    if (patch.contains("tint")) {
        if (!patch["tint"].is_string() || !clones::tintFromString(patch["tint"].get<std::string>(), trail.tintRgb)) {
            throwType(env, std::string(sig) + ": tint must be '#RRGGBB'"); return env.Undefined();
        }
    }
    if (patch.contains("opacity")) {
        const auto& o = patch["opacity"];
        if (!o.is_number() || !std::isfinite(o.get<double>()) || o.get<double>() < 0.0 || o.get<double>() > 1.0) {
            throwType(env, std::string(sig) + ": opacity must be in [0, 1]"); return env.Undefined();
        }
        trail.opacity = o.get<double>();
    }
    if (patch.contains("opacityKeys")) {
        std::string err;
        if (!parseOpacityKeysStrict(patch["opacityKeys"], trail.opacityKeys, err)) {
            throwType(env, std::string(sig) + ": " + err); return env.Undefined();
        }
    }
    BridgeCallLog log("timeline.setCloneSettings");
    auto cmd = std::make_unique<SetCloneSettingsCommand>(trackId, mode, std::move(lens), std::move(trail), *g_timeline);
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "unchanged");
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, trackId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    if (const TrackInfo* after = g_timeline->getTrack(trackId)) r.Set("clone", cloneToJs(env, *after));
    return r;
}

// timeline_reorderClones(sourceTrackId, cloneIds[]) -> { sourceTrackId, changed }
// cloneIds = every Clone of the source, once, in the new order. Voice clones
// renumber; pins follow their Clones. Throws on an invalid list.
JsonApi::Value Timeline_ReorderClones(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_reorderClones(sourceTrackId: number, cloneIds: number[])";
    int sourceId = -1;
    if (info.Length() < 2 || !intArg(info[0], sourceId) || !info[1].IsArray()) { throwType(env, sig); return env.Undefined(); }
    std::vector<int> ids;
    JsonApi::Array arr = info[1].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        int id = -1;
        if (!intArg(arr.Get(i), id)) { throwType(env, std::string(sig) + ": cloneIds must be integers"); return env.Undefined(); }
        ids.push_back(id);
    }
    BridgeCallLog log("timeline.reorderClones");
    auto cmd = std::make_unique<ReorderClonesCommand>(sourceId, ids, *g_timeline);
    if (!cmd->isValid()) {
        log.done("rejected");
        JsonApi::Error::New(env, "timeline.reorderClones: cloneIds must list every Clone of track "
                                 + std::to_string(sourceId) + " exactly once").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    const bool changed = cmd->changesAnything();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(changed ? "changed" : "unchanged");
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("sourceTrackId", JsonApi::Number::New(env, sourceId));
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    return r;
}

// timeline_setNotesVoicePin(notes: {patternId, noteId}[], pin: number /* -1 = Auto */)
//   -> { changed, count }   One undo step for every note. Unknown refs are skipped.
JsonApi::Value Timeline_SetNotesVoicePin(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    const char* sig = "timeline_setNotesVoicePin(notes: {patternId, noteId}[], pin: number /* -1 = Auto */)";
    int pin = -1;
    if (info.Length() < 2 || !info[0].IsArray() || !intArg(info[1], pin, -1.0, kMaxVoicePin)) { throwType(env, sig); return env.Undefined(); }
    std::vector<SetNotesVoicePinCommand::Ref> refs;
    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        JsonApi::Value v = arr.Get(i);
        if (!v.IsObject() || v.IsArray()) { throwType(env, std::string(sig) + ": each note must be {patternId, noteId}"); return env.Undefined(); }
        JsonApi::Object o = v.As<JsonApi::Object>();
        SetNotesVoicePinCommand::Ref r;
        if (!intArg(o.Get("patternId"), r.patternId) || !intArg(o.Get("noteId"), r.noteId)) {
            throwType(env, std::string(sig) + ": patternId and noteId must be integers"); return env.Undefined();
        }
        refs.push_back(r);
    }
    BridgeCallLog log("timeline.setNotesVoicePin");
    auto cmd = std::make_unique<SetNotesVoicePinCommand>(refs, pin, *g_timeline);
    const std::size_t count = cmd->noteCount();
    const bool changed = cmd->changesAnything();
    const std::string what = cmd->describe();
    if (changed) {
        g_undoManager->execute(std::move(cmd), *g_timeline);
        g_previewDirty = true;
    }
    log.done(what + (changed ? "" : " (unchanged)"));
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("changed", JsonApi::Boolean::New(env, changed));
    r.Set("count",   JsonApi::Number::New(env, static_cast<double>(count)));
    return r;
}

// timeline_getVoiceAssignment(trackId) -> { trackId, voices, cloneIds,
//   patterns: [{ patternId, notes: [{ noteId, voice, overflow }] }] }
// For a source (or any of its Clones: the answer is the source's). The engine's
// own assignment (model/Clone.h assignVoices), for the UI's parity tests and
// tools; the Reel lane uses its JS port.
JsonApi::Value Timeline_GetVoiceAssignment(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!cloneRpcReady(env)) return env.Undefined();
    int trackId = -1;
    if (info.Length() < 1 || !intArg(info[0], trackId)) { throwType(env, "timeline_getVoiceAssignment(trackId: number)"); return env.Undefined(); }
    const TrackInfo* t = g_timeline->getTrack(trackId);
    if (!t) { JsonApi::Error::New(env, "timeline.getVoiceAssignment: no track " + std::to_string(trackId)).ThrowAsJavaScriptException(); return env.Undefined(); }
    if (t->isClone()) {
        if (const TrackInfo* s = clones::sourceOf(*g_timeline, *t)) t = s;
    }
    const auto voiceClones = clones::voiceClonesOf(*g_timeline, t->id);
    JsonApi::Object r = JsonApi::Object::New(env);
    r.Set("trackId", JsonApi::Number::New(env, t->id));
    r.Set("voices",  JsonApi::Number::New(env, static_cast<double>(voiceClones.size())));
    JsonApi::Array ids = JsonApi::Array::New(env, voiceClones.size());
    for (uint32_t i = 0; i < voiceClones.size(); ++i) ids.Set(i, JsonApi::Number::New(env, voiceClones[i]->id));
    r.Set("cloneIds", ids);
    JsonApi::Array pats = JsonApi::Array::New(env);
    uint32_t np = 0;
    for (int pid : clones::patternsPlayedBy(*g_timeline, t->id)) {
        const Pattern* p = g_timeline->getPattern(pid);
        if (!p) continue;
        const auto slots = clones::assignVoices(*p, static_cast<int>(voiceClones.size()));
        JsonApi::Object po = JsonApi::Object::New(env);
        po.Set("patternId", JsonApi::Number::New(env, pid));
        JsonApi::Array notes = JsonApi::Array::New(env, p->notes.size());
        for (uint32_t i = 0; i < p->notes.size(); ++i) {
            JsonApi::Object n = JsonApi::Object::New(env);
            n.Set("noteId",   JsonApi::Number::New(env, p->notes[i].id));
            n.Set("voice",    JsonApi::Number::New(env, slots[i].voice));
            n.Set("overflow", JsonApi::Boolean::New(env, slots[i].overflow));
            notes.Set(i, n);
        }
        po.Set("notes", notes);
        pats.Set(np++, po);
    }
    r.Set("patterns", pats);
    return r;
}
