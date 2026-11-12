// XlethTestClapGain.clap - TEST ONLY, never shipped (P6, docs/PLUGIN_HOSTING_LOG.md).
// The CLAP host's conformance target: a stereo gain effect with params (Gain in
// dB, plus a hidden stepped "Latency" switch), state, latency (64 samples, or
// 256 with the switch on - the audio really is delayed by it), audio-ports and
// timer-support. Changing "Latency" while active calls host->request_restart();
// activate() applies it and reports host latency.changed(). Every call is checked
// against CLAP's thread annotations with the host's thread-check AND the OS thread
// id seen in init(); the totals are logged through the host on destroy.
#include <clap/clap.h>
#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr clap_id  kGain = 0, kLatency = 1, kPeak = 2;   // Peak: read-only, plugin → host
constexpr uint32_t kMaxLatency = 256;

struct Gain
{
    clap_plugin_t                     plugin{};
    const clap_host_t*                host = nullptr;
    const clap_host_thread_check_t*   threads = nullptr;
    const clap_host_log_t*            log = nullptr;
    const clap_host_latency_t*        hostLatency = nullptr;
    const clap_host_timer_support_t*  timers = nullptr;
    DWORD                             mainThread = 0;
    std::atomic<double>               gainDb{ 0.0 }, latencyMode{ 0.0 }, peak{ 0.0 };
    uint32_t                          activeLatency = 64;
    bool                              active = false;
    float                             delay[2][kMaxLatency] = {};
    uint32_t                          writePos = 0;
    std::atomic<int>                  violations{ 0 };
    int                               callbacks = 0, timerTicks = 0, restartsAsked = 0;
    clap_id                           timerId = CLAP_INVALID_ID;
    bool                              saidFirstProcess = false;

    void say(clap_log_severity s, const char* text) const { if (log) log->log(host, s, text); }

    void mainOnly(const char* what)
    {
        const bool ok = GetCurrentThreadId() == mainThread && threads && threads->is_main_thread(host);
        if (ok) return;
        ++violations;
        char line[160];   // logged only on the real main thread, never from the audio thread
        std::snprintf(line, sizeof line, "VIOLATION: %s is [main-thread]", what);
        if (GetCurrentThreadId() == mainThread) say(CLAP_LOG_HOST_MISBEHAVING, line);
    }
    void audioOnly() { if (!threads || !threads->is_audio_thread(host)) ++violations; }
    uint32_t latencyFor(double mode) const { return mode >= 0.5 ? 256u : 64u; }

    void apply(const clap_input_events_t* in)
    {
        for (uint32_t i = 0, n = in->size(in); i < n; ++i)
        {
            const auto* h = in->get(in, i);
            if (h->space_id != CLAP_CORE_EVENT_SPACE_ID || h->type != CLAP_EVENT_PARAM_VALUE) continue;
            const auto* e = reinterpret_cast<const clap_event_param_value_t*>(h);
            if (e->param_id == kGain) gainDb = e->value;
            if (e->param_id == kLatency)
            {
                latencyMode = e->value;
                // Latency may only change in activate(): ask for a restart.
                if (active && latencyFor(e->value) != activeLatency) { host->request_restart(host); ++restartsAsked; }
            }
        }
    }
};

Gain* self(const clap_plugin_t* p) { return static_cast<Gain*>(p->plugin_data); }

// ── params ──
uint32_t CLAP_ABI paramCount(const clap_plugin_t* p) { self(p)->mainOnly("params.count"); return 3; }

bool CLAP_ABI paramInfo(const clap_plugin_t* p, uint32_t index, clap_param_info_t* info)
{
    self(p)->mainOnly("params.get_info");
    if (index > 2) return false;
    static const uint32_t flags[] = { CLAP_PARAM_IS_AUTOMATABLE, CLAP_PARAM_IS_HIDDEN | CLAP_PARAM_IS_STEPPED,
                                      CLAP_PARAM_IS_READONLY };
    std::memset(info, 0, sizeof *info);
    info->id = index;
    info->flags = flags[index];
    std::snprintf(info->name, sizeof info->name, index == kGain ? "Gain" : index == kLatency ? "Latency" : "Peak");
    info->min_value = index == kGain ? -60.0 : 0.0;
    info->max_value = index == kGain ? 12.0 : 1.0;   // defaults all 0: 0 dB / 64 samples / silence
    return true;
}

bool CLAP_ABI paramValue(const clap_plugin_t* p, clap_id id, double* v)
{
    self(p)->mainOnly("params.get_value");
    if (id <= 2) *v = id == kGain ? self(p)->gainDb.load() : id == kLatency ? self(p)->latencyMode.load() : self(p)->peak.load();
    return id <= 2;
}

bool CLAP_ABI valueToText(const clap_plugin_t* p, clap_id id, double v, char* out, uint32_t cap)
{
    self(p)->mainOnly("params.value_to_text");
    if (id == kGain) std::snprintf(out, cap, "%.1f dB", v);
    else if (id == kLatency) std::snprintf(out, cap, "%u samples", self(p)->latencyFor(v));
    else std::snprintf(out, cap, "%.3f", v);
    return id <= 2;
}

