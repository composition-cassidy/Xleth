// XlethSvcPreview.cpp — Preview frame output, sync stats and preview performance setting RPC handlers.

#include "render/GridCompositor.h"
#include "video/FrameOutput.h"

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>

// Must follow the engine and Windows headers above.
#include "service/XlethSvcGlobals.h"
#include "service/XlethSvcShared.h"
#include "service/XlethSvcHelpers.h"
#include "service/XlethSvcPoster.h"
#include "service/XlethSvcProxy.h"
#include "service/XlethSvcVideoThread.h"
#include "service/XlethSvcPreview.h"

using namespace xleth::svc;

// ─────────────────────────────────────────────────────────────────────────────
// Video frame
// ─────────────────────────────────────────────────────────────────────────────

// Initialize FrameOutput with an externally-owned buffer (typically a
// SharedArrayBuffer from the renderer, wrapped in a Uint8Array view).
// After this call, the engine writes frames directly into that memory,
// giving the renderer zero-copy access.
JsonApi::Value InitFrameOutput(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 3 || !info[0].IsTypedArray() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "initFrameOutput(view: Uint8Array, width: number, height: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    JsonApi::Uint8Array view = info[0].As<JsonApi::Uint8Array>();
    int width  = info[1].As<JsonApi::Number>().Int32Value();
    int height = info[2].As<JsonApi::Number>().Int32Value();

    uint8_t* ptr = view.Data();
    size_t bytes = view.ByteLength();

    const size_t required = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u * 2u + sizeof(int32_t);
    if (bytes < required) {
        JsonApi::RangeError::New(env, "initFrameOutput: buffer too small").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // Stop the video thread before reconfiguring frameOutput. initializeExternal
    // calls FrameOutput::shutdown() internally, which frees/unmaps the backing
    // buffers; the video thread writes into a back-buffer pointer it captured
    // earlier in its tick, with no mutex (see videoThreadBody's header comment).
    // Reconfiguring underneath it corrupts whatever now owns those bytes —
    // STATUS_HEAP_CORRUPTION (0xC0000374) on the owned-vector path, an
    // ACCESS_VIOLATION on the mapped path. Same guard as InitVideoSharedMemory.
    stopVideoThread();
    frameOutput.initializeExternal(ptr, bytes, width, height);
    startVideoThread();

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    return obj;
}

// Back the FrameOutput with a Windows named file mapping. Other processes that
// open the same name see the same physical pages — the basis for zero-copy
// delivery to the Electron main process / preload when this addon runs in a
// forked worker. Control region is 64 bytes; indexOffset = W*H*4*2.
//
// capacityWidth/capacityHeight (optional) size the SECTION, which is created
// once and never resized — width/height then move the live frame around
// inside it as previewResolutionScale changes. See FrameOutput.h for why a
// named section cannot be grown once a reader holds it open.
JsonApi::Value InitVideoSharedMemory(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 3 || !info[0].IsString() || !info[1].IsNumber() || !info[2].IsNumber()) {
        JsonApi::TypeError::New(env, "initVideoSharedMemory(name: string, width: number, height: number"
                                     ", capacityWidth?: number, capacityHeight?: number)")
            .ThrowAsJavaScriptException();
        return env.Undefined();
    }

    std::string name = info[0].As<JsonApi::String>().Utf8Value();
    int width  = info[1].As<JsonApi::Number>().Int32Value();
    int height = info[2].As<JsonApi::Number>().Int32Value();
    int capW   = (info.Length() > 3 && info[3].IsNumber()) ? info[3].As<JsonApi::Number>().Int32Value() : width;
    int capH   = (info.Length() > 4 && info[4].IsNumber()) ? info[4].As<JsonApi::Number>().Int32Value() : height;

    // Stop the video thread before reconfiguring frameOutput. Otherwise
    // FrameOutput::shutdown() (called from initSharedMemory) frees the
    // backing buffers while the video thread is still dereferencing them,
    // producing an ACCESS_VIOLATION. See the fix notes for details.
    stopVideoThread();

    const bool shmOk = frameOutput.initSharedMemory(name.c_str(), width, height, capW, capH);

    // Restart the video thread regardless of success — on failure it will
    // simply idle (frameOutput.isInitialized() == false).
    startVideoThread();

    if (!shmOk) {
        JsonApi::Error::New(env, "initSharedMemory failed").ThrowAsJavaScriptException();
        return env.Undefined();
    }

    // The section's real size, not the live frame's — this is what the reader
    // must pass to MapViewOfFile so its view stays valid across every later
    // resolution change.
    const size_t totalSize = frameOutput.getRawBufferSize();
    // Bytes in ONE half of the section. The reader sizes its copy-destination
    // buffers by this, not by bufferSize, so they stay large enough when a
    // later resolution change grows the live frame.
    const size_t capacityBufferSize = static_cast<size_t>(capW) * static_cast<size_t>(capH) * 4u;

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("name",        JsonApi::String::New(env, name));
    obj.Set("capacityBufferSize", JsonApi::Number::New(env, static_cast<double>(capacityBufferSize)));
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    obj.Set("totalSize",   JsonApi::Number::New(env, static_cast<double>(totalSize)));
    return obj;
}

