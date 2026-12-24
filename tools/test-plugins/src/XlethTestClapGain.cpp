// XlethTestClapGain.clap - TEST ONLY, never shipped (P6, docs/PLUGIN_HOSTING_LOG.md).
// The CLAP host's conformance target: a stereo gain effect with params (Gain in
// dB, plus a hidden stepped "Latency" switch), state, latency (64 samples, or
// 256 with the switch on - the audio really is delayed by it), audio-ports and
// timer-support. Changing "Latency" while active calls host->request_restart();
// activate() applies it and reports host latency.changed(). Every call is checked
// against CLAP's thread annotations with the host's thread-check AND the OS thread
// id seen in init(); the totals are logged through the host on destroy.
//
// P7 GUI (ext/gui.h): a minimal GDI window - a slider for Gain, a "Resize" button
// (host_gui.request_resize) and an "Aspect" button (toggles the 5:2 aspect hint →
// host_gui.resize_hints_changed). Resizable: width 300..1000 logical px in steps of
// 10 physical px, 5:2 while the aspect lock is on, height 120..400 otherwise.
// Dragging the slider sends gesture + value events and calls params.request_flush;
// host → plugin values repaint it. set_scale() is honoured (sizes are physical).
// Test switches (environment, read at create):
//   XLETH_TEST_CLAP_FLOATING=1  win32 FLOATING only (embedding unsupported)
//   XLETH_TEST_CLAP_NO_SCALE=1  set_scale() returns false; the GUI reads the DPI itself
//   XLETH_TEST_CLAP_NO_FLUSH=1  never calls request_flush (exercises the host's poll fallback)
#include <clap/clap.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <X11/Xlib.h>
#include <unistd.h>
using DWORD = pid_t;
static DWORD GetCurrentThreadId() { return ::gettid(); }
#endif
#include <algorithm>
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

    // ── GUI (main thread only) ──
    const clap_host_gui_t*            hostGui = nullptr;
    const clap_host_params_t*         hostParams = nullptr;
#ifdef _WIN32
    HWND                              window = nullptr;
#else
    Display*                          display = nullptr;   // our own connection, like a real toolkit
    Window                            window = 0;
    const clap_host_posix_fd_support_t* fds = nullptr;
#endif
    bool                              guiCreated = false, guiFloating = false, aspectLock = true, big = false;
    bool                              dragging = false;
    double                            scale = 1.0, baseW = 400.0, baseH = 160.0;   // logical size
    double                            shownGain = 1.0e9;
    // GUI → host events, emitted by the next flush()/process() (any thread)
    std::atomic<bool>                 outBegin{ false }, outValue{ false }, outEnd{ false };
    std::atomic<double>               outGain{ 0.0 };

    uint32_t phys(double logical) const { return static_cast<uint32_t>(std::lround(logical * scale)); }
    void requestFlush() const
    {
        static const bool noFlush = std::getenv("XLETH_TEST_CLAP_NO_FLUSH") != nullptr;
        if (!noFlush && hostParams) hostParams->request_flush(host);
    }
    void emitGuiEvents(const clap_output_events_t* out)
    {
        if (!out) return;
        if (outBegin.exchange(false))
        {
            clap_event_param_gesture_t e{ { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_GESTURE_BEGIN, 0 }, kGain };
            out->try_push(out, &e.header);
        }
        if (outValue.exchange(false))
        {
            clap_event_param_value_t e{ { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 }, kGain, nullptr, -1, -1, -1, -1, outGain.load() };
            out->try_push(out, &e.header);
        }
        if (outEnd.exchange(false))
        {
            clap_event_param_gesture_t e{ { sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_GESTURE_END, 0 }, kGain };
            out->try_push(out, &e.header);
        }
    }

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

void CLAP_ABI paramFlush(const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t* out)
{
    auto* g = self(p);
    if (g->active) g->audioOnly(); else g->mainOnly("params.flush (inactive)");   // [active ? audio : main]
    g->apply(in);
    g->emitGuiEvents(out);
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

// ── gui (P7) ──
#ifdef _WIN32
constexpr wchar_t kGuiClass[] = L"XlethTestClapGainGui";
constexpr UINT_PTR kRepaintTimer = 1;
bool g_guiClassRegistered = false;

HINSTANCE thisModule()
{
    HMODULE m = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thisModule), &m);
    return m;
}

