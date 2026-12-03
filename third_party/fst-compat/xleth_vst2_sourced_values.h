// xleth_vst2_sourced_values.h - VST2 values that FST 0.177.0 leaves as placeholders, each taken from a cited
// GPL-compatible source. NOT an SDK: only names JUCE 8.0.6's VST2 host uses, and only where FST has a placeholder.
//
// Sources (both used under this project's AGPL-3.0-or-later):
//   [Carla]  falkTX/Carla @ 97a9e0740baf6df2df942495c02532a624c44682 (GPL-2.0-or-later)
//            source/includes/vestige/vestige.h  (VeSTige, (c) 2006 Javier Serrano Polo, GPL-2.0-or-later)
//            source/utils/CarlaVst2Utils.hpp
//   [vst-rs] RustAudio/vst-rs @ ab74a5682df4fc08e1f78a28fac12aad1ff5fe0b (MIT, (c) 2015 Marko Mijalkovic)
//            src/api.rs, `bitflags! ChannelFlags`
//
// How it works. This file is included TWICE by the shim (pluginterfaces/vst2.x/aeffect.h), around FST:
//   phase RENAME (before fst.h): each name is #defined to xleth_fstPlaceholder_<name>, so FST's own placeholder
//                                enumerator is declared under that private name instead;
//   phase DEFINE (after fst.h):  the rename is undone, a static_assert proves FST's value WAS a placeholder
//                                (FST_*_UNKNOWN = 100000+__LINE__, FST_FLAG_UNKNOWN = 0), and the cited value is
//                                declared under the real name, in the same namespace JUCE includes FST in (Vst2).
// If a future FST defines one of these for real, the static_assert fails and the entry must be deleted here:
// a value FST defines is never overridden.
//
// SMPTE frame rates (kVstSmpte*fps) are deliberately NOT here: they are in neither source. FST's own placeholders
// are kept, compile-only and unreachable for XLETH: JUCE writes them only inside
// `if (auto* currentPlayHead = getPlayHead())` (juce_VSTPluginFormat.cpp:2380, SMPTE at :2432-2435), and XLETH
// never installs an AudioPlayHead (no setPlayHead/AudioPlayHead anywhere in engine/, editor-host/, scanner/,
// bridge/src; AudioProcessorGraph passes its own null playhead to each node, juce_AudioProcessorGraph.cpp:864).
//
// No include guard on purpose: one file, two phases.

#if defined(XLETH_VST2_PHASE_RENAME)

#define audioMasterIdle                         xleth_fstPlaceholder_audioMasterIdle
#define audioMasterPinConnected                 xleth_fstPlaceholder_audioMasterPinConnected
#define audioMasterSetTime                      xleth_fstPlaceholder_audioMasterSetTime
#define audioMasterGetNumAutomatableParameters  xleth_fstPlaceholder_audioMasterGetNumAutomatableParameters
#define audioMasterGetParameterQuantization     xleth_fstPlaceholder_audioMasterGetParameterQuantization
#define audioMasterIOChanged                    xleth_fstPlaceholder_audioMasterIOChanged
#define audioMasterGetInputLatency              xleth_fstPlaceholder_audioMasterGetInputLatency
#define audioMasterGetOutputLatency             xleth_fstPlaceholder_audioMasterGetOutputLatency
#define audioMasterGetPreviousPlug              xleth_fstPlaceholder_audioMasterGetPreviousPlug
#define audioMasterGetNextPlug                  xleth_fstPlaceholder_audioMasterGetNextPlug
#define audioMasterWillReplaceOrAccumulate      xleth_fstPlaceholder_audioMasterWillReplaceOrAccumulate
#define audioMasterGetAutomationState           xleth_fstPlaceholder_audioMasterGetAutomationState
#define audioMasterOfflineStart                 xleth_fstPlaceholder_audioMasterOfflineStart
#define audioMasterOfflineRead                  xleth_fstPlaceholder_audioMasterOfflineRead
#define audioMasterOfflineWrite                 xleth_fstPlaceholder_audioMasterOfflineWrite
#define audioMasterOfflineGetCurrentPass        xleth_fstPlaceholder_audioMasterOfflineGetCurrentPass
#define audioMasterOfflineGetCurrentMetaPass    xleth_fstPlaceholder_audioMasterOfflineGetCurrentMetaPass
#define audioMasterSetOutputSampleRate          xleth_fstPlaceholder_audioMasterSetOutputSampleRate
#define audioMasterGetOutputSpeakerArrangement  xleth_fstPlaceholder_audioMasterGetOutputSpeakerArrangement
#define audioMasterVendorSpecific               xleth_fstPlaceholder_audioMasterVendorSpecific
#define audioMasterSetIcon                      xleth_fstPlaceholder_audioMasterSetIcon
#define audioMasterGetLanguage                  xleth_fstPlaceholder_audioMasterGetLanguage
#define audioMasterOpenWindow                   xleth_fstPlaceholder_audioMasterOpenWindow
#define audioMasterCloseWindow                  xleth_fstPlaceholder_audioMasterCloseWindow
#define effEditTop                              xleth_fstPlaceholder_effEditTop
#define effSetBypass                            xleth_fstPlaceholder_effSetBypass
#define kVstAutomationWriting                   xleth_fstPlaceholder_kVstAutomationWriting
#define kVstAutomationReading                   xleth_fstPlaceholder_kVstAutomationReading
#define kVstPinIsActive                         xleth_fstPlaceholder_kVstPinIsActive
#define kVstPinIsStereo                         xleth_fstPlaceholder_kVstPinIsStereo
#define kVstPinUseSpeaker                       xleth_fstPlaceholder_kVstPinUseSpeaker