// preview_openMemory() → { name, bytes, version, width, height }
// Shared memory the engine creates, describes (PreviewMemory.h) and keeps the right
// size. Every later change of it is a "preview:memory" event with the same fields.
// Takes the place of initVideoSharedMemory: the preview goes to one of them.
JsonApi::Value Preview_OpenMemory(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    if (!isInitialised()) {
        JsonApi::Error::New(env, "Engine not initialised.").ThrowAsJavaScriptException();
        return env.Undefined();
    }
    if (!frameOutput.hasPreviewMemory()) {
        stopVideoThread();
        const bool drawing = g_previewCompositor && g_previewCompositorReady;
        const bool opened = openPreviewMemory(drawing ? g_previewCompositor->getWidth()  : CANVAS_W,
                                              drawing ? g_previewCompositor->getHeight() : CANVAS_H);
        startVideoThread();
        if (!opened) {
            JsonApi::Error::New(env, "The preview's memory could not be created.").ThrowAsJavaScriptException();
            return env.Undefined();
        }
    }
    return JsonApi::Value(describePreviewMemory());
}

JsonApi::Value GetFrameBuffer(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!frameOutput.isInitialized()) {
        JsonApi::Object obj = JsonApi::Object::New(env);
        obj.Set("width",  JsonApi::Number::New(env, 0));
        obj.Set("height", JsonApi::Number::New(env, 0));
        return obj;
    }

    JsonApi::ArrayBuffer ab = JsonApi::ArrayBuffer::New(
        env,
        frameOutput.getRawBuffer(),
        frameOutput.getRawBufferSize());

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("buffer",      ab);
    obj.Set("width",       JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height",      JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("bufferSize",  JsonApi::Number::New(env, frameOutput.getBufferSize()));
    obj.Set("indexOffset", JsonApi::Number::New(env, static_cast<double>(frameOutput.getIndexOffset())));
    return obj;
}

JsonApi::Value GetCurrentFrameRGBA(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (!frameOutput.isInitialized()) {
        JsonApi::Object obj = JsonApi::Object::New(env);
        obj.Set("width",  JsonApi::Number::New(env, 0));
        obj.Set("height", JsonApi::Number::New(env, 0));
        obj.Set("data",   JsonApi::Buffer<uint8_t>::New(env, 0));
        return obj;
    }

    const uint8_t* frame = frameOutput.getCurrentFrame();
    const size_t size = static_cast<size_t>(frameOutput.getBufferSize());

    // frameOutput's shm surface is native BGRA (see the [PreviewTickTiming]
    // stage-6 comment above) — the WebGL preview corrects it on the GPU, but
    // this RPC is named/contracted as RGBA and is not a per-tick hot path,
    // so it pays the swizzle here rather than leaking BGRA to whichever
    // caller eventually wires this up.
    auto out = JsonApi::Buffer<uint8_t>::New(env, size);
    uint8_t* dst = out.Data();
    for (size_t o = 0; o + 3 < size; o += 4) {
        dst[o + 0] = frame[o + 2]; // R ← B
        dst[o + 1] = frame[o + 1]; // G ← G
        dst[o + 2] = frame[o + 0]; // B ← R
        dst[o + 3] = frame[o + 3]; // A ← A
    }

    JsonApi::Object obj = JsonApi::Object::New(env);
    obj.Set("width",  JsonApi::Number::New(env, frameOutput.getWidth()));
    obj.Set("height", JsonApi::Number::New(env, frameOutput.getHeight()));
    obj.Set("data",   out);
    return obj;
}

