// Shim: JUCE 8 includes <pluginterfaces/vst2.x/aeffectx.h>. FST keeps everything in fst/fst.h (its fst/aeffectx.h
// is identical to fst/aeffect.h), so this forwards to the aeffect.h shim, which does the work exactly once.
#include "aeffect.h"
