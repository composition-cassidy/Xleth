#include "audio/clap/ClapEditor.h"
#include "audio/clap/ClapPluginInstance.h"

#include <algorithm>
#include <cmath>

#ifdef _WIN32
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #include <windows.h>
#endif

namespace xleth::clap {

#ifdef _WIN32
namespace {

constexpr const wchar_t* kContainerClass = L"XlethClapEditorContainer";

LRESULT CALLBACK containerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_ERASEBKGND:
        {
            RECT r;
            ::GetClientRect(hwnd, &r);
            ::FillRect(reinterpret_cast<HDC>(wParam), &r, static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH)));
            return 1;
        }
        case WM_DESTROY:
            // A parent is destroying us while the plugin's window is still our
            // child (children receive WM_DESTROY after their parent): tear the
            // plugin GUI down now, while its HWNDs still exist.
            if (auto* editor = reinterpret_cast<ClapEditor*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
            {
                ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                editor->containerDestroying();
            }
            break;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

HINSTANCE thisModule()
{
    HMODULE module = nullptr;
    ::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         reinterpret_cast<LPCWSTR>(&containerProc), &module);
    return module;
}

bool registerContainerClass()
{
    static const bool registered = []
    {
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = &containerProc;
        wc.hInstance     = thisModule();
        wc.hCursor       = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));   // IDC_ARROW (UNICODE-independent)
        wc.lpszClassName = kContainerClass;
        return ::RegisterClassExW(&wc) != 0 || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    return registered;
}

} // namespace
#endif // _WIN32

// ═════════════════════════════════════════════════════════════════════════════
// Construction / destruction
// ═════════════════════════════════════════════════════════════════════════════

std::unique_ptr<ClapEditor> ClapEditor::create(ClapPluginInstance& owner)
{
    XLETH_CLAP_EXPECT_MAIN("ClapEditor::create");
    std::unique_ptr<ClapEditor> editor(new ClapEditor(owner));
    if (!editor->guiCreated_)
        return nullptr;   // ~ClapEditor cleans up what was made
    return editor;
}