JsonApi::Value GetCurrentFrame(const JsonApi::CallbackInfo& info)
{
    return GetCurrentFrameRGBA(info);
}

void SetVideoResolution(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();

    if (info.Length() < 2 || !info[0].IsNumber() || !info[1].IsNumber()) {
        JsonApi::TypeError::New(env, "setVideoResolution(width: number, height: number)")
            .ThrowAsJavaScriptException();
        return;
    }

    int w = info[0].As<JsonApi::Number>().Int32Value();
    int h = info[1].As<JsonApi::Number>().Int32Value();

    if (w <= 0 || h <= 0 || w > 7680 || h > 4320) {
        JsonApi::RangeError::New(env, "Resolution must be 1x1 to 7680x4320")
            .ThrowAsJavaScriptException();
        return;
    }

    // Stop the video thread before reconfiguring frameOutput. FrameOutput::
    // initialize() calls shutdown() internally, which frees ownedData_ (a heap
    // std::vector) and unmaps any existing view; the video thread writes into a
    // back-buffer pointer it captured earlier in its tick, with no mutex (see
    // videoThreadBody's header comment). Freeing it underneath that write
    // smashes the heap and the process dies at the next allocation with
    // STATUS_HEAP_CORRUPTION (0xC0000374), typically inside an unrelated RPC.
    // Same guard InitVideoSharedMemory already carries.
    //
    // Both surfaces are reconfigured while the thread is joined, so it never
    // observes the frameOutput/compositor size pair mid-transition either.
    stopVideoThread();

    if (frameOutput.hasPreviewMemory()) openPreviewMemory(w, h);
    else frameOutput.initialize(w, h);

    // [PreviewUnify] Reinitialize GPU compositor at new resolution
    if (g_previewCompositor && g_gpuDevice && g_gpuDevice->hasDevice()) {
        std::lock_guard<std::mutex> lock(g_previewCompositorMutex);
        g_previewCompositorReady = false;
        g_previewCompositor->shutdown();
        auto* device = g_gpuDevice->getDevice();
        auto* devCtx = g_gpuDevice->getContext();
        if (g_previewCompositor->init(device, devCtx, w, h)) {
            g_previewCompositorReady = true;
            g_previewCompositor->setReadbackPolicy(ReadbackPolicy::FastImmediate);
            g_previewDiag.readbackPolicyActive.store(0, std::memory_order_relaxed);
            std::fprintf(stderr, "[PreviewUnify] Compositor reinitialized %dx%d readback=FastImmediate\n", w, h);
        } else {
            std::fprintf(stderr, "[PreviewUnify] WARNING: Compositor reinit failed %dx%d\n", w, h);
        }
    }

    startVideoThread();

    std::cout << "[Bridge] video.setResolution " << w << "x" << h << "\n" << std::flush;
}

// ─────────────────────────────────────────────────────────────────────────────
// Stats
// ─────────────────────────────────────────────────────────────────────────────

JsonApi::Value GetSyncStats(const JsonApi::CallbackInfo& info)
{
    JsonApi::Env env = info.Env();
    JsonApi::Object obj = JsonApi::Object::New(env);

    StatsSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(statsMutex);
        snap = statsSnapshot;
    }

    obj.Set("avgDriftMs",   JsonApi::Number::New(env, snap.avgDriftMs));
    obj.Set("maxDriftMs",   JsonApi::Number::New(env, snap.maxDriftMs));
    obj.Set("frameDrops",   JsonApi::Number::New(env, snap.frameDrops));
    obj.Set("cacheHitRate", JsonApi::Number::New(env, snap.cacheHitRate));
    return obj;
}

// ── Preview Performance Controls ─────────────────────────────────────────────
// These settings are workstation-local (not per-project). The engine applies
// them immediately; the UI persists them to xleth-settings.json separately.

JsonApi::Value Timeline_GetPreviewResolutionScale(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Number::New(info.Env(), g_previewResolutionScale);
}

