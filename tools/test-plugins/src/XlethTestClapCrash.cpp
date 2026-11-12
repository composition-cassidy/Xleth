// XlethTestClapCrash.clap - TEST ONLY, never shipped (P6, docs/PLUGIN_HOSTING_LOG.md).
// clap_entry.init dereferences null: the scanner process dies inside the very
// first CLAP call and the coordinator records the file as `crash`. The PE
// preflight passes (the DLL is x64 and exports clap_entry).
#include <clap/clap.h>

static bool CLAP_ABI crashingInit(const char*)
{
    volatile int* nowhere = nullptr;
    *nowhere = 0xC1A9;   // access violation
    return true;
}

static void CLAP_ABI noDeinit() {}

static const void* CLAP_ABI noFactory(const char*) { return nullptr; }

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT, crashingInit, noDeinit, noFactory };
