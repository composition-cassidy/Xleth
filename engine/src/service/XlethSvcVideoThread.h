// XlethSvcVideoThread.h — the preview's video thread, for the service files that
// start, stop or feed it. Defined in XlethSvcVideoThread.cpp.

#pragma once

#include <nlohmann/json.hpp>

void applyPreviewResolutionScaleInternal(float scale);
void rebuildVideoEventsFromClips();
void startVideoThread();
void stopVideoThread();

// Creates the engine's own preview memory, or changes its picture size, and sends
// "preview:memory". Only on the video thread, or while it is stopped.
bool openPreviewMemory(int width, int height);
nlohmann::json describePreviewMemory();