void Timeline_SetPreviewResolutionScale(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    const float scale = info[0].As<JsonApi::Number>().FloatValue();
    // An explicit manual pick always wins over the governor — see the
    // g_previewResolutionAutoMode comment in XlethSvcGlobals.h.
    // Cleared here (JS-facing entry point) rather than inside the shared apply
    // function, which the governor itself also calls and must not affect this flag.
    g_previewResolutionAutoMode.store(false, std::memory_order_relaxed);
    // Preview memory changes size with the scale, which only the video thread may
    // do while it runs.
    const bool resizesMemory = frameOutput.hasPreviewMemory();
    if (resizesMemory) stopVideoThread();
    applyPreviewResolutionScaleInternal(scale);
    if (resizesMemory) startVideoThread();
}

void Timeline_SetPreviewResolutionAutoMode(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewResolutionAutoMode.store(
        info[0].As<JsonApi::Boolean>().Value(), std::memory_order_relaxed);
}

JsonApi::Value Timeline_GetPreviewEffectsBypass(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Boolean::New(info.Env(), g_previewEffectsBypass);
}

void Timeline_SetPreviewEffectsBypass(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewEffectsBypass = info[0].As<JsonApi::Boolean>().Value();
    if (g_previewCompositor)
        g_previewCompositor->setEffectsBypass(g_previewEffectsBypass);
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Effects bypass: %s\n",
                 g_previewEffectsBypass ? "ON" : "OFF");
}

JsonApi::Value Timeline_GetPreviewPosterMode(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Boolean::New(info.Env(), g_previewPosterMode);
}

void Timeline_SetPreviewPosterMode(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsBoolean()) return;
    g_previewPosterMode = info[0].As<JsonApi::Boolean>().Value();
    // Poster mode only changes which frame collectRequests picks for grid cells;
    // no compositor re-init needed. Force a re-render so a stopped preview
    // reflects the change immediately.
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Poster mode: %s\n",
                 g_previewPosterMode ? "ON" : "OFF");

    // ── Warm-on-toggle (Option B) ────────────────────────────────────────────
    // Turning poster ON: start warming the one-poster-per-source cache in the
    // background now, so the next Play is instant (or shows only a short overlay
    // for whatever is still building). Guarded on !active so we never clobber an
    // in-flight run. Turning poster OFF: release any video hold and abandon the
    // run — live preview resumes immediately.
    if (g_previewPosterMode) {
        if (!g_posterPrepassActive.load(std::memory_order_relaxed))
            buildPosterPrepass();
    } else {
        g_previewPauseForPosterLoad.store(false);
        g_posterPrepassActive.store(false, std::memory_order_relaxed);
        std::lock_guard<std::mutex> pk(g_posterPrepassMtx);
        g_posterPrepassPending.clear();
    }
}

JsonApi::Value Timeline_GetPreviewProxyHeight(const JsonApi::CallbackInfo& info)
{
    return JsonApi::Number::New(info.Env(), g_previewProxyTargetHeight);
}

void Timeline_SetPreviewProxyHeight(const JsonApi::CallbackInfo& info)
{
    if (info.Length() < 1 || !info[0].IsNumber()) return;
    int h = info[0].As<JsonApi::Number>().Int32Value();
    // Only 480 / 720 are meaningful preview targets; clamp anything else to 720.
    if (h != 480 && h != 720) h = 720;
    if (h == g_previewProxyTargetHeight) return;

    // Engage each source's proxy at the new size, or start building it: here, since
    // the video tick's self-heal only runs during live playback. Until it is ready a
    // source keeps the proxy it has. The old-height files stay on disk and are reused
    // if the user switches back.
    {
        std::lock_guard<std::recursive_mutex> lk(syncEventsMutex);
        g_previewProxyTargetHeight = h;
        g_sourcePreviewEnqueued.clear();
        if (g_timeline)
            for (const SourceMedia* src : g_timeline->getAllSources())
                maybeEnqueueSourcePreviewProxy(src->id);
    }
    g_previewDirty = true;
    std::fprintf(stderr, "[Preview] Preview proxy target height: %dp\n",
                 g_previewProxyTargetHeight);
}