// compile-only type completion (see the DEFINE phase): FST's flexible-array MidiKeyName is kept under this name.
#define MidiKeyName                             xleth_fstFlexible_MidiKeyName
// host-buffer completion (see the DEFINE phase): FST's flexible-array VstSpeakerArrangement kept under this name.
#define VstSpeakerArrangement                   xleth_fstFlexible_VstSpeakerArrangement
// host-buffer completion (see the DEFINE phase): FST's 80-byte VstPinProperties kept under this name.
#define VstPinProperties                        xleth_fstShort_VstPinProperties

#elif defined(XLETH_VST2_PHASE_DEFINE)

#undef audioMasterIdle
#undef audioMasterPinConnected
#undef audioMasterSetTime
#undef audioMasterGetNumAutomatableParameters
#undef audioMasterGetParameterQuantization
#undef audioMasterIOChanged
#undef audioMasterGetInputLatency
#undef audioMasterGetOutputLatency
#undef audioMasterGetPreviousPlug
#undef audioMasterGetNextPlug
#undef audioMasterWillReplaceOrAccumulate
#undef audioMasterGetAutomationState
#undef audioMasterOfflineStart
#undef audioMasterOfflineRead
#undef audioMasterOfflineWrite
#undef audioMasterOfflineGetCurrentPass
#undef audioMasterOfflineGetCurrentMetaPass
#undef audioMasterSetOutputSampleRate
#undef audioMasterGetOutputSpeakerArrangement
#undef audioMasterVendorSpecific
#undef audioMasterSetIcon
#undef audioMasterGetLanguage
#undef audioMasterOpenWindow
#undef audioMasterCloseWindow
#undef effEditTop
#undef effSetBypass
#undef kVstAutomationWriting
#undef kVstAutomationReading
#undef kVstPinIsActive
#undef kVstPinIsStereo
#undef kVstPinUseSpeaker

// FST must still have these as placeholders; otherwise its real value wins and the entry below must go.
#define XLETH_FST_IS_OPCODE_PLACEHOLDER(n) static_assert ((int) xleth_fstPlaceholder_##n >= 100000, \
    "FST now defines " #n " for real - remove it from xleth_vst2_sourced_values.h")
#define XLETH_FST_IS_FLAG_PLACEHOLDER(n)   static_assert ((int) xleth_fstPlaceholder_##n == 0, \
    "FST now defines " #n " for real - remove it from xleth_vst2_sourced_values.h")

XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterIdle);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterPinConnected);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterSetTime);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetNumAutomatableParameters);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetParameterQuantization);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterIOChanged);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetInputLatency);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetOutputLatency);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetPreviousPlug);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetNextPlug);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterWillReplaceOrAccumulate);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetAutomationState);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOfflineStart);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOfflineRead);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOfflineWrite);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOfflineGetCurrentPass);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOfflineGetCurrentMetaPass);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterSetOutputSampleRate);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetOutputSpeakerArrangement);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterVendorSpecific);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterSetIcon);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterGetLanguage);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterOpenWindow);
XLETH_FST_IS_OPCODE_PLACEHOLDER (audioMasterCloseWindow);
XLETH_FST_IS_OPCODE_PLACEHOLDER (effEditTop);
XLETH_FST_IS_OPCODE_PLACEHOLDER (effSetBypass);
XLETH_FST_IS_FLAG_PLACEHOLDER   (kVstAutomationWriting);
XLETH_FST_IS_FLAG_PLACEHOLDER   (kVstAutomationReading);
XLETH_FST_IS_FLAG_PLACEHOLDER   (kVstPinIsActive);
XLETH_FST_IS_FLAG_PLACEHOLDER   (kVstPinIsStereo);
XLETH_FST_IS_FLAG_PLACEHOLDER   (kVstPinUseSpeaker);