ClapEditor::ClapEditor(ClapPluginInstance& owner)
    : juce::AudioProcessorEditor(owner),
      owner_(owner),
      plugin_(owner.getClapPlugin()),
      gui_(owner.getGuiExtension()),
      host_(owner.getClapHost()),
      floating_(owner.getGuiMode() == ClapPluginInstance::GuiMode::floating),
      nameUtf8_(owner.getName().toStdString()),
      scaleNotifier_(this, [this](float s) { pendingScale_ = s; })
{
    setOpaque(true);

    // Reading the displays also makes JUCE set the process DPI awareness
    // before the container window is created (it must match the editor's).
    if (const auto* primary = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
        scale_ = primary->scale > 0.0 ? primary->scale : 1.0;

    if (gui_ == nullptr || owner.getGuiMode() == ClapPluginInstance::GuiMode::none)
        return;

    if (!gui_->create(plugin_, kGuiWindowApi, floating_))
    {
        hostLog("[ClapGui] %s: gui.create(%s, %s) returned false - no editor", nameUtf8_.c_str(), kGuiWindowApi,
                floating_ ? "floating" : "embedded");
        return;
    }
    guiCreated_ = true;
    host_.setGuiHandler(this);
    handlerSet_ = true;
    registerMainThreadClient(this);
    registered_ = true;

    if (floating_)
    {
        setSize(380, 84);
        setResizable(false, false);
        hostLog("[ClapGui] %s: floating window (embedding not supported) - create(floating) ok; "
                "transient/title/show follow when the editor window opens", nameUtf8_.c_str());
    }
    else
    {
        scaleAccepted_ = gui_->set_scale != nullptr && gui_->set_scale(plugin_, scale_);
        canResize_     = gui_->can_resize != nullptr && gui_->can_resize(plugin_);

        std::uint32_t w = 0, h = 0;
        const bool gotSize = gui_->get_size(plugin_, &w, &h) && w > 0 && h > 0;
        if (!gotSize)
        {
            w = toPhysical(400);
            h = toPhysical(300);
            hostLog("[ClapGui] %s: get_size failed - using %ux%u", nameUtf8_.c_str(), (unsigned)w, (unsigned)h);
        }
        physW_ = w;
        physH_ = h;

        if (!createContainer(w, h))
        {
            destroyPluginGui("container window could not be created");
            return;
        }
#ifdef _WIN32
        hwndComp_.setHWND(container_);
#endif
        addAndMakeVisible(hwndComp_);
        applyPhysicalToComponent(w, h);

        if (canResize_)
        {
            refreshHints();
            setConstrainer(&constrainer_);
            setResizable(true, false);
        }
        else
        {
            setResizable(false, false);
        }

        hostLog("[ClapGui] %s: embedded - create ok, set_scale(%.2f) -> %s, can_resize %s, "
                "get_size %ux%u physical -> editor %dx%d logical",
                nameUtf8_.c_str(), scale_,
                scaleAccepted_ ? "true" : "false (plugin handles DPI itself; sizes stay physical)",
                canResize_ ? "yes" : "no", (unsigned)w, (unsigned)h, getWidth(), getHeight());
    }

    startTimerHz(30);
}

ClapEditor::~ClapEditor()
{
    XLETH_CLAP_EXPECT_MAIN("ClapEditor::~ClapEditor");
    // 1. the plugin's GUI (hide → destroy) while its windows and our container exist
    destroyPluginGui("editor closed");

    // 2. then the container (HWNDComponent::setHWND(nullptr) → DestroyWindow)
#ifdef _WIN32
    if (container_ != nullptr)
        ::SetWindowLongPtrW(static_cast<HWND>(container_), GWLP_USERDATA, 0);
    hwndComp_.setHWND(nullptr);
    container_ = nullptr;
#else
    container_ = 0;   // destroyed with hwndComp_
#endif

    const auto poll = owner_.getEditorPollStats();
    hostLog("[ClapGui] %s: editor closed - request_flush seen: %s, flush-poll fallback: %llu poll(s), "
            "%llu delivered change(s)", nameUtf8_.c_str(), poll.requestFlushSeen ? "yes" : "no",
            (unsigned long long)poll.polls, (unsigned long long)poll.deliveries);

    // 3. the instance forgets us (it is destroyed after its editor)
    processor.editorBeingDeleted(this);
}

void ClapEditor::destroyPluginGui(const char* why, bool callHide)
{
    XLETH_CLAP_EXPECT_MAIN("ClapEditor::destroyPluginGui");
    stopTimer();
    if (handlerSet_)
    {
        host_.setGuiHandler(nullptr);
        handlerSet_ = false;
    }
    if (registered_)
    {
        unregisterMainThreadClient(this);
        registered_ = false;
    }
    if (!guiCreated_)
        return;
    guiCreated_ = false;

    bool hidden = false;
    if (callHide && attached_ && gui_->hide != nullptr)
        hidden = gui_->hide(plugin_);
    gui_->destroy(plugin_);
    hostLog("[ClapGui] %s: %sdestroy() (%s)", nameUtf8_.c_str(),
            callHide && attached_ ? (hidden ? "hide() -> " : "hide() [false] -> ") : "", why);
}

void ClapEditor::containerDestroying()
{
    container_ = {};   // already being destroyed; HWNDComponent still holds it
    destroyPluginGui("container destroyed with its parent window");
}

bool ClapEditor::createContainer(std::uint32_t width, std::uint32_t height)
{
#ifdef _WIN32
    if (!registerContainerClass())
        return false;
    // Created hidden and unparented; juce::HWNDComponent turns WS_POPUP into
    // WS_CHILD and parents it to the editor's peer when the window is shown.
    HWND hwnd = ::CreateWindowExW(0, kContainerClass, L"XLETH CLAP editor",
                                  WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                  0, 0, static_cast<int>(width), static_cast<int>(height),
                                  nullptr, nullptr, thisModule(), nullptr);
    if (hwnd == nullptr)
    {
        hostLog("[ClapGui] %s: CreateWindowExW(container) failed, error %lu", nameUtf8_.c_str(),
                (unsigned long)::GetLastError());
        return false;
    }
    ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    container_ = hwnd;
#else
    juce::ignoreUnused(width, height);   // applyPhysicalToComponent sizes it
    container_ = hwndComp_.getHostWindowID();
    if (container_ == 0)
    {
        hostLog("[ClapGui] %s: no X11 window for the editor (is DISPLAY set?)", nameUtf8_.c_str());
        return false;
    }
#endif
    return true;
}

void ClapEditor::syncContainerBounds()
{
    hwndComp_.setBounds(getLocalBounds());
#ifdef _WIN32
    hwndComp_.updateHWNDBounds();
#else
    hwndComp_.updateEmbeddedBounds();
#endif
}

// ═════════════════════════════════════════════════════════════════════════════
// Main-thread tick: attach, DPI, host_gui requests
// ═════════════════════════════════════════════════════════════════════════════

void ClapEditor::onMainThreadTick()
{
    if (!guiCreated_)
        return;

    if (pendingScale_ > 0.0f)
    {
        const double s = pendingScale_;
        pendingScale_ = 0.0f;
        if (std::abs(s - scale_) > 1.0e-3)
            rescale(s);
    }

    if (!attached_)
        tryAttach();

    const auto req = host_.takeGuiRequests();
    if (!req.any())
        return;

    if (req.closed)
    {
        hostLog("[ClapGui] %s: host_gui.closed(was_destroyed=%s)", nameUtf8_.c_str(),
                req.closedDestroyed ? "true" : "false");
        if (req.closedDestroyed)
            destroyPluginGui("closed(was_destroyed): acknowledged with destroy()", false);
        requestCloseWindow("the plugin closed its window");
        return;
    }
    if (req.hintsChanged && !floating_)
    {
        if (gui_->can_resize != nullptr)
            canResize_ = gui_->can_resize(plugin_);
        refreshHints();
        setResizable(canResize_, false);
        if (auto* dw = findParentComponentOfClass<juce::DocumentWindow>())
            dw->setResizable(canResize_, false);
    }
    if (req.resize && !floating_)
        applyPluginSize(req.width, req.height, "request_resize (from another thread)");
    if (req.show)
    {
        if (auto* top = getTopLevelComponent())
        {
            top->setVisible(true);
            top->toFront(false);
        }
        const bool ok = attached_ && gui_->show(plugin_);
        hostLog("[ClapGui] %s: host_gui.request_show -> window shown, show() %s", nameUtf8_.c_str(),
                ok ? "ok" : "skipped/false");
    }
    if (req.hide)
    {
        const bool ok = attached_ && gui_->hide != nullptr && gui_->hide(plugin_);
        if (auto* top = getTopLevelComponent())
            top->setVisible(false);
        hostLog("[ClapGui] %s: host_gui.request_hide -> hide() %s, window hidden", nameUtf8_.c_str(),
                ok ? "ok" : "skipped/false");
    }
}

void ClapEditor::tryAttach()
{
    auto* peer = getPeer();
    if (peer == nullptr || !isShowing())
        return;
#ifdef _WIN32
    const auto top = static_cast<HWND>(peer->getNativeHandle());
#else
    const auto top = static_cast<clap_xwnd>(reinterpret_cast<std::uintptr_t>(peer->getNativeHandle()));
#endif

    if (floating_)
    {
        clap_window_t window{};
        window.api   = kGuiWindowApi;
#ifdef _WIN32
        window.win32 = top;
#else
        window.x11   = top;
#endif
        const bool transient = gui_->set_transient != nullptr && gui_->set_transient(plugin_, &window);
        if (gui_->suggest_title != nullptr)
            gui_->suggest_title(plugin_, nameUtf8_.c_str());
        const bool shown = gui_->show(plugin_);
        attached_ = true;
        hostLog("[ClapGui] %s: floating - set_transient(editor window 0x%llX) -> %s, suggest_title, show() -> %s",
                nameUtf8_.c_str(), (unsigned long long)(uintptr_t)top, transient ? "ok" : "false",
                shown ? "ok" : "false");
        return;
    }

    // HWNDComponent re-parents the container when it sees the peer; wait for it
    // so the plugin is embedded into a real child window.
#ifdef _WIN32
    const bool containerReady = container_ != nullptr && ::GetParent(static_cast<HWND>(container_)) == top;
#else
    const bool containerReady = container_ != 0;   // re-parented as soon as the peer exists
#endif
    if (!containerReady)
    {
        if (++attachWaitTicks_ == 100)
            hostLog("[ClapGui] %s: container still not a child of the editor window after 1 s",
                    nameUtf8_.c_str());
        return;
    }
    syncContainerBounds();

    clap_window_t window{};
    window.api   = kGuiWindowApi;
#ifdef _WIN32
    window.win32 = container_;
#else
    window.x11   = container_;
#endif
    if (!gui_->set_parent(plugin_, &window))
    {
        attached_ = true;
        hostLog("[ClapGui] %s: set_parent(container) returned false", nameUtf8_.c_str());
        requestCloseWindow("set_parent failed");
        return;
    }
    const bool shown = gui_->show(plugin_);
    attached_ = true;
    hostLog("[ClapGui] %s: set_parent(container 0x%llX, child of 0x%llX) ok, show() -> %s; editor %dx%d "
            "logical, plugin %ux%u physical, scale %.2f",
            nameUtf8_.c_str(), (unsigned long long)(uintptr_t)container_, (unsigned long long)(uintptr_t)top,
            shown ? "ok" : "false", getWidth(), getHeight(), (unsigned)physW_, (unsigned)physH_, scale_);
}

void ClapEditor::rescale(double newScale)
{
    const double oldScale = scale_;
    scale_ = newScale;
    if (floating_)
    {
        hostLog("[ClapGui] %s: display scale %.2f -> %.2f (floating window: the plugin handles it)",
                nameUtf8_.c_str(), oldScale, newScale);
        return;
    }
    scaleAccepted_ = gui_->set_scale != nullptr && gui_->set_scale(plugin_, newScale);
    std::uint32_t w = physW_, h = physH_;
    const bool got = gui_->get_size(plugin_, &w, &h) && w > 0 && h > 0;
    hostLog("[ClapGui] %s: display scale %.2f -> %.2f: set_scale -> %s, get_size -> %s %ux%u physical",
            nameUtf8_.c_str(), oldScale, newScale,
            scaleAccepted_ ? "true" : "false (plugin handles DPI itself, no host rescale)",
            got ? "ok" : "failed", (unsigned)w, (unsigned)h);
    if (got)
        applyPluginSize(w, h, "DPI change");
    else
        applyPhysicalToComponent(physW_, physH_);
}

void ClapEditor::refreshHints()
{
    if (floating_ || !canResize_)
    {
        constrainer_.setHints(nullptr);
        return;
    }
    clap_gui_resize_hints_t hints{};
    const bool have = gui_->get_resize_hints != nullptr && gui_->get_resize_hints(plugin_, &hints);
    constrainer_.setHints(have ? &hints : nullptr);
    if (have)
        hostLog("[ClapGui] %s: resize hints: horizontal %s, vertical %s, aspect %s %u:%u", nameUtf8_.c_str(),
                hints.can_resize_horizontally ? "yes" : "no", hints.can_resize_vertically ? "yes" : "no",
                hints.preserve_aspect_ratio ? "kept" : "free", (unsigned)hints.aspect_ratio_width,
                (unsigned)hints.aspect_ratio_height);
    else
        hostLog("[ClapGui] %s: resizable, no resize hints (adjust_size only)", nameUtf8_.c_str());
}

// ═════════════════════════════════════════════════════════════════════════════
// Sizes
// ═════════════════════════════════════════════════════════════════════════════

int ClapEditor::toLogical(std::uint32_t physical) const noexcept
{
    return std::max(1, juce::roundToInt(static_cast<double>(physical) / scale_));
}

std::uint32_t ClapEditor::toPhysical(int logical) const noexcept
{
    return static_cast<std::uint32_t>(std::max(1, juce::roundToInt(logical * scale_)));
}

void ClapEditor::applyPhysicalToComponent(std::uint32_t width, std::uint32_t height)
{
    const juce::ScopedValueSetter<bool> guard(applyingSize_, true);
    // The DocumentWindow follows its content (setContentOwned(…, resizeToFit)).
    setSize(toLogical(width), toLogical(height));
    syncContainerBounds();
}

void ClapEditor::applyPluginSize(std::uint32_t width, std::uint32_t height, const char* why)
{
    physW_ = width;
    physH_ = height;
    applyPhysicalToComponent(width, height);
    hostLog("[ClapGui] %s: %s %ux%u physical -> editor %dx%d logical", nameUtf8_.c_str(), why,
            (unsigned)width, (unsigned)height, getWidth(), getHeight());
}

bool ClapEditor::clapGuiResizeNow(std::uint32_t width, std::uint32_t height)
{
    if (floating_ || !guiCreated_)
        return false;
    if (callingSetSize_)
    {
        // Inside our own set_size(): record it, resized() applies it afterwards.
        nestedResize_ = true;
        nestedW_ = width;
        nestedH_ = height;
        return true;
    }
    applyPluginSize(width, height, "request_resize");
    return true;
}

void ClapEditor::resized()
{
    hwndComp_.setBounds(getLocalBounds());
    if (floating_ || applyingSize_ || !guiCreated_)
        return;

    const std::uint32_t pw = toPhysical(getWidth()), ph = toPhysical(getHeight());
    // Rounding between logical and physical can differ by one pixel at
    // fractional scales: that is the plugin's size already.
    if (std::abs(toLogical(physW_) - getWidth()) <= 1 && std::abs(toLogical(physH_) - getHeight()) <= 1
        && (pw == physW_ || std::abs(static_cast<int>(pw) - static_cast<int>(physW_)) <= 1)
        && (ph == physH_ || std::abs(static_cast<int>(ph) - static_cast<int>(physH_)) <= 1))
        return;

    if (!canResize_)
    {
        applyPhysicalToComponent(physW_, physH_);   // fixed-size GUI: snap back
        return;
    }

    // Host-initiated resize (user drag): adjust_size → set_size (gui.h).
    std::uint32_t w = pw, h = ph;
    if (gui_->adjust_size != nullptr)
        gui_->adjust_size(plugin_, &w, &h);
    bool ok = false;
    nestedResize_ = false;
    {
        const juce::ScopedValueSetter<bool> inSetSize(callingSetSize_, true);
        ok = gui_->set_size != nullptr && gui_->set_size(plugin_, w, h);
    }
    if (nestedResize_)
    {
        w = nestedW_;
        h = nestedH_;
        nestedResize_ = false;
    }
    else if (!ok)
    {
        std::uint32_t gw = physW_, gh = physH_;
        if (gui_->get_size(plugin_, &gw, &gh) && gw > 0 && gh > 0)
            w = gw, h = gh;
        else
            w = physW_, h = physH_;
    }
    hostLog("[ClapGui] %s: user resize %ux%u -> adjust_size %ux%u -> set_size %s", nameUtf8_.c_str(),
            (unsigned)pw, (unsigned)ph, (unsigned)w, (unsigned)h, ok ? "ok" : "false (kept the plugin's size)");
    physW_ = w;
    physH_ = h;
    if (std::abs(toLogical(w) - getWidth()) > 1 || std::abs(toLogical(h) - getHeight()) > 1)
        applyPhysicalToComponent(w, h);
}

void ClapEditor::adjustLogicalBounds(juce::Rectangle<int>& bounds) const
{
    if (!guiCreated_ || gui_->adjust_size == nullptr)
        return;
    std::uint32_t w = toPhysical(bounds.getWidth()), h = toPhysical(bounds.getHeight());
    if (gui_->adjust_size(plugin_, &w, &h) && w > 0 && h > 0)
        bounds.setSize(toLogical(w), toLogical(h));
}

void ClapEditor::HintConstrainer::setHints(const clap_gui_resize_hints_t* hints)
{
    setMinimumSize(32, 32);
    if (hints == nullptr)
    {
        lockWidth_ = lockHeight_ = false;
        setFixedAspectRatio(0.0);
        return;
    }
    lockWidth_  = !hints->can_resize_horizontally;
    lockHeight_ = !hints->can_resize_vertically;
    const bool keepAspect = hints->preserve_aspect_ratio && !lockWidth_ && !lockHeight_
                         && hints->aspect_ratio_width > 0 && hints->aspect_ratio_height > 0;
    setFixedAspectRatio(keepAspect ? static_cast<double>(hints->aspect_ratio_width)
                                         / static_cast<double>(hints->aspect_ratio_height)
                                   : 0.0);
}

void ClapEditor::HintConstrainer::checkBounds(juce::Rectangle<int>& bounds, const juce::Rectangle<int>& previous,
                                              const juce::Rectangle<int>& limits, bool isStretchingTop,
                                              bool isStretchingLeft, bool isStretchingBottom,
                                              bool isStretchingRight)
{
    if (lockWidth_)
        bounds.setWidth(previous.getWidth());
    if (lockHeight_)
        bounds.setHeight(previous.getHeight());
    juce::ComponentBoundsConstrainer::checkBounds(bounds, previous, limits, isStretchingTop, isStretchingLeft,
                                                  isStretchingBottom, isStretchingRight);
    editor_.adjustLogicalBounds(bounds);
}

// ═════════════════════════════════════════════════════════════════════════════
// Misc
// ═════════════════════════════════════════════════════════════════════════════

void ClapEditor::requestCloseWindow(const char* why)
{
    if (closeRequested_)
        return;
    closeRequested_ = true;
    // The editor host's DocumentWindow close path (EditorHostMain: stop the
    // audio pump → CLSD → quit) keeps the engine's editor state consistent.
    if (auto* dw = findParentComponentOfClass<juce::DocumentWindow>())
    {
        hostLog("[ClapGui] %s: %s - closing the editor window", nameUtf8_.c_str(), why);
        dw->closeButtonPressed();
        return;
    }
    hostLog("[ClapGui] %s: %s - no DocumentWindow, hiding the editor", nameUtf8_.c_str(), why);
    if (auto* top = getTopLevelComponent())
        top->setVisible(false);
}

void ClapEditor::timerCallback()
{
    if (guiCreated_)
        owner_.editorPollFlush();
}

void ClapEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colours::black);
    if (!floating_)
        return;
    g.setColour(juce::Colours::lightgrey);
    g.setFont(juce::FontOptions(14.0f));
    g.drawFittedText(juce::String::fromUTF8(nameUtf8_.c_str()) + "\nPlugin window opened separately",
                     getLocalBounds().reduced(10), juce::Justification::centred, 2);
}

} // namespace xleth::clap