double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }   // C++14 build

bool envSet(const char* name) { const char* v = std::getenv(name); return v && *v && *v != '0'; }

double windowScale(HWND h) { const UINT dpi = h ? GetDpiForWindow(h) : 0; return dpi ? dpi / 96.0 : 1.0; }

// Layout in physical pixels for the current size and scale.
struct GuiLayout { RECT track, thumbArea, resizeBtn, aspectBtn; };
GuiLayout layoutFor(const Gain& g, int w, int h)
{
    const auto s = [&](double v) { return static_cast<int>(std::lround(v * g.scale)); };
    GuiLayout l{};
    l.track     = { s(20), s(56), w - s(20), s(64) };
    l.thumbArea = { s(12), s(42), w - s(12), s(78) };
    l.resizeBtn = { s(20), h - s(38), s(130), h - s(10) };
    l.aspectBtn = { s(140), h - s(38), s(270), h - s(10) };
    return l;
}

bool inRect(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

void setGainFromX(Gain& g, int x, const GuiLayout& l)
{
    const double t = clampd(double(x - l.track.left) / double(std::max<LONG>(1, l.track.right - l.track.left)), 0.0, 1.0);
    const double db = std::round((-60.0 + 72.0 * t) * 10.0) / 10.0;
    g.gainDb = db;
    g.outGain = db;
    g.outValue = true;
    g.requestFlush();
    InvalidateRect(g.window, nullptr, FALSE);
}

void paintGui(Gain& g, HDC dc, int w, int h)
{
    const GuiLayout l = layoutFor(g, w, h);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    RECT all{ 0, 0, w, h };
    HBRUSH bg = CreateSolidBrush(RGB(32, 34, 38)), track = CreateSolidBrush(RGB(70, 74, 82)),
           fill = CreateSolidBrush(RGB(214, 170, 60)), btn = CreateSolidBrush(RGB(56, 60, 68));
    FillRect(mem, &all, bg);
    HFONT font = CreateFontW(-static_cast<int>(std::lround(14 * g.scale)), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                             0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(mem, font);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(225, 225, 225));

    const double db = g.gainDb.load();
    wchar_t text[160];
    swprintf(text, 160, L"XlethTestClapGain   Gain %.1f dB   %ux%u px @ %.2fx%s", db, (unsigned)w, (unsigned)h, g.scale,
             g.guiFloating ? L"  (floating)" : L"");
    RECT tr{ static_cast<LONG>(std::lround(12 * g.scale)), static_cast<LONG>(std::lround(10 * g.scale)), w, static_cast<LONG>(std::lround(34 * g.scale)) };
    DrawTextW(mem, text, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

    FillRect(mem, &l.track, track);
    const double t = (db + 60.0) / 72.0;
    const int x = l.track.left + static_cast<int>(std::lround(t * (l.track.right - l.track.left)));
    RECT filled{ l.track.left, l.track.top, x, l.track.bottom };
    FillRect(mem, &filled, fill);
    const int half = static_cast<int>(std::lround(7 * g.scale));
    RECT thumb{ x - half, l.thumbArea.top + half, x + half, l.thumbArea.bottom - half };
    FillRect(mem, &thumb, fill);

    for (int i = 0; i < 2; ++i)
    {
        RECT b = i == 0 ? l.resizeBtn : l.aspectBtn;
        FillRect(mem, &b, btn);
        const wchar_t* label = i == 0 ? (g.big ? L"Resize: smaller" : L"Resize: bigger")
                                      : (g.aspectLock ? L"Aspect 5:2: on" : L"Aspect 5:2: off");
        DrawTextW(mem, label, -1, &b, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }

    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(font);
    DeleteObject(bmp);
    DeleteObject(bg), DeleteObject(track), DeleteObject(fill), DeleteObject(btn);
    DeleteDC(mem);
    g.shownGain = db;
}

void resizeOwnWindow(Gain& g)
{
    if (g.window) SetWindowPos(g.window, nullptr, 0, 0, (int)g.phys(g.baseW), (int)g.phys(g.baseH),
                               SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (g.window) InvalidateRect(g.window, nullptr, FALSE);
}

void say(Gain& g, const char* fmt, double a = 0, double b = 0, double c = 0)
{
    char line[200];
    std::snprintf(line, sizeof line, fmt, a, b, c);
    g.say(CLAP_LOG_INFO, line);
}

void onButton(Gain& g, bool resizeButton)
{
    if (resizeButton)
    {
        // Plugin-initiated resize: ask the host, resize ourselves if accepted.
        const double w = g.big ? 400.0 : 600.0;
        const double h = g.aspectLock ? w * 2.0 / 5.0 : (g.big ? 160.0 : 200.0);
        const uint32_t pw = g.phys(w), ph = g.phys(h);
        const bool ok = g.hostGui && g.hostGui->request_resize(g.host, pw, ph);
        say(g, "gui: request_resize(%.0f x %.0f) -> %.0f", pw, ph, ok ? 1.0 : 0.0);
        if (ok) { g.big = !g.big; g.baseW = w; g.baseH = h; resizeOwnWindow(g); }
        return;
    }
    g.aspectLock = !g.aspectLock;
    say(g, "gui: aspect lock %.0f -> resize_hints_changed", g.aspectLock ? 1.0 : 0.0);
    if (g.hostGui) g.hostGui->resize_hints_changed(g.host);
    if (g.aspectLock && std::lround(g.baseW * 2.0) != std::lround(g.baseH * 5.0))
    {
        const uint32_t pw = g.phys(g.baseW), ph = g.phys(g.baseW * 2.0 / 5.0);
        if (g.hostGui && g.hostGui->request_resize(g.host, pw, ph)) { g.baseH = g.baseW * 2.0 / 5.0; resizeOwnWindow(g); }
    }
    InvalidateRect(g.window, nullptr, FALSE);
}

LRESULT CALLBACK guiProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR) reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
    auto* g = reinterpret_cast<Gain*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!g) return DefWindowProcW(hwnd, msg, wp, lp);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int x = (short) LOWORD(lp), y = (short) HIWORD(lp);
    switch (msg)
    {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            paintGui(*g, dc, rc.right, rc.bottom);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == kRepaintTimer && g->gainDb.load() != g->shownGain) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN:
        {
            const GuiLayout l = layoutFor(*g, rc.right, rc.bottom);
            if (inRect(l.thumbArea, x, y))
            {
                g->dragging = true;
                SetCapture(hwnd);
                g->outBegin = true;
                setGainFromX(*g, x, l);
            }
            else if (inRect(l.resizeBtn, x, y)) onButton(*g, true);
            else if (inRect(l.aspectBtn, x, y)) onButton(*g, false);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (g->dragging) setGainFromX(*g, x, layoutFor(*g, rc.right, rc.bottom));
            return 0;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (g->dragging)
            {
                g->dragging = false;
                if (msg == WM_LBUTTONUP) ReleaseCapture();
                g->outEnd = true;
                g->requestFlush();
            }
            return 0;
        case WM_DPICHANGED_AFTERPARENT:
            // Only when the host's set_scale was refused: follow the OS DPI ourselves.
            if (envSet("XLETH_TEST_CLAP_NO_SCALE"))
            {
                const double s = windowScale(hwnd);
                if (s != g->scale)
                {
                    g->scale = s;
                    const bool ok = g->hostGui && g->hostGui->request_resize(g->host, g->phys(g->baseW), g->phys(g->baseH));
                    say(*g, "gui: own DPI %.2f -> request_resize %.0f", s, ok ? 1.0 : 0.0);
                    resizeOwnWindow(*g);
                }
            }
            return 0;
        case WM_CLOSE:
            if (g->guiFloating)
            {
                // The user closed the floating window: it is destroyed; the host must call destroy().
                DestroyWindow(hwnd);
                g->window = nullptr;
                if (g->hostGui) g->hostGui->closed(g->host, true);
                return 0;
            }
            break;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool registerGuiClass()
{
    if (g_guiClassRegistered) return true;
    WNDCLASSEXW wc{ sizeof wc };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = guiProc;
    wc.hInstance = thisModule();
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = kGuiClass;
    g_guiClassRegistered = RegisterClassExW(&wc) != 0;
    return g_guiClassRegistered;
}

bool makeWindow(Gain& g, HWND parent)
{
    if (!registerGuiClass()) return false;
    const DWORD style = g.guiFloating ? (WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_THICKFRAME) : (WS_CHILD | WS_CLIPSIBLINGS);
    RECT r{ 0, 0, (LONG) g.phys(g.baseW), (LONG) g.phys(g.baseH) };
    if (g.guiFloating) AdjustWindowRectEx(&r, style, FALSE, 0);
    g.window = CreateWindowExW(0, kGuiClass, L"XlethTestClapGain", style, CW_USEDEFAULT, CW_USEDEFAULT,
                               r.right - r.left, r.bottom - r.top, parent, nullptr, thisModule(), &g);
    if (!g.window) return false;
    if (!g.guiFloating) SetWindowPos(g.window, nullptr, 0, 0, (int) g.phys(g.baseW), (int) g.phys(g.baseH), SWP_NOZORDER | SWP_NOACTIVATE);
    SetTimer(g.window, kRepaintTimer, 30, nullptr);
    return true;
}

bool CLAP_ABI guiIsApiSupported(const clap_plugin_t* p, const char* api, bool floating)
{
    self(p)->mainOnly("gui.is_api_supported");
    return api && !std::strcmp(api, CLAP_WINDOW_API_WIN32) && floating == envSet("XLETH_TEST_CLAP_FLOATING");
}

bool CLAP_ABI guiPreferredApi(const clap_plugin_t* p, const char** api, bool* floating)
{
    self(p)->mainOnly("gui.get_preferred_api");
    *api = CLAP_WINDOW_API_WIN32;
    *floating = envSet("XLETH_TEST_CLAP_FLOATING");
    return true;
}

bool CLAP_ABI guiCreate(const clap_plugin_t* p, const char* api, bool floating)
{
    auto* g = self(p);
    g->mainOnly("gui.create");
    if (g->guiCreated || !guiIsApiSupported(p, api, floating)) return false;
    g->guiCreated = true;
    g->guiFloating = floating;
    g->big = false;
    g->baseW = 400.0, g->baseH = 160.0;
    if (floating)
    {
        g->scale = GetDpiForSystem() / 96.0;   // no set_scale for floating windows
        return makeWindow(*g, nullptr);   // top-level, hidden until show()
    }
    return true;   // the embedded window is made in set_parent()
}

void CLAP_ABI guiDestroy(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.destroy");
    if (g->window) { DestroyWindow(g->window); g->window = nullptr; }
    g->guiCreated = false;
    g->dragging = false;
    g->say(CLAP_LOG_INFO, "gui: destroyed");
}

bool CLAP_ABI guiSetScale(const clap_plugin_t* p, double scale)
{
    auto* g = self(p);
    g->mainOnly("gui.set_scale");
    if (envSet("XLETH_TEST_CLAP_NO_SCALE") || scale <= 0.0) return false;
    g->scale = scale;
    resizeOwnWindow(*g);
    say(*g, "gui: set_scale(%.2f) honoured", scale);
    return true;
}

bool CLAP_ABI guiGetSize(const clap_plugin_t* p, uint32_t* w, uint32_t* h)
{
    auto* g = self(p);
    g->mainOnly("gui.get_size");
    *w = g->phys(g->baseW), *h = g->phys(g->baseH);
    return true;
}

bool CLAP_ABI guiCanResize(const clap_plugin_t* p) { self(p)->mainOnly("gui.can_resize"); return true; }

bool CLAP_ABI guiResizeHints(const clap_plugin_t* p, clap_gui_resize_hints_t* hints)
{
    auto* g = self(p);
    g->mainOnly("gui.get_resize_hints");
    *hints = { true, true, g->aspectLock, 5, 2 };
    return true;
}

bool CLAP_ABI guiAdjustSize(const clap_plugin_t* p, uint32_t* w, uint32_t* h)
{
    auto* g = self(p);
    g->mainOnly("gui.adjust_size");
    const double minW = 300 * g->scale, maxW = 1000 * g->scale;
    double nw = clampd(double(*w), minW, maxW);
    nw = clampd(std::round(nw / 10.0) * 10.0, std::ceil(minW / 10.0) * 10.0, std::floor(maxW / 10.0) * 10.0);   // 10 px steps
    double nh = g->aspectLock ? std::round(nw * 2.0 / 5.0) : clampd(double(*h), 120 * g->scale, 400 * g->scale);
    *w = (uint32_t) nw, *h = (uint32_t) std::lround(nh);
    return true;
}

bool CLAP_ABI guiSetSize(const clap_plugin_t* p, uint32_t w, uint32_t h)
{
    auto* g = self(p);
    g->mainOnly("gui.set_size");
    g->baseW = w / g->scale, g->baseH = h / g->scale;
    resizeOwnWindow(*g);
    return true;
}

bool CLAP_ABI guiSetParent(const clap_plugin_t* p, const clap_window_t* window)
{
    auto* g = self(p);
    g->mainOnly("gui.set_parent");
    if (!g->guiCreated || g->guiFloating || !window || !window->win32) return false;
    const HWND parent = static_cast<HWND>(window->win32);
    if (envSet("XLETH_TEST_CLAP_NO_SCALE")) g->scale = windowScale(parent);
    if (g->window) { SetParent(g->window, parent); return true; }
    return makeWindow(*g, parent);
}

bool CLAP_ABI guiSetTransient(const clap_plugin_t* p, const clap_window_t* window)
{
    auto* g = self(p);
    g->mainOnly("gui.set_transient");
    if (!g->window || !g->guiFloating || !window) return false;
    SetWindowLongPtrW(g->window, GWLP_HWNDPARENT, (LONG_PTR) window->win32);
    return true;
}

void CLAP_ABI guiSuggestTitle(const clap_plugin_t* p, const char* title)
{
    auto* g = self(p);
    g->mainOnly("gui.suggest_title");
    if (g->window && title) SetWindowTextA(g->window, title);
}

bool CLAP_ABI guiShow(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.show");
    if (!g->window) return false;
    ShowWindow(g->window, g->guiFloating ? SW_SHOWNORMAL : SW_SHOWNA);
    return true;
}

bool CLAP_ABI guiHide(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.hide");
    if (!g->window) return false;
    ShowWindow(g->window, SW_HIDE);
    return true;
}

const clap_plugin_gui_t kGui{ guiIsApiSupported, guiPreferredApi, guiCreate, guiDestroy, guiSetScale, guiGetSize,
                              guiCanResize, guiResizeHints, guiAdjustSize, guiSetSize, guiSetParent, guiSetTransient,
                              guiSuggestTitle, guiShow, guiHide };

#else   // Linux: a small X11 editor. Embedded only; events arrive through posix-fd-support.

double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

void paintGui(Gain& g)
{
    if (!g.window) return;
    const int w = (int) g.phys(g.baseW), h = (int) g.phys(g.baseH);
    GC gc = XCreateGC(g.display, g.window, 0, nullptr);
    XSetForeground(g.display, gc, 0x202226);
    XFillRectangle(g.display, g.window, gc, 0, 0, (unsigned) w, (unsigned) h);
    XSetForeground(g.display, gc, 0x464A52);
    XFillRectangle(g.display, g.window, gc, 20, 56, (unsigned) (w - 40), 8);
    XSetForeground(g.display, gc, 0xD6AA3C);
    const int x = 20 + (int) std::lround((g.gainDb.load() + 60.0) / 72.0 * (w - 40));
    XFillRectangle(g.display, g.window, gc, x - 7, 46, 14, 28);
    XFreeGC(g.display, gc);
    XFlush(g.display);
    g.shownGain = g.gainDb.load();
}

void CLAP_ABI onFd(const clap_plugin_t* p, int, clap_posix_fd_flags_t)
{
    auto* g = self(p);
    g->mainOnly("on_fd");
    while (g->display && XPending(g->display) > 0)
    {
        XEvent e;
        XNextEvent(g->display, &e);
        const bool drag = e.type == MotionNotify && g->dragging;
        if (e.type == Expose) paintGui(*g);
        if (e.type == ButtonPress && e.xbutton.button == Button1) { g->dragging = true; g->outBegin = true; }
        if (e.type == ButtonPress || drag)
        {
            const int x = drag ? e.xmotion.x : e.xbutton.x;
            const double t = clampd((x - 20) / (double) (g->phys(g->baseW) - 40), 0.0, 1.0);
            g->gainDb = std::round((-60.0 + 72.0 * t) * 10.0) / 10.0;
            g->outGain = g->gainDb.load();
            g->outValue = true;
            g->requestFlush();
            paintGui(*g);
        }
        if (e.type == ButtonRelease) { g->dragging = false; g->outEnd = true; g->requestFlush(); }
    }
}
const clap_plugin_posix_fd_support_t kFd{ onFd };

bool CLAP_ABI guiIsApiSupported(const clap_plugin_t* p, const char* api, bool floating)
{
    self(p)->mainOnly("gui.is_api_supported");
    return api && !std::strcmp(api, CLAP_WINDOW_API_X11) && !floating;
}
bool CLAP_ABI guiPreferredApi(const clap_plugin_t*, const char** api, bool* floating)
{
    *api = CLAP_WINDOW_API_X11, *floating = false;
    return true;
}
bool CLAP_ABI guiCreate(const clap_plugin_t* p, const char* api, bool floating)
{
    auto* g = self(p);
    g->mainOnly("gui.create");
    if (g->guiCreated || !guiIsApiSupported(p, api, floating)) return false;
    g->display = XOpenDisplay(nullptr);
    if (!g->display) return false;
    g->fds = static_cast<const clap_host_posix_fd_support_t*>(g->host->get_extension(g->host, CLAP_EXT_POSIX_FD_SUPPORT));
    if (!g->fds || !g->fds->register_fd(g->host, ConnectionNumber(g->display), CLAP_POSIX_FD_READ))
    {
        ++g->violations;
        g->say(CLAP_LOG_HOST_MISBEHAVING, "VIOLATION: no posix-fd-support for an X11 editor");
    }
    g->baseW = 400.0, g->baseH = 160.0;
    g->guiCreated = true;
    return true;
}
void CLAP_ABI guiDestroy(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.destroy");
    if (g->display)
    {
        if (g->fds) g->fds->unregister_fd(g->host, ConnectionNumber(g->display));
        if (g->window) XDestroyWindow(g->display, g->window);
        XCloseDisplay(g->display);
    }
    g->display = nullptr, g->window = 0;
    g->guiCreated = false, g->dragging = false;
    g->say(CLAP_LOG_INFO, "gui: destroyed");
}
bool CLAP_ABI guiSetScale(const clap_plugin_t* p, double scale)
{
    self(p)->mainOnly("gui.set_scale");
    if (scale <= 0.0) return false;
    self(p)->scale = scale;
    return true;
}
bool CLAP_ABI guiGetSize(const clap_plugin_t* p, uint32_t* w, uint32_t* h)
{
    self(p)->mainOnly("gui.get_size");
    *w = self(p)->phys(self(p)->baseW), *h = self(p)->phys(self(p)->baseH);
    return true;
}
bool CLAP_ABI guiCanResize(const clap_plugin_t* p) { self(p)->mainOnly("gui.can_resize"); return true; }
bool CLAP_ABI guiResizeHints(const clap_plugin_t*, clap_gui_resize_hints_t* hints) { *hints = { true, true, false, 5, 2 }; return true; }
bool CLAP_ABI guiAdjustSize(const clap_plugin_t* p, uint32_t* w, uint32_t* h)
{
    const double s = self(p)->scale;
    *w = (uint32_t) clampd(*w, 300 * s, 1000 * s), *h = (uint32_t) clampd(*h, 120 * s, 400 * s);
    return true;
}
bool CLAP_ABI guiSetSize(const clap_plugin_t* p, uint32_t w, uint32_t h)
{
    auto* g = self(p);
    g->mainOnly("gui.set_size");
    g->baseW = w / g->scale, g->baseH = h / g->scale;
    if (g->window) { XResizeWindow(g->display, g->window, w, h); paintGui(*g); }
    return true;
}
bool CLAP_ABI guiSetParent(const clap_plugin_t* p, const clap_window_t* window)
{
    auto* g = self(p);
    g->mainOnly("gui.set_parent");
    if (!g->display || !window || std::strcmp(window->api, CLAP_WINDOW_API_X11) != 0 || !window->x11) return false;
    if (g->window) XReparentWindow(g->display, g->window, window->x11, 0, 0);
    else
        g->window = XCreateSimpleWindow(g->display, window->x11, 0, 0, g->phys(g->baseW), g->phys(g->baseH), 0, 0, 0x202226);
    XSelectInput(g->display, g->window, ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    XSync(g->display, False);
    return true;
}
bool CLAP_ABI guiSetTransient(const clap_plugin_t*, const clap_window_t*) { return false; }
void CLAP_ABI guiSuggestTitle(const clap_plugin_t*, const char*) {}
bool CLAP_ABI guiShow(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.show");
    if (!g->window) return false;
    XMapWindow(g->display, g->window);
    XFlush(g->display);
    return true;
}
bool CLAP_ABI guiHide(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainOnly("gui.hide");
    if (!g->window) return false;
    XUnmapWindow(g->display, g->window);
    XFlush(g->display);
    return true;
}

const clap_plugin_gui_t kGui{ guiIsApiSupported, guiPreferredApi, guiCreate, guiDestroy, guiSetScale, guiGetSize,
                              guiCanResize, guiResizeHints, guiAdjustSize, guiSetSize, guiSetParent, guiSetTransient,
                              guiSuggestTitle, guiShow, guiHide };
#endif

// ── plugin ──
bool CLAP_ABI init(const clap_plugin_t* p)
{
    auto* g = self(p);
    g->mainThread = GetCurrentThreadId();
    g->threads     = static_cast<const clap_host_thread_check_t*>(g->host->get_extension(g->host, CLAP_EXT_THREAD_CHECK));
    g->log         = static_cast<const clap_host_log_t*>(g->host->get_extension(g->host, CLAP_EXT_LOG));
    g->hostLatency = static_cast<const clap_host_latency_t*>(g->host->get_extension(g->host, CLAP_EXT_LATENCY));
    g->timers      = static_cast<const clap_host_timer_support_t*>(g->host->get_extension(g->host, CLAP_EXT_TIMER_SUPPORT));
    g->hostGui     = static_cast<const clap_host_gui_t*>(g->host->get_extension(g->host, CLAP_EXT_GUI));
    g->hostParams  = static_cast<const clap_host_params_t*>(g->host->get_extension(g->host, CLAP_EXT_PARAMS));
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
    if (g->guiCreated)
    {
        ++g->violations;
        g->say(CLAP_LOG_HOST_MISBEHAVING, "VIOLATION: plugin destroyed while its gui exists (gui.destroy not called)");
#ifdef _WIN32
        if (g->window) DestroyWindow(g->window);
#endif
    }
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
    g->emitGuiEvents(proc->out_events);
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
#ifndef _WIN32
    if (!std::strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT))           return &kFd;
#endif
    if (!std::strcmp(id, CLAP_EXT_GUI))           return &kGui;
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
void CLAP_ABI entryDeinit()
{
#ifdef _WIN32
    // The class's window procedure lives in this DLL: unregister before unload.
    if (g_guiClassRegistered) { UnregisterClassW(kGuiClass, thisModule()); g_guiClassRegistered = false; }
#endif
}
const void* CLAP_ABI entryFactory(const char* id) { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? nullptr : &kFactory; }

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = { CLAP_VERSION_INIT, entryInit, entryDeinit, entryFactory };