bool CLAP_ABI textToValue(const clap_plugin_t* p, clap_id id, const char* text, double* v)
{
    self(p)->mainOnly("params.text_to_value");
    if (id <= 1) *v = std::atof(text);
    return id <= 1;   // Peak is read-only
}

void CLAP_ABI paramFlush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*)
{
    auto* g = self(p);
    if (g->active) g->audioOnly(); else g->mainOnly("params.flush (inactive)");   // [active ? audio : main]
    g->apply(in);
}

const clap_plugin_params_t kParams{ paramCount, paramInfo, paramValue, valueToText, textToValue, paramFlush };

// ── state: "XCG1" + gain dB + latency mode ──
bool CLAP_ABI stateSave(const clap_plugin_t* p, const clap_ostream_t* s)
{
    self(p)->mainOnly("state.save");
    unsigned char buf[20];
    const double v[2] = { self(p)->gainDb, self(p)->latencyMode };
    std::memcpy(buf, "XCG1", 4), std::memcpy(buf + 4, v, 16);
    for (int64_t done = 0, n = 0; done < 20; done += n)   // the host may take less per call
        if ((n = s->write(s, buf + done, 20 - done)) <= 0) return false;
    return true;
}

bool CLAP_ABI stateLoad(const clap_plugin_t* p, const clap_istream_t* s)
{
    self(p)->mainOnly("state.load");
    unsigned char buf[20];
    for (int64_t done = 0, n = 0; done < 20; done += n)   // partial reads; 0 = end of file
        if ((n = s->read(s, buf + done, 20 - done)) <= 0) return false;
    if (std::memcmp(buf, "XCG1", 4) != 0) return false;
    double v[2];
    std::memcpy(v, buf + 4, 16);
    self(p)->gainDb = v[0], self(p)->latencyMode = v[1];
    return true;
}

const clap_plugin_state_t kState{ stateSave, stateLoad };

// ── latency / audio ports / timers ──
uint32_t CLAP_ABI latencyGet(const clap_plugin_t* p) { self(p)->mainOnly("latency.get"); return self(p)->activeLatency; }
const clap_plugin_latency_t kLatencyExt{ latencyGet };

uint32_t CLAP_ABI portCount(const clap_plugin_t* p, bool) { self(p)->mainOnly("audio_ports.count"); return 1; }

bool CLAP_ABI portGet(const clap_plugin_t* p, uint32_t index, bool, clap_audio_port_info_t* info)
{
    self(p)->mainOnly("audio_ports.get");
    if (index != 0) return false;
    *info = { 0, "Main", CLAP_AUDIO_PORT_IS_MAIN, 2, CLAP_PORT_STEREO, CLAP_INVALID_ID };
    return true;
}
const clap_plugin_audio_ports_t kPorts{ portCount, portGet };

void CLAP_ABI onTimer(const clap_plugin_t* p, clap_id) { self(p)->mainOnly("on_timer"); ++self(p)->timerTicks; }
const clap_plugin_timer_support_t kTimer{ onTimer };

// ── plugin ──
bool CLAP_ABI init(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainThread = GetCurrentThreadId();
    g->threads     = static_cast<const clap_host_thread_check_t*>(g->host->get_extension(g->host, CLAP_EXT_THREAD_CHECK));
    g->log         = static_cast<const clap_host_log_t*>(g->host->get_extension(g->host, CLAP_EXT_LOG));
    g->hostLatency = static_cast<const clap_host_latency_t*>(g->host->get_extension(g->host, CLAP_EXT_LATENCY));
    g->timers      = static_cast<const clap_host_timer_support_t*>(g->host->get_extension(g->host, CLAP_EXT_TIMER_SUPPORT));
    g->mainOnly("init");
    if (g->timers) g->timers->register_timer(g->host, 50, &g->timerId);
    g->host->request_callback(g->host);   // exercises on_main_thread
    return true;
}

void CLAP_ABI destroy(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("destroy");
    if (g->active) { ++g->violations; g->say(CLAP_LOG_HOST_MISBEHAVING, "VIOLATION: destroy while active"); }
    if (g->timers && g->timerId != CLAP_INVALID_ID) g->timers->unregister_timer(g->host, g->timerId);
    char line[200];
    std::snprintf(line, sizeof line, "thread-check violations: %d (on_main_thread %d, timer ticks %d, restarts asked %d)",
                  g->violations.load(), g->callbacks, g->timerTicks, g->restartsAsked);
    g->say(CLAP_LOG_INFO, line);
    delete g;
}

