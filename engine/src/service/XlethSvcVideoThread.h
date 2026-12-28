// XlethSvcVideoThread.h — the preview's video thread, for the service files that
// start, stop or feed it. Defined in XlethSvcVideoThread.cpp.

#pragma once

void applyPreviewResolutionScaleInternal(float scale);
void rebuildVideoEventsFromClips();
void startVideoThread();
void stopVideoThread();