#undef XLETH_FST_IS_OPCODE_PLACEHOLDER
#undef XLETH_FST_IS_FLAG_PLACEHOLDER

enum
{
    audioMasterIdle                         = 3,         // [Carla] vestige.h:54
    audioMasterPinConnected                 = 4,         // [Carla] vestige.h:55
    audioMasterSetTime                      = 9,         // [Carla] vestige.h:60
    audioMasterGetNumAutomatableParameters  = 11,        // [Carla] vestige.h:62
    audioMasterGetParameterQuantization     = 12,        // [Carla] vestige.h:63
    audioMasterIOChanged                    = 13,        // [Carla] vestige.h:64
    audioMasterGetInputLatency              = 18,        // [Carla] vestige.h:69
    audioMasterGetOutputLatency             = 19,        // [Carla] vestige.h:70
    audioMasterGetPreviousPlug              = 20,        // [Carla] vestige.h:71
    audioMasterGetNextPlug                  = 21,        // [Carla] vestige.h:72
    audioMasterWillReplaceOrAccumulate      = 22,        // [Carla] vestige.h:73
    audioMasterGetAutomationState           = 24,        // [Carla] vestige.h:75
    audioMasterOfflineStart                 = 25,        // [Carla] vestige.h:76
    audioMasterOfflineRead                  = 26,        // [Carla] vestige.h:77
    audioMasterOfflineWrite                 = 27,        // [Carla] vestige.h:78
    audioMasterOfflineGetCurrentPass        = 28,        // [Carla] vestige.h:79
    audioMasterOfflineGetCurrentMetaPass    = 29,        // [Carla] vestige.h:80
    audioMasterSetOutputSampleRate          = 30,        // [Carla] vestige.h:81
    audioMasterGetOutputSpeakerArrangement  = 31,        // [Carla] CarlaVst2Utils.hpp:31 aliases it to audioMasterGetSpeakerArrangement = 31, vestige.h:83
    audioMasterVendorSpecific               = 35,        // [Carla] vestige.h:87
    audioMasterSetIcon                      = 36,        // [Carla] vestige.h:88
    audioMasterGetLanguage                  = 38,        // [Carla] vestige.h:90
    audioMasterOpenWindow                   = 39,        // [Carla] vestige.h:91
    audioMasterCloseWindow                  = 40,        // [Carla] vestige.h:92
    effEditTop                              = 20,        // [Carla] vestige.h:120
    effSetBypass                            = 44,        // [Carla] CarlaVst2Utils.hpp:61
    kVstAutomationWriting                   = (1 << 6),  // [Carla] vestige.h:156
    kVstAutomationReading                   = (1 << 7),  // [Carla] vestige.h:157
    kVstPinIsActive                         = 1,         // [vst-rs] src/api.rs:745  ChannelFlags::ACTIVE
    kVstPinIsStereo                         = (1 << 1),  // [vst-rs] src/api.rs:747  ChannelFlags::STEREO
    kVstPinUseSpeaker                       = (1 << 2)   // [vst-rs] src/api.rs:749  ChannelFlags::SPEAKER
};

// ── MidiKeyName: compile-only, unreachable for XLETH ────────────────────────────────────────────────────────
// FST 0.177.0 declares it with a flexible array member (fst.h:637-641: `char keyName[]; /* length: kVstMaxNameLen */`),
// which MSVC cannot value-initialise: JUCE's `Vst2::MidiKeyName keyName{};` (juce_VSTPluginFormat.cpp:1340) fails
// with C2466. This is the same struct with the array sized by FST's OWN documented length (kVstMaxNameLen, FST
// EXPERIMENTAL value, fst.h:432); the static_asserts prove the leading layout is FST's. No value is invented.
// Unreachable: it is used only in VSTPluginInstance::getNameForMidiNoteNumber (juce_VSTPluginFormat.cpp:1338-1347),
// and nothing in XLETH calls getNameForMidiNoteNumber (no caller in engine/, editor-host/, scanner/, bridge/src;
// GuardedPluginWrapper does not forward it, so the inner VST2 instance's override is never reached).
#undef MidiKeyName
struct MidiKeyName
{
    t_fstInt32 thisProgramIndex;
    t_fstInt32 thisKeyNumber;
    char       keyName[kVstMaxNameLen];
};
#ifdef offsetof
static_assert (offsetof (MidiKeyName, thisKeyNumber) == offsetof (xleth_fstFlexible_MidiKeyName, thisKeyNumber), "layout");
static_assert (offsetof (MidiKeyName, keyName)       == offsetof (xleth_fstFlexible_MidiKeyName, keyName),       "layout");
#endif

