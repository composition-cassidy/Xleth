// XlethSvcAutosave.h — the engine saves an open project by itself. ENGINE_API.md,
// "Saving", says when. Main thread only.

#pragma once

#include "XlethServiceJsonApi.h"

// From tick().
void autosave();

// A project was opened, or the interval changed: the next save is one interval away.
void restartAutosave();

JsonApi::Value Project_SetAutosaveInterval(const JsonApi::CallbackInfo& info);
