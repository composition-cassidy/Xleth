// Shim: JUCE 8 includes <pluginterfaces/vst2.x/aeffect.h> (inside `namespace Vst2 { ... }`) but no longer ships
// it. This forwards to FST 0.177.0 (third_party/fst, GPL-3.0-or-later; FST's own fst/aeffect.h defines FST2VST),
// and fills only FST's placeholder values from cited sources (../../xleth_vst2_sourced_values.h).
// No VST2 definitions are written here. JUCE also includes aeffectx.h, which forwards to this file; the guard
// makes the rename/define dance happen once.
#ifndef XLETH_FST_COMPAT_AEFFECT_H
#define XLETH_FST_COMPAT_AEFFECT_H

#define XLETH_VST2_PHASE_RENAME
#include "../../xleth_vst2_sourced_values.h"
#undef  XLETH_VST2_PHASE_RENAME

#include "../../../fst/fst/aeffect.h"

#define XLETH_VST2_PHASE_DEFINE
#include "../../xleth_vst2_sourced_values.h"
#undef  XLETH_VST2_PHASE_DEFINE

#endif // XLETH_FST_COMPAT_AEFFECT_H