// ── VstSpeakerArrangement: host-side buffer capacity (plugin-visible layout unchanged) ───────────────────────
// FST 0.177.0 declares `speakers[]` as a flexible array (fst.h:548-552), so sizeof(VstSpeakerArrangement) is 8.
// JUCE 8.0.6 sizes every arrangement it builds as
//     sizeof (VstSpeakerArrangement) + (max (8, numChannels) - 8) * sizeof (VstSpeakerProperties)
// (juce_VSTCommon.h:226-233, VstSpeakerConfigurationHolder::allocate) and then writes numChannels speakers, i.e.
// JUCE assumes the struct already embeds 8 speakers. With FST's flexible array that under-allocates by
// 8 * sizeof (VstSpeakerProperties) and JUCE writes past the end of its own heap block on every VST2 load
// (queryBusIO -> effSetSpeakerArrangement, juce_VSTPluginFormat.cpp:2218-2223; again at :1362). Observed: several
// x64 plugins killed the process during the scan while a plain loader opened them fine.
// The struct below has EXACTLY FST's members and offsets (static_asserted); the only change is that the array
// carries the capacity JUCE's allocator already assumes (the 8 is JUCE's, juce_VSTCommon.h:228). The pointer a
// plugin receives, and every field it reads (type, numChannels, numChannels x VstSpeakerProperties), is the same.
// No value is invented and no field is added.
#undef VstSpeakerArrangement
struct VstSpeakerArrangement
{
    int                  type;
    int                  numChannels;
    VstSpeakerProperties speakers[8];   // capacity only - see above (juce_VSTCommon.h:228)
};
#ifdef offsetof
static_assert (offsetof (VstSpeakerArrangement, type)        == offsetof (xleth_fstFlexible_VstSpeakerArrangement, type),        "layout");
static_assert (offsetof (VstSpeakerArrangement, numChannels) == offsetof (xleth_fstFlexible_VstSpeakerArrangement, numChannels), "layout");
static_assert (offsetof (VstSpeakerArrangement, speakers)    == offsetof (xleth_fstFlexible_VstSpeakerArrangement, speakers),    "layout");
#endif

// -- VstPinProperties: host-side buffer capacity (plugin-visible layout unchanged) --
// FST 0.177.0 knows four members (fst.h:578-583), 80 bytes. JUCE puts one on the stack and hands it to the plugin
// (queryBusIO -> effGetInputProperties / effGetOutputProperties, juce_VSTPluginFormat.cpp:2236-2241). Plugins built
// against the original interface clear and fill a larger struct, so they wrote past JUCE's local: the scanner died
// with a /GS stack-cookie fastfail (0xC0000409 code 2) in queryBusIO for LABS, Scaler 3, KSHMR Essentials, TH-U
// and others, measured 2026-12-04. The struct below has EXACTLY FST's members and offsets (static_asserted) plus
// trailing capacity the host never reads. 48 bytes brings it to 128, which those plugins stay inside (measured:
// all of them scan clean with it).
#undef VstPinProperties
struct VstPinProperties
{
    char label[64];
    int  flags;
    int  arrangementType;
    char shortLabel[8];
    char xlethCapacity[48];   // capacity only - see above
};
#ifdef offsetof
static_assert (offsetof (VstPinProperties, flags)           == offsetof (xleth_fstShort_VstPinProperties, flags),           "layout");
static_assert (offsetof (VstPinProperties, arrangementType) == offsetof (xleth_fstShort_VstPinProperties, arrangementType), "layout");
static_assert (offsetof (VstPinProperties, shortLabel)      == offsetof (xleth_fstShort_VstPinProperties, shortLabel),      "layout");
#endif
static_assert (sizeof (VstPinProperties) == 128, "capacity");

#else
 #error "xleth_vst2_sourced_values.h: include it through pluginterfaces/vst2.x/aeffect.h only"
#endif
