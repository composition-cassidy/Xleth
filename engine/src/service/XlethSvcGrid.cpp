// XlethSvcGrid.cpp — Video layout and preview frame rate RPC handlers.

#include "commands/TimelineCommands.h"
#include "commands/UndoManager.h"
#include "model/Timeline.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcModelJson.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcGrid.h"

using namespace xleth::svc;

// ─── Grid Layout bridge functions ─────────────────────────────────────────────

// timeline_getGridLayout() → { columns, rows, slots, fullscreenLayers, previewFps, gapScale }
JsonApi::Value Timeline_GetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!g_timeline) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    return gridLayoutToJs(env, g_timeline->getGridLayout());
}

// timeline_setGridLayout(layout) — replaces entire grid layout, undo-tracked
void Timeline_SetGridLayout(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsObject()) {
        JsonApi::TypeError::New(env, "timeline_setGridLayout(layout: object)")
            .ThrowAsJavaScriptException();
        return;
    }
    BridgeCallLog log("timeline.setGridLayout");
    GridLayout layout = jsToGridLayout(info[0].As<JsonApi::Object>());
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetGridLayoutCommand>(std::move(layout), *g_timeline),
            *g_timeline);
    }
    log.done();
}

// timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)
// Atomically replaces the entire fullscreen layer stack.
void Timeline_SetFullscreenLayers(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsArray()) {
        JsonApi::TypeError::New(env,
            "timeline_setFullscreenLayers(layers: Array<{trackId, placement, opacity}>)")
            .ThrowAsJavaScriptException();
        return;
    }

    JsonApi::Array arr = info[0].As<JsonApi::Array>();
    std::vector<FullscreenLayer> layers;
    layers.reserve(arr.Length());
    for (uint32_t i = 0; i < arr.Length(); ++i) {
        if (!arr.Get(i).IsObject()) continue;
        layers.push_back(jsToFullscreenLayer(arr.Get(i).As<JsonApi::Object>()));
    }
    // The current UI has no per-layer zOrder concept — its only ordering signal
    // is placement + array position. Derive canonical zOrders (behind<grid<front)
    // relative to the current grid so setFullscreenLayers stores a valid global
    // ordering; the command/undo then preserve those exact values verbatim. A
    // future interleaving UI will pass explicit zOrders and skip this.
    if (!jsFullscreenLayersHaveZOrder(arr))
        assignCanonicalFullscreenZOrders(layers, g_timeline->getGridLayout().slots);

    BridgeCallLog log("timeline.setFullscreenLayers");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetFullscreenLayersCommand>(layers, *g_timeline),
            *g_timeline);
    }

    // Fullscreen layers always stream from the original — drop region proxies
    // for clips on every referenced track. Dedup by (trackId, regionId) so a
    // shared track or shared region isn't invalidated multiple times.
    std::unordered_set<int> referencedTracks;
    // A boxed (free) layer is cell-sized: it keeps its region proxies like a
    // grid cell did, so moving or arranging layers never churns them.
    for (const auto& fl : layers) {
        if (fl.trackId >= 0 && !fl.hasBox) referencedTracks.insert(fl.trackId);
    }
    if (!referencedTracks.empty()) {
        std::unordered_set<int> seenRegions;
        for (const Clip* c : g_timeline->getAllClips()) {
            if (!c || !referencedTracks.count(c->trackId)) continue;
            if (!seenRegions.insert(c->regionId).second) continue;
            invalidateRegionProxy(c->regionId);
        }
    }

    log.done("count=" + std::to_string(layers.size()));
}

// timeline_setPlacementZOrder(trackId, zOrder)
// Sets the single, globally-comparable compositing zOrder for a track's video
// placement — grid slot OR fullscreen layer — in one undo step. This is the
// engine entry point a future Video-tab reorder UI calls to slide a fullscreen
// layer between two grid cells (or reorder grid cells). Compositing order only;
// unrelated to timeline_setTrackOrder (audio/mixer arrangement).
void Timeline_SetPlacementZOrder(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPlacementZOrder(trackId: number, zOrder: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int trackId = info[0].As<JsonApi::Number>().Int32Value();
    int zOrder  = info[1].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPlacementZOrder");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPlacementZOrderCommand>(trackId, zOrder, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(trackId) + " z=" + std::to_string(zOrder));
}

// timeline_setPreviewFps(fps)
void Timeline_SetPreviewFps(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised() || !g_timeline || !g_undoManager) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return;
    }
    if (info.Length() < 1 || !info[0].IsNumber()) {
        JsonApi::TypeError::New(env, "timeline_setPreviewFps(fps: number)")
            .ThrowAsJavaScriptException();
        return;
    }
    int fps = info[0].As<JsonApi::Number>().Int32Value();
    BridgeCallLog log("timeline.setPreviewFps");
    {
        std::lock_guard<std::recursive_mutex> lock(syncEventsMutex);
        g_undoManager->execute(
            std::make_unique<SetPreviewFpsCommand>(fps, *g_timeline),
            *g_timeline);
    }
    log.done(std::to_string(fps));
}