bool CLAP_ABI activate(const clap_plugin_t* p, double sr, uint32_t, uint32_t)
{
    auto* g = self(p);
    g->mainOnly("activate");
    const uint32_t latency = g->latencyFor(g->latencyMode);
    if (latency != g->activeLatency)
    {
        g->activeLatency = latency;
        if (g->hostLatency) g->hostLatency->changed(g->host);   // legal: being activated
    }
    std::memset(g->delay, 0, sizeof g->delay);
    g->writePos = 0;
    g->active = true;
    char line[96];
    std::snprintf(line, sizeof line, "activate %.0f Hz, latency %u samples", sr, g->activeLatency);
    g->say(CLAP_LOG_INFO, line);
    return true;
}

void CLAP_ABI deactivate(const clap_plugin_t* p) { self(p)->mainOnly("deactivate"); self(p)->active = false; }
bool CLAP_ABI startProcessing(const clap_plugin_t* p) { self(p)->audioOnly(); return true; }
void CLAP_ABI stopProcessing(const clap_plugin_t* p) { self(p)->audioOnly(); }
void CLAP_ABI resetPlugin(const clap_plugin_t* p) { self(p)->audioOnly(); std::memset(self(p)->delay, 0, sizeof self(p)->delay); }

clap_process_status CLAP_ABI process(const clap_plugin_t* p, const clap_process_t* proc)
{
    auto* g = self(p);
    g->audioOnly();
    if (!g->saidFirstProcess) { g->saidFirstProcess = true; g->say(CLAP_LOG_INFO, "first process() (logged from the audio thread)"); }
    g->apply(proc->in_events);
    if (proc->audio_inputs_count < 1 || proc->audio_outputs_count < 1) return CLAP_PROCESS_ERROR;

    const float gain = static_cast<float>(std::pow(10.0, g->gainDb.load() / 20.0));
    const auto& in = proc->audio_inputs[0];
    const auto& out = proc->audio_outputs[0];
    const uint32_t channels = in.channel_count < out.channel_count ? in.channel_count : out.channel_count;
    const uint32_t start = g->writePos;
    float blockPeak = 0.0f;
    for (uint32_t c = 0; c < channels && c < 2; ++c)
    {
        uint32_t w = start;
        for (uint32_t i = 0; i < proc->frames_count; ++i)
        {
            const uint32_t r = (w + kMaxLatency - g->activeLatency) % kMaxLatency;
            const float delayed = g->delay[c][r];   // read before write: works up to kMaxLatency
            g->delay[c][w] = in.data32[c][i];
            out.data32[c][i] = delayed * gain;
            blockPeak = std::fmax(blockPeak, std::fabs(out.data32[c][i]));
            w = (w + 1) % kMaxLatency;
        }
        g->writePos = w;
    }
    // Report the read-only Peak parameter to the host (output event, plugin → host).
    const double newPeak = std::round(std::fmin(1.0, blockPeak) * 100.0) / 100.0;
    if (newPeak != g->peak.load())
    {
        g->peak = newPeak;
        clap_event_param_value_t e{ { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 }, kPeak, nullptr, -1, -1, -1, -1, newPeak };
        proc->out_events->try_push(proc->out_events, &e.header);
    }
    return CLAP_PROCESS_CONTINUE;
}

const void* CLAP_ABI getExtension(const clap_plugin_t*, const char* id)
{
    if (!std::strcmp(id, CLAP_EXT_PARAMS))        return &kParams;
    if (!std::strcmp(id, CLAP_EXT_STATE))         return &kState;
    if (!std::strcmp(id, CLAP_EXT_LATENCY))       return &kLatencyExt;
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS))   return &kPorts;
    if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &kTimer;
    return nullptr;
}

void CLAP_ABI onMainThread(const clap_plugin_t* p) { self(p)->mainOnly("on_main_thread"); ++self(p)->callbacks; }

const char* const kFeatures[] = { CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_UTILITY, CLAP_PLUGIN_FEATURE_STEREO, nullptr };
const clap_plugin_descriptor_t kDescriptor{ CLAP_VERSION_INIT, "com.xleth.test.clap-gain", "XlethTestClapGain",
                                            "Xleth Test", "", "", "", "1.0.0", "CLAP host conformance gain", kFeatures };

// ── factory / entry ──
uint32_t CLAP_ABI factoryCount(const clap_plugin_factory_t*) { return 1; }
const clap_plugin_descriptor_t* CLAP_ABI factoryDescriptor(const clap_plugin_factory_t*, uint32_t i) { return i ? nullptr : &kDescriptor; }

const clap_plugin_t* CLAP_ABI factoryCreate(const clap_plugin_factory_t*, const clap_host_t* host, const char* id)
{
    if (std::strcmp(id, kDescriptor.id) != 0 || !clap_version_is_compatible(host->clap_version)) return nullptr;
    auto* g = new Gain();
    g->host = host;
    g->plugin = { &kDescriptor, g, init, destroy, activate, deactivate, startProcessing, stopProcessing,
                  resetPlugin, process, getExtension, onMainThread };
    return &g->plugin;
}

const clap_plugin_factory_t kFactory{ factoryCount, factoryDescriptor, factoryCreate };

bool CLAP_ABI entryInit(const char*) { return true; }
void CLAP_ABI entryDeinit() {}
const void* CLAP_ABI entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &kFactory; }

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
