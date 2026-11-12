#include "audio/clap/ClapPluginInstance.h"
#include "audio/clap/ClapEditor.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>

#include <intrin.h>

namespace xleth::clap {

namespace {

constexpr int kNoteValue = 0, kNoteBegin = 1, kNoteEnd = 2;
constexpr std::uint32_t kNoteRingSize = 1024;
constexpr float kQuietLevel = 1.0e-6f;   // CONTINUE_IF_NOT_QUIET threshold (~-120 dBFS)

// Set while the main thread forwards a plugin gesture to JUCE, so the
// instance's own gesture listener does not echo it back to the plugin.
thread_local bool t_forwardingPluginGesture = false;

struct ForwardingGuard
{
    ForwardingGuard() noexcept  { t_forwardingPluginGesture = true; }
    ~ForwardingGuard() noexcept { t_forwardingPluginGesture = false; }
};

std::uint32_t nowMs() noexcept
{
    return juce::Time::getMillisecondCounter();
}

juce::AudioChannelSet channelSetFor(std::uint32_t channels)
{
    if (channels == 1) return juce::AudioChannelSet::mono();
    if (channels == 2) return juce::AudioChannelSet::stereo();
    return juce::AudioChannelSet::canonicalChannelSet(static_cast<int>(channels));
}



// clap_ostream / clap_istream over JUCE memory streams. stream.h: the host may
// limit how much is read or written per call; return the byte count, 0 at end
// of file (read), -1 on error.
int64_t CLAP_ABI ostreamWrite(const clap_ostream_t* stream, const void* buffer, uint64_t size)
{
    auto* out = static_cast<juce::MemoryOutputStream*>(stream->ctx);
    if (out == nullptr || (buffer == nullptr && size > 0))
        return -1;
    if (size == 0)
        return 0;
    const auto chunk = static_cast<size_t>(std::min<uint64_t>(size, 1u << 30));
    return out->write(buffer, chunk) ? static_cast<int64_t>(chunk) : -1;
}

int64_t CLAP_ABI istreamRead(const clap_istream_t* stream, void* buffer, uint64_t size)
{
    auto* in = static_cast<juce::MemoryInputStream*>(stream->ctx);
    if (in == nullptr || (buffer == nullptr && size > 0))
        return -1;
    if (size == 0)
        return 0;
    const int chunk = static_cast<int>(std::min<uint64_t>(size, static_cast<uint64_t>(INT_MAX)));
    return static_cast<int64_t>(std::max(0, in->read(buffer, chunk)));
}

} // namespace

// ═════════════════════════════════════════════════════════════════════════════
// ClapParameter
// ═════════════════════════════════════════════════════════════════════════════

ClapParameter::ClapParameter(ClapPluginInstance& owner, int index, const clap_param_info_t& info,
                             double value)
    : owner_(owner), index_(index), id_(info.id), idString_(juce::String((juce::uint32)info.id)),
      flags_(info.flags), min_(info.min_value), max_(info.max_value), default_(info.default_value),
      current_(value), pending_(value),
      name_(juce::String::fromUTF8(info.name))
{
}

double ClapParameter::toPlain(float normalised) const noexcept
{
    const double lo = min_.load(std::memory_order_acquire);
    const double hi = max_.load(std::memory_order_acquire);
    const double n  = std::clamp(static_cast<double>(normalised), 0.0, 1.0);
    double plain = lo + n * (hi - lo);
    if (isStepped())
        plain = std::round(plain);
    return std::clamp(plain, std::min(lo, hi), std::max(lo, hi));
}

float ClapParameter::toNormalised(double plain) const noexcept
{
    const double lo = min_.load(std::memory_order_acquire);
    const double hi = max_.load(std::memory_order_acquire);
    if (!(hi > lo))
        return 0.0f;
    return static_cast<float>(std::clamp((plain - lo) / (hi - lo), 0.0, 1.0));
}

float ClapParameter::getValue() const
{
    return toNormalised(current_.load(std::memory_order_acquire));
}

void ClapParameter::setValue(float newValue)
{
    // params.h: a read-only parameter "can't be changed by the host".
    if (isReadOnly())
        return;
    const double plain = toPlain(newValue);
    current_.store(plain, std::memory_order_release);
    pending_.store(plain, std::memory_order_release);
    owner_.markParamDirty(index_);
}

float ClapParameter::getDefaultValue() const
{
    return toNormalised(default_.load(std::memory_order_acquire));
}

juce::String ClapParameter::getName(int maximumStringLength) const
{
    const juce::SpinLock::ScopedLockType lock(textLock_);
    return maximumStringLength > 0 ? name_.substring(0, maximumStringLength) : name_;
}

juce::String ClapParameter::getText(float normalisedValue, int maximumStringLength) const
{
    const double plain = toPlain(normalisedValue);
    juce::String text;
    if (isMainThread() && owner_.valueToText(id_, plain, text))
    {
        const juce::SpinLock::ScopedLockType lock(textLock_);
        lastTextPlain_ = plain;
        lastText_      = text;
        haveLastText_  = true;
    }
    else
    {
        // value_to_text is [main-thread]: other callers get the last text the
        // main thread produced for this value, else a plain number.
        bool cached = false;
        {
            const juce::SpinLock::ScopedTryLockType lock(textLock_);
            if (lock.isLocked() && haveLastText_ && lastTextPlain_ == plain)
            {
                text   = lastText_;
                cached = true;
            }
        }
        if (!cached)
            text = isStepped() ? juce::String(static_cast<juce::int64>(plain)) : juce::String(plain, 3);
    }
    return maximumStringLength > 0 ? text.substring(0, maximumStringLength) : text;
}

float ClapParameter::getValueForText(const juce::String& text) const
{
    double plain = 0.0;
    if (isMainThread() && owner_.textToValue(id_, text, plain))
        return toNormalised(plain);
    return toNormalised(text.getDoubleValue());
}

int ClapParameter::getNumSteps() const
{
    if (!isStepped())
        return juce::AudioProcessor::getDefaultNumParameterSteps();
    const double range = max_.load(std::memory_order_acquire) - min_.load(std::memory_order_acquire);
    // IS_STEPPED → numSteps = max - min + 1.
    return std::max(2, static_cast<int>(std::llround(range)) + 1);
}

bool ClapParameter::isDiscrete() const
{
    return isStepped();
}

bool ClapParameter::isBoolean() const
{
    return isStepped() && getNumSteps() == 2;
}

bool ClapParameter::isAutomatable() const
{
    const auto f = getClapFlags();
    return (f & CLAP_PARAM_IS_AUTOMATABLE) != 0
        && (f & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) == 0;
}

void ClapParameter::updateInfo(const clap_param_info_t& info)
{
    flags_.store(info.flags, std::memory_order_release);
    min_.store(info.min_value, std::memory_order_release);
    max_.store(info.max_value, std::memory_order_release);
    default_.store(info.default_value, std::memory_order_release);
    const juce::SpinLock::ScopedLockType lock(textLock_);
    name_ = juce::String::fromUTF8(info.name);
    haveLastText_ = false;
}

void ClapParameter::clearTextCache()
{
    const juce::SpinLock::ScopedLockType lock(textLock_);
    haveLastText_ = false;
}

// ═════════════════════════════════════════════════════════════════════════════
// ClapPluginInstance: creation / destruction
// ═════════════════════════════════════════════════════════════════════════════

ClapPluginInstance::PortLayout ClapPluginInstance::queryPorts(const clap_plugin_t* plugin)
{
    PortLayout layout;
    if (plugin == nullptr || plugin->get_extension == nullptr)
        return layout;
    auto* ports = static_cast<const clap_plugin_audio_ports_t*>(
        plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS));
    if (ports == nullptr || ports->count == nullptr || ports->get == nullptr)
        return layout;   // audio-ports.h: no extension → no audio ports

    for (int dir = 0; dir < 2; ++dir)
    {
        const bool isInput = dir == 0;
        auto& channels = isInput ? layout.inChannels : layout.outChannels;
        const std::uint32_t count = ports->count(plugin, isInput);
        for (std::uint32_t i = 0; i < count && i < 64; ++i)
        {
            clap_audio_port_info_t info{};
            if (!ports->get(plugin, i, isInput, &info))
            {
                channels.push_back(0);
                continue;
            }
            channels.push_back(info.channel_count);
            if (i == 0)
                (isInput ? layout.mainInName : layout.mainOutName) = juce::String::fromUTF8(info.name);
        }
    }
    return layout;
}

std::unique_ptr<ClapPluginInstance> ClapPluginInstance::create(std::shared_ptr<ClapModule> module,
                                                               const char* clapId,
                                                               const juce::PluginDescription& desc,
                                                               double sampleRate, int blockSize,
                                                               juce::String& error)
{
    XLETH_CLAP_EXPECT_MAIN("ClapPluginInstance::create");
    if (module == nullptr || module->pluginFactory() == nullptr || clapId == nullptr)
    {
        error = "no CLAP factory";
        return nullptr;
    }

    const auto* factory = module->pluginFactory();
    auto host = std::make_unique<ClapHost>(desc.name);

    const clap_plugin_t* plugin = factory->create_plugin(factory, host->clapHost(), clapId);
    if (plugin == nullptr)
    {
        error = "create_plugin returned null";
        hostLog("[ClapHost] %s: %s", clapId, error.toRawUTF8());
        return nullptr;
    }
    host->attachPlugin(plugin);

    // [main-thread]. The plugin may use host extensions in here.
    if (plugin->init == nullptr || !plugin->init(plugin))
    {
        error = "plugin init returned false";
        hostLog("[ClapHost] %s: %s", clapId, error.toRawUTF8());
        host->detachPlugin();
        plugin->destroy(plugin);
        return nullptr;
    }
    host->markPluginInitialised();

    PortLayout ports = queryPorts(plugin);
    if (ports.mainOut() == 0)
    {
        error = "no main audio output port";
        hostLog("[ClapHost] %s: %s - not hosted as an effect", clapId, error.toRawUTF8());
        host->detachPlugin();
        plugin->destroy(plugin);
        return nullptr;
    }

    std::unique_ptr<ClapPluginInstance> instance(
        new ClapPluginInstance(std::move(module), std::move(host), plugin, desc, std::move(ports)));
    instance->setRateAndBufferSizeDetails(sampleRate, blockSize);
    return instance;
}

juce::AudioProcessor::BusesProperties ClapPluginInstance::busesFor(const PortLayout& ports)
{
    BusesProperties props;
    if (ports.mainIn() > 0)
        props = props.withInput(ports.mainInName.isNotEmpty() ? ports.mainInName : juce::String("Input"),
                                channelSetFor(ports.mainIn()), true);
    if (ports.mainOut() > 0)
        props = props.withOutput(ports.mainOutName.isNotEmpty() ? ports.mainOutName : juce::String("Output"),
                                 channelSetFor(ports.mainOut()), true);
    return props;
}

ClapPluginInstance::ClapPluginInstance(std::shared_ptr<ClapModule> module, std::unique_ptr<ClapHost> host,
                                       const clap_plugin_t* plugin, const juce::PluginDescription& desc,
                                       PortLayout ports)
    : juce::AudioPluginInstance(busesFor(ports)),
      module_(std::move(module)), host_(std::move(host)), plugin_(plugin),
      description_(desc), name_(desc.name), ports_(std::move(ports))
{
    auto ext = [this](const char* id) { return plugin_->get_extension(plugin_, id); };
    paramsExt_  = static_cast<const clap_plugin_params_t*>(ext(CLAP_EXT_PARAMS));
    stateExt_   = static_cast<const clap_plugin_state_t*>(ext(CLAP_EXT_STATE));
    latencyExt_ = static_cast<const clap_plugin_latency_t*>(ext(CLAP_EXT_LATENCY));
    tailExt_    = static_cast<const clap_plugin_tail_t*>(ext(CLAP_EXT_TAIL));

    // P7: GUI support is decided once here ([main-thread] is_api_supported).
    // Embedded win32 is preferred; floating win32 is the fallback.
    guiExt_ = static_cast<const clap_plugin_gui_t*>(ext(CLAP_EXT_GUI));
    if (guiExt_ != nullptr && guiExt_->is_api_supported != nullptr && guiExt_->create != nullptr
        && guiExt_->destroy != nullptr && guiExt_->get_size != nullptr && guiExt_->show != nullptr)
    {
        if (guiExt_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, false) && guiExt_->set_parent != nullptr)
            guiMode_ = GuiMode::embedded;
        else if (guiExt_->is_api_supported(plugin_, CLAP_WINDOW_API_WIN32, true))
            guiMode_ = GuiMode::floating;
    }
    hostLog("[ClapGui] %s: gui extension %s, win32 %s", name_.toRawUTF8(), guiExt_ ? "yes" : "no",
            guiMode_ == GuiMode::embedded ? "embedded" : guiMode_ == GuiMode::floating ? "floating only"
                                                                                     : "unsupported - no editor");

    // Effects that declare note inputs are still effects: no note ports are
    // created and no note events are sent.
    if (auto* notes = static_cast<const clap_plugin_note_ports_t*>(ext(CLAP_EXT_NOTE_PORTS)))
        if (notes->count != nullptr && notes->count(plugin_, true) > 0)
            hostLog("[ClapHost] %s declares %u note input port(s) - hosted as an effect, no note events are sent",
                    name_.toRawUTF8(), (unsigned)notes->count(plugin_, true));

    if (ports_.inChannels.size() > 1 || ports_.outChannels.size() > 1)
        hostLog("[ClapHost] %s: %d input / %d output port(s) - only the main ports are routed in v1; "
                "extra inputs get silence, extra outputs are discarded",
                name_.toRawUTF8(), (int)ports_.inChannels.size(), (int)ports_.outChannels.size());
    if (ports_.mainIn() > 2 || ports_.mainOut() > 2)
        hostLog("[ClapHost] %s: main port is %u in / %u out channels - only mono and stereo layouts are "
                "accepted; channels are mapped best-effort", name_.toRawUTF8(),
                (unsigned)ports_.mainIn(), (unsigned)ports_.mainOut());

    buildParameters();

    notes_.assign(kNoteRingSize, ParamNote{});
    process_.audio_inputs_count  = 0;
    process_.audio_outputs_count = 0;

    host_->setDelegate(this);

    hostLog("[ClapHost] instance \"%s\": main %u in / %u out, %d parameter(s), state %s, latency %s, tail %s",
            name_.toRawUTF8(), (unsigned)ports_.mainIn(), (unsigned)ports_.mainOut(), (int)params_.size(),
            stateExt_ ? "yes" : "no", latencyExt_ ? "yes" : "no", tailExt_ ? "yes" : "no");
}

ClapPluginInstance::~ClapPluginInstance()
{
    XLETH_CLAP_EXPECT_MAIN("ClapPluginInstance::~ClapPluginInstance");

    // P7 teardown rule: the plugin's GUI is hidden and destroyed before the
    // plugin. Normally the editor is already gone (the editor host destroys its
    // window first); this covers any owner that deletes the instance first.
    if (auto* editor = dynamic_cast<ClapEditor*>(getActiveEditor()))
        editor->destroyPluginGui("instance destroyed while its editor was open");
    host_->setGuiHandler(nullptr);

    for (auto* p : params_)
        p->removeListener(this);

    host_->setDelegate(nullptr);   // no more restart/flush servicing

    if (!wedged_)
    {
        quiesceAudio();
        deactivatePlugin();
    }

    host_->detachPlugin();         // no more on_main_thread / timers
    if (!wedged_)
        plugin_->destroy(plugin_);
    else
        hostLog("[ClapHost] %s: audio role never released - plugin instance leaked rather than "
                "destroyed under a running process()", name_.toRawUTF8());

    const auto s = getStats();
    hostLog("[ClapHost] instance \"%s\" destroyed: %llu process call(s), %llu restart(s), "
            "%llu stop(s) on the audio thread, %llu on the main thread, %llu idle flush(es), "
            "%llu param event(s) in, %llu notification(s) out, %llu dropped",
            name_.toRawUTF8(), (unsigned long long)s.processCalls, (unsigned long long)s.restarts,
            (unsigned long long)s.stopsOnAudioThread, (unsigned long long)s.stopsOnMainThread,
            (unsigned long long)(s.flushesMain + s.flushesAudioRole),
            (unsigned long long)s.paramEventsIn, (unsigned long long)s.paramNotificationsOut,
            (unsigned long long)s.droppedNotifications);

    host_.reset();     // after destroy(): the clap_host_t must outlive the plugin
    module_.reset();   // deinit + FreeLibrary if this was the last instance
}

void ClapPluginInstance::fillInPluginDescription(juce::PluginDescription& d) const
{
    d = description_;
    d.numInputChannels  = static_cast<int>(ports_.mainIn());
    d.numOutputChannels = static_cast<int>(ports_.mainOut());
}

ClapPluginInstance::Stats ClapPluginInstance::getStats() const noexcept
{
    auto r = [](const std::atomic<std::uint64_t>& a) { return a.load(std::memory_order_relaxed); };
    return { r(processCalls_), r(restarts_), r(flushesMain_), r(flushesAudioRole_), r(stopsOnAudio_),
             r(stopsOnMain_), r(sleeps_), r(paramEventsIn_), r(notificationsOut_), r(droppedNotes_) };
}

// ═════════════════════════════════════════════════════════════════════════════
// Parameters
// ═════════════════════════════════════════════════════════════════════════════

void ClapPluginInstance::buildParameters()
{
    const std::uint32_t count = (paramsExt_ != nullptr && paramsExt_->count != nullptr)
                              ? paramsExt_->count(plugin_) : 0u;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        clap_param_info_t info{};
        if (!paramsExt_->get_info(plugin_, i, &info))
            continue;
        double value = info.default_value;
        if (paramsExt_->get_value != nullptr)
            paramsExt_->get_value(plugin_, info.id, &value);

        const int index = static_cast<int>(params_.size());
        auto param = std::make_unique<ClapParameter>(*this, index, info, value);
        auto* raw = param.get();
        addHostedParameter(std::move(param));
        params_.push_back(raw);
        idToIndex_.emplace_back(info.id, index);
        if (raw->isBypass() && bypassParam_ == nullptr)
            bypassParam_ = raw;
        raw->addListener(this);
    }
    std::sort(idToIndex_.begin(), idToIndex_.end());

    const int n = static_cast<int>(params_.size());
    dirtyWords_ = (n + 63) / 64;
    if (dirtyWords_ > 0)
    {
        dirtyValue_ = std::make_unique<std::atomic<std::uint64_t>[]>(static_cast<size_t>(dirtyWords_));
        dirtyBegin_ = std::make_unique<std::atomic<std::uint64_t>[]>(static_cast<size_t>(dirtyWords_));
        dirtyEnd_   = std::make_unique<std::atomic<std::uint64_t>[]>(static_cast<size_t>(dirtyWords_));
        for (int w = 0; w < dirtyWords_; ++w)
        {
            dirtyValue_[w].store(0); dirtyBegin_[w].store(0); dirtyEnd_[w].store(0);
        }
    }
    gestureOpen_.assign(static_cast<size_t>(n), 0);

    // Worst case per block: begin + value + end for every parameter.
    inEvents_.reserve(static_cast<std::uint32_t>(3 * n + 8));
    outEvents_.reserve(static_cast<std::uint32_t>(std::max(256, 4 * n)));
}

int ClapPluginInstance::indexForClapId(clap_id id) const noexcept
{
    auto it = std::lower_bound(idToIndex_.begin(), idToIndex_.end(), std::make_pair(id, INT_MIN));
    return (it != idToIndex_.end() && it->first == id) ? it->second : -1;
}

void ClapPluginInstance::markParamDirty(int index) noexcept
{
    if (index < 0 || index >= static_cast<int>(params_.size()))
        return;
    dirtyValue_[index >> 6].fetch_or(1ull << (index & 63), std::memory_order_acq_rel);
}

bool ClapPluginInstance::anyParamDirty() const noexcept
{
    for (int w = 0; w < dirtyWords_; ++w)
        if ((dirtyValue_[w].load(std::memory_order_acquire) | dirtyBegin_[w].load(std::memory_order_acquire)
             | dirtyEnd_[w].load(std::memory_order_acquire)) != 0)
            return true;
    return false;
}

void ClapPluginInstance::clearDirtyParams() noexcept
{
    for (int w = 0; w < dirtyWords_; ++w)
    {
        dirtyValue_[w].store(0, std::memory_order_release);
        dirtyBegin_[w].store(0, std::memory_order_release);
        dirtyEnd_[w].store(0, std::memory_order_release);
    }
}

void ClapPluginInstance::parameterGestureChanged(int parameterIndex, bool gestureIsStarting)
{
    if (t_forwardingPluginGesture || parameterIndex < 0 || parameterIndex >= static_cast<int>(params_.size()))
        return;
    if (params_[static_cast<size_t>(parameterIndex)]->isReadOnly())
        return;
    auto& words = gestureIsStarting ? dirtyBegin_ : dirtyEnd_;
    words[parameterIndex >> 6].fetch_or(1ull << (parameterIndex & 63), std::memory_order_acq_rel);
}

void ClapPluginInstance::collectHostParamEvents() noexcept
{
    // Gesture begins, then values, then gesture ends; everything at time 0.
    auto drain = [this](std::unique_ptr<std::atomic<std::uint64_t>[]>& words, int kind)
    {
        for (int w = 0; w < dirtyWords_; ++w)
        {
            std::uint64_t bits = words[w].exchange(0, std::memory_order_acq_rel);
            while (bits != 0)
            {
                unsigned long bit = 0;
                _BitScanForward64(&bit, bits);
                const int index = w * 64 + static_cast<int>(bit);
                const auto* p = params_[static_cast<size_t>(index)];
                const bool ok = kind == kNoteValue
                    ? inEvents_.pushParamValue(p->getClapId(), p->getPendingPlain(), 0)
                    : inEvents_.pushGesture(kind == kNoteBegin ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                                               : CLAP_EVENT_PARAM_GESTURE_END,
                                            p->getClapId(), 0);
                if (!ok)
                {
                    words[w].fetch_or(bits, std::memory_order_acq_rel);   // next block
                    return;
                }
                paramEventsIn_.fetch_add(1, std::memory_order_relaxed);
                bits &= bits - 1;
            }
        }
    };
    if (dirtyWords_ == 0)
        return;
    drain(dirtyBegin_, kNoteBegin);
    drain(dirtyValue_, kNoteValue);
    drain(dirtyEnd_,   kNoteEnd);
}

void ClapPluginInstance::pushNote(int index, int kind, double plain) noexcept
{
    const auto head = noteHead_.load(std::memory_order_relaxed);
    const auto tail = noteTail_.load(std::memory_order_acquire);
    if (head - tail >= kNoteRingSize)
    {
        droppedNotes_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    notes_[head % kNoteRingSize] = { index, kind, plain };
    noteHead_.store(head + 1, std::memory_order_release);
    notificationsOut_.fetch_add(1, std::memory_order_relaxed);
}

void ClapPluginInstance::handleOutputEvents() noexcept
{
    const std::uint32_t n = outEvents_.size();
    for (std::uint32_t i = 0; i < n; ++i)
    {
        const auto& e = outEvents_.get(i);
        switch (e.header.type)
        {
            case CLAP_EVENT_PARAM_VALUE:
            {
                const int index = indexForClapId(e.value.param_id);
                if (index < 0) break;
                params_[static_cast<size_t>(index)]->setCurrentPlain(e.value.value);
                pushNote(index, kNoteValue, e.value.value);
                break;
            }
            case CLAP_EVENT_PARAM_GESTURE_BEGIN:
            case CLAP_EVENT_PARAM_GESTURE_END:
            {
                const int index = indexForClapId(e.gesture.param_id);
                if (index >= 0)
                    pushNote(index, e.header.type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? kNoteBegin : kNoteEnd, 0.0);
                break;
            }
            default:
                break;
        }
    }
    outEvents_.clear();
}

void ClapPluginInstance::drainParamNotes()
{
    auto tail = noteTail_.load(std::memory_order_relaxed);
    const auto head = noteHead_.load(std::memory_order_acquire);
    while (tail != head)
    {
        const ParamNote note = notes_[tail % kNoteRingSize];
        ++tail;
        if (note.index < 0 || note.index >= static_cast<int>(params_.size()))
            continue;
        auto* p = params_[static_cast<size_t>(note.index)];
        auto& open = gestureOpen_[static_cast<size_t>(note.index)];
        if (note.kind == kNoteValue)
        {
            p->sendValueChangedMessageToListeners(p->toNormalised(note.plain));
        }
        else if (note.kind == kNoteBegin && open == 0)
        {
            open = 1;
            ForwardingGuard guard;
            p->beginChangeGesture();
        }
        else if (note.kind == kNoteEnd && open != 0)
        {
            open = 0;
            ForwardingGuard guard;
            p->endChangeGesture();
        }
    }
    noteTail_.store(tail, std::memory_order_release);
}

void ClapPluginInstance::refreshParamInfos()
{
    if (paramsExt_ == nullptr)
        return;
    const std::uint32_t count = paramsExt_->count(plugin_);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        clap_param_info_t info{};
        if (!paramsExt_->get_info(plugin_, i, &info))
            continue;
        const int index = indexForClapId(info.id);
        if (index >= 0)
            params_[static_cast<size_t>(index)]->updateInfo(info);
    }
}

void ClapPluginInstance::refreshParamValues()
{
    if (paramsExt_ == nullptr || paramsExt_->get_value == nullptr)
        return;
    for (auto* p : params_)
    {
        double v = 0.0;
        if (!paramsExt_->get_value(plugin_, p->getClapId(), &v))
            continue;
        if (v == p->getCurrentPlain())
            continue;
        p->setCurrentPlain(v);
        p->sendValueChangedMessageToListeners(p->toNormalised(v));
    }
}

void ClapPluginInstance::clapRescanParams(clap_param_rescan_flags flags)
{
    XLETH_CLAP_EXPECT_MAIN("params.rescan");
    if ((flags & CLAP_PARAM_RESCAN_ALL) != 0)
    {
        // JUCE cannot add or remove parameters on a live processor: keep the
        // list, refresh what still exists.
        if (!loggedStructuralRescan_)
        {
            loggedStructuralRescan_ = true;
            hostLog("[ClapHost] structural param rescan ignored (%s): infos and values refreshed for "
                    "the parameters that still exist", name_.toRawUTF8());
        }
        refreshParamInfos();
        refreshParamValues();
        return;
    }
    if ((flags & (CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_TEXT)) != 0)
    {
        refreshParamInfos();
        for (auto* p : params_)
            p->clearTextCache();
    }
    if ((flags & CLAP_PARAM_RESCAN_VALUES) != 0)
        refreshParamValues();
}

bool ClapPluginInstance::valueToText(clap_id id, double plain, juce::String& out) const
{
    if (paramsExt_ == nullptr || paramsExt_->value_to_text == nullptr || !isMainThread())
        return false;
    char buf[CLAP_NAME_SIZE] = {};
    if (!paramsExt_->value_to_text(plugin_, id, plain, buf, sizeof(buf)))
        return false;
    buf[sizeof(buf) - 1] = '\0';
    out = juce::String::fromUTF8(buf);
    return true;
}

bool ClapPluginInstance::textToValue(clap_id id, const juce::String& text, double& out) const
{
    if (paramsExt_ == nullptr || paramsExt_->text_to_value == nullptr || !isMainThread())
        return false;
    return paramsExt_->text_to_value(plugin_, id, text.toRawUTF8(), &out);
}

void ClapPluginInstance::flushOnThisThread()
{
    // Caller: the main thread while the plugin is inactive, or the audio-role
    // holder while it is active.
    if (paramsExt_ == nullptr || paramsExt_->flush == nullptr)
        return;
    inEvents_.clear();
    outEvents_.clear();
    collectHostParamEvents();
    paramsExt_->flush(plugin_, inEvents_.clapList(), outEvents_.clapList());
    handleOutputEvents();
    inEvents_.clear();
}

void ClapPluginInstance::flushIfIdle(bool countAsIdleFlush)
{
    if (paramsExt_ == nullptr || paramsExt_->flush == nullptr || wedged_)
        return;
    if (!activated_)
    {
        flushOnThisThread();          // [!active → main-thread]
        if (countAsIdleFlush)
            flushesMain_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (audioRanRecently())
        return;                       // the next process() carries it
    int expected = kRoleFree;
    if (!audioRole_.compare_exchange_strong(expected, kRoleMain, std::memory_order_acquire))
        return;                       // processing right now - same
    {
        ScopedAudioThread asAudio;    // [active → audio-thread]; exclusive via the role
        flushOnThisThread();
    }
    releaseAudioRole();
    if (countAsIdleFlush)
        flushesAudioRole_.fetch_add(1, std::memory_order_relaxed);
}

void ClapPluginInstance::flushPendingBlocking()
{
    if (!anyParamDirty() || paramsExt_ == nullptr || wedged_)
        return;
    if (!activated_)
    {
        flushOnThisThread();
        flushesMain_.fetch_add(1, std::memory_order_relaxed);
        drainParamNotes();
        return;
    }
    // A running callback delivers them within a block.
    const auto deadline = nowMs() + static_cast<std::uint32_t>(2 * blockMs() + 50);
    while (anyParamDirty() && audioRanRecently() && static_cast<std::int32_t>(deadline - nowMs()) > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (anyParamDirty() && acquireAudioRole(1000))
    {
        {
            ScopedAudioThread asAudio;
            flushOnThisThread();
        }
        releaseAudioRole();
        flushesAudioRole_.fetch_add(1, std::memory_order_relaxed);
    }
    drainParamNotes();
}

// ═════════════════════════════════════════════════════════════════════════════
// Main-thread service (tick)
// ═════════════════════════════════════════════════════════════════════════════

// ═════════════════════════════════════════════════════════════════════════════
// Editor (P7)
// ═════════════════════════════════════════════════════════════════════════════

juce::AudioProcessorEditor* ClapPluginInstance::createEditor()
{
    XLETH_CLAP_EXPECT_MAIN("ClapPluginInstance::createEditor");
    if (guiMode_ == GuiMode::none)
        return nullptr;
    // The engine worker drives the CLAP tick from libuv (it never pumps JUCE's
    // message queue) - that is exactly the process that must never show a
    // plugin window. Editors run in xleth-editor-host.exe only.
    if (isUsingExternalMainThreadPump())
    {
        hostLog("[ClapGui] %s: createEditor refused in the engine process - CLAP editors run in "
                "xleth-editor-host.exe", name_.toRawUTF8());
        return nullptr;
    }
    return ClapEditor::create(*this).release();
}

void ClapPluginInstance::editorPollFlush()
{
    XLETH_CLAP_EXPECT_MAIN("ClapPluginInstance::editorPollFlush");
    if (paramsExt_ == nullptr || paramsExt_->flush == nullptr || wedged_)
        return;
    if (host_->hasEverRequestedFlush())
        return;                       // the plugin asks for flushes itself
    if (activated_ && audioRanRecently())
        return;                       // processing: process() carries its events
    const auto before = notificationsOut_.load(std::memory_order_relaxed);
    flushIfIdle(false);
    ++editorPolls_;
    if (notificationsOut_.load(std::memory_order_relaxed) == before)
        return;
    ++editorPollDeliveries_;
    drainParamNotes();
    if (!loggedPollFallback_)
    {
        loggedPollFallback_ = true;
        hostLog("[ClapGui] %s: a parameter change arrived through the 30 Hz poll flush - the plugin has not "
                "called params.request_flush (compatibility fallback in use)", name_.toRawUTF8());
    }
}

ClapPluginInstance::EditorPollStats ClapPluginInstance::getEditorPollStats() const noexcept
{
    return { editorPolls_, editorPollDeliveries_, host_->hasEverRequestedFlush() };
}

void ClapPluginInstance::clapServiceMainThread(bool restartRequested, bool flushRequested)
{
    drainParamNotes();
    if (restartRequested)
        serviceRestart();
    if (flushRequested || anyParamDirty())
        flushIfIdle();
    drainParamNotes();
}

void ClapPluginInstance::serviceRestart()
{
    // request_restart: stop → deactivate → activate (same rate/block) → resume.
    // processBlock outputs bypass while this runs (bypassAudio_).
    if (!activated_ || wedged_)
        return;   // the next activate picks the change up anyway
    const int before = getLatencySamples();
    if (!quiesceAudio())
        return;
    deactivatePlugin();
    const bool ok = activatePlugin();
    resumeAudio();
    restarts_.fetch_add(1, std::memory_order_relaxed);
    hostLog("[ClapHost] %s: restart %s (latency %d -> %d samples)", name_.toRawUTF8(),
            ok ? "done" : "FAILED - plugin stays deactivated, audio bypassed", before, getLatencySamples());
    // Outside every owner path: tell the wrapper so PDC follows.
    if (latencyObserver_ != nullptr && getLatencySamples() != before)
        latencyObserver_->clapLatencyChangedOutsideOwnerPaths();
}

// ═════════════════════════════════════════════════════════════════════════════
// Lifecycle
// ═════════════════════════════════════════════════════════════════════════════

int ClapPluginInstance::blockMs() const noexcept
{
    const double sr = sampleRate_ > 0.0 ? sampleRate_ : 44100.0;
    return std::max(1, static_cast<int>(std::ceil(1000.0 * maxBlock_ / sr)));
}

bool ClapPluginInstance::audioRanRecently() const noexcept
{
    if (processCalls_.load(std::memory_order_relaxed) == 0)
        return false;
    const auto last = lastAudioMs_.load(std::memory_order_acquire);
    return static_cast<std::int32_t>(nowMs() - last) <= 2 * blockMs() + 50;
}

bool ClapPluginInstance::acquireAudioRole(int timeoutMs)
{
    const auto start = nowMs();
    for (;;)
    {
        int expected = kRoleFree;
        if (audioRole_.compare_exchange_weak(expected, kRoleMain, std::memory_order_acquire))
            return true;
        if (static_cast<std::int32_t>(nowMs() - start) > timeoutMs)
            return false;
        std::this_thread::yield();
    }
}

void ClapPluginInstance::releaseAudioRole() noexcept
{
    audioRole_.store(kRoleFree, std::memory_order_release);
}

bool ClapPluginInstance::quiesceAudio()
{
    // Step 1: from here on processBlock never enters the plugin, and the first
    // one that runs calls stop_processing() (audio thread) and clears
    // processingStarted_ - the acknowledgement.
    bypassAudio_.store(true, std::memory_order_seq_cst);

    // Step 2: wait for that acknowledgement, bounded by 2 x block + 50 ms, but
    // only if the callback is actually running.
    if (processingStarted_.load(std::memory_order_acquire) && audioRanRecently())
    {
        const auto deadline = nowMs() + static_cast<std::uint32_t>(2 * blockMs() + 50);
        while (processingStarted_.load(std::memory_order_acquire)
               && static_cast<std::int32_t>(deadline - nowMs()) > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Step 3: take the audio role. Afterwards no processBlock is inside the
    // plugin (any later one sees bypassAudio_). If processing is still
    // started, the callback is idle: stop it here, as the audio thread.
    if (!acquireAudioRole(3000))
    {
        wedged_ = true;
        hostLog("[ClapHost] %s: processBlock did not return within 3 s - teardown skipped", name_.toRawUTF8());
        return false;
    }
    if (processingStarted_.load(std::memory_order_acquire))
    {
        ScopedAudioThread asAudio;   // exclusive: we hold the audio role
        plugin_->stop_processing(plugin_);
        processingStarted_.store(false, std::memory_order_release);
        stopsOnMain_.fetch_add(1, std::memory_order_relaxed);
    }
    sleeping_ = false;
    silentRunSamples_ = 0;
    releaseAudioRole();
    return true;
}

void ClapPluginInstance::resumeAudio()
{
    if (activated_)
        bypassAudio_.store(false, std::memory_order_release);
}

bool ClapPluginInstance::activatePlugin()
{
    if (activated_ || wedged_)
        return activated_;
    host_->setBeingActivated(true);
    const bool ok = plugin_->activate(plugin_, sampleRate_, 1u, static_cast<std::uint32_t>(maxBlock_));
    host_->setBeingActivated(false);
    (void)host_->takeLatencyChanged();   // legal during activate; read below either way
    if (!ok)
    {
        hostLog("[ClapHost] %s: activate(%.1f Hz, 1..%d) failed - audio bypassed", name_.toRawUTF8(),
                sampleRate_, maxBlock_);
        return false;
    }
    activated_ = true;
    activeForAudio_.store(true, std::memory_order_release);

    std::uint32_t latency = 0;
    if (latencyExt_ != nullptr && latencyExt_->get != nullptr)
        latency = latencyExt_->get(plugin_);   // [main-thread & active]
    refreshTail();
    // Published by the owner: GuardedPluginWrapper's prepareToPlay refreshes,
    // and a restart tells the latency observer (serviceRestart).
    setLatencySamples(static_cast<int>(std::min<std::uint32_t>(latency, INT_MAX)));
    return true;
}

void ClapPluginInstance::deactivatePlugin()
{
    if (!activated_)
        return;
    activeForAudio_.store(false, std::memory_order_release);
    plugin_->deactivate(plugin_);
    activated_ = false;
}

void ClapPluginInstance::allocateBuffers()
{
    // Main thread, audio quiesced: nothing below is touched by processBlock
    // until resumeAudio().
    const int block = maxBlock_;
    dryChannels_ = std::max({ 2, static_cast<int>(ports_.mainIn()), static_cast<int>(ports_.mainOut()),
                              getTotalNumInputChannels(), getTotalNumOutputChannels() });
    dry_.assign(static_cast<size_t>(dryChannels_) * block, 0.0f);
    fold_.assign(static_cast<size_t>(block), 0.0f);
    zeros_.assign(static_cast<size_t>(block), 0.0f);

    std::uint32_t totalIn = 0, totalOut = 0;
    for (auto c : ports_.inChannels)  totalIn  += c;
    for (auto c : ports_.outChannels) totalOut += c;
    discard_.assign(static_cast<size_t>(totalOut) * block, 0.0f);
    inPtrs_.assign(totalIn, nullptr);
    outPtrs_.assign(totalOut, nullptr);

    inBufs_.assign(ports_.inChannels.size(), clap_audio_buffer_t{});
    outBufs_.assign(ports_.outChannels.size(), clap_audio_buffer_t{});
    std::uint32_t at = 0;
    for (size_t p = 0; p < ports_.inChannels.size(); ++p)
    {
        inBufs_[p].data32        = ports_.inChannels[p] > 0 ? inPtrs_.data() + at : nullptr;
        inBufs_[p].channel_count = ports_.inChannels[p];
        at += ports_.inChannels[p];
    }
    at = 0;
    for (size_t p = 0; p < ports_.outChannels.size(); ++p)
    {
        outBufs_[p].data32        = ports_.outChannels[p] > 0 ? outPtrs_.data() + at : nullptr;
        outBufs_[p].channel_count = ports_.outChannels[p];
        at += ports_.outChannels[p];
    }
    // Extra input ports never change: point them at silence once.
    at = ports_.inChannels.empty() ? 0 : ports_.inChannels[0];
    for (size_t i = at; i < inPtrs_.size(); ++i)
        inPtrs_[i] = zeros_.data();

    process_ = {};
    process_.audio_inputs        = inBufs_.empty() ? nullptr : inBufs_.data();
    process_.audio_outputs       = outBufs_.empty() ? nullptr : outBufs_.data();
    process_.audio_inputs_count  = static_cast<std::uint32_t>(inBufs_.size());
    process_.audio_outputs_count = static_cast<std::uint32_t>(outBufs_.size());
}

void ClapPluginInstance::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock)
{
    XLETH_CLAP_EXPECT_MAIN("prepareToPlay (activate is [main-thread])");
    if (!isMainThread() || wedged_)
    {
        bypassAudio_.store(true, std::memory_order_seq_cst);
        return;
    }
    if (!quiesceAudio())
        return;
    deactivatePlugin();

    sampleRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    maxBlock_   = std::max(1, maximumExpectedSamplesPerBlock);
    allocateBuffers();

    if (activatePlugin())
        resumeAudio();
}

void ClapPluginInstance::releaseResources()
{
    XLETH_CLAP_EXPECT_MAIN("releaseResources (deactivate is [main-thread])");
    if (!isMainThread() || wedged_)
    {
        bypassAudio_.store(true, std::memory_order_seq_cst);
        return;
    }
    if (quiesceAudio())
        deactivatePlugin();
}

void ClapPluginInstance::reset()
{
    // CLAP reset() is [audio-thread & active]; JUCE calls reset() from the
    // audio thread (seek) or from a worker holding a chain claim. Defer it to
    // the next processBlock, which runs as the audio thread.
    resetRequested_.store(true, std::memory_order_release);
}

void ClapPluginInstance::refreshTail() noexcept
{
    if (tailExt_ == nullptr || tailExt_->get == nullptr || !activeForAudio_.load(std::memory_order_acquire))
        return;
    tailSamples_.store(tailExt_->get(plugin_), std::memory_order_release);
}

double ClapPluginInstance::getTailLengthSeconds() const
{
    const auto tail = tailSamples_.load(std::memory_order_acquire);
    if (tail >= static_cast<std::uint32_t>(INT32_MAX))
        return std::numeric_limits<double>::infinity();   // tail.h: >= INT32_MAX = infinite
    const double sr = getSampleRate() > 0.0 ? getSampleRate() : sampleRate_;
    return sr > 0.0 ? tail / sr : 0.0;
}

bool ClapPluginInstance::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    // Mono and stereo main ports accept a mono or stereo bus (processBlock
    // folds / duplicates). Anything else is rejected.
    auto ok = [](const juce::AudioChannelSet& set, std::uint32_t portChannels)
    {
        if (portChannels == 0)
            return set.isDisabled();
        if (portChannels <= 2)
            return set == juce::AudioChannelSet::mono() || set == juce::AudioChannelSet::stereo();
        return false;
    };
    if (layouts.inputBuses.size() != getBusCount(true) || layouts.outputBuses.size() != getBusCount(false))
        return false;
    if (getBusCount(true) > 0 && !ok(layouts.getMainInputChannelSet(), ports_.mainIn()))
        return false;
    return ok(layouts.getMainOutputChannelSet(), ports_.mainOut());
}

// ═════════════════════════════════════════════════════════════════════════════
// State
// ═════════════════════════════════════════════════════════════════════════════

void ClapPluginInstance::getStateInformation(juce::MemoryBlock& destData)
{
    destData.reset();
    if (!isMainThread())
    {
        jassertfalse;
        noteThreadViolation("state.save", true);
        return;
    }
    if (stateExt_ == nullptr || stateExt_->save == nullptr || wedged_)
        return;   // params.h: hosts must not fall back to saving parameter values

    // Changes still waiting in the dirty bits would otherwise be missing from
    // the saved state (e.g. set with the transport stopped).
    flushPendingBlocking();

    bool ok = false;
    {
        juce::MemoryOutputStream out(destData, false);
        clap_ostream_t stream{ &out, &ostreamWrite };
        ok = stateExt_->save(plugin_, &stream);
    }
    if (!ok)
    {
        hostLog("[ClapHost] %s: state save failed", name_.toRawUTF8());
        destData.reset();
    }
}

void ClapPluginInstance::setStateInformation(const void* data, int sizeInBytes)
{
    if (!isMainThread())
    {
        jassertfalse;
        noteThreadViolation("state.load", true);
        return;
    }
    if (stateExt_ == nullptr || stateExt_->load == nullptr || data == nullptr || sizeInBytes <= 0 || wedged_)
        return;

    // The loaded state is authoritative: changes queued before it are stale.
    clearDirtyParams();

    juce::MemoryInputStream in(data, static_cast<size_t>(sizeInBytes), false);
    clap_istream_t stream{ &in, &istreamRead };
    if (!stateExt_->load(plugin_, &stream))
        hostLog("[ClapHost] %s: state load failed (%d bytes)", name_.toRawUTF8(), sizeInBytes);

    refreshParamValues();
}

// ═════════════════════════════════════════════════════════════════════════════
// Audio
// ═════════════════════════════════════════════════════════════════════════════

void ClapPluginInstance::passThrough(juce::AudioBuffer<float>& buffer) const noexcept
{
    // Processing is in place: the input is already in the buffer. Only a
    // mono → stereo plugin layout needs its second channel filled.
    if (ports_.mainIn() == 1 && ports_.mainOut() >= 2 && buffer.getNumChannels() >= 2
        && getTotalNumInputChannels() == 1)
        buffer.copyFrom(1, 0, buffer, 0, 0, buffer.getNumSamples());
}

bool ClapPluginInstance::mainInputSilent(const juce::AudioBuffer<float>& buffer, int numSamples) const noexcept
{
    // Every bus channel the main input reads (a mono plugin folds L and R).
    const int channels = std::min(buffer.getNumChannels(), std::max(2, static_cast<int>(ports_.mainIn())));
    for (int c = 0; c < channels; ++c)
        if (buffer.getMagnitude(c, 0, numSamples) != 0.0f)
            return false;
    return true;
}

void ClapPluginInstance::bindBuffers(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept
{
    const int bufCh = buffer.getNumChannels();

    // Dry copy of the block: the plugin's main input (outputs alias the
    // buffer), and what CLAP_PROCESS_ERROR restores.
    const int dryCh = std::min(bufCh, dryChannels_);
    for (int c = 0; c < dryCh; ++c)
        std::memcpy(dry_.data() + static_cast<size_t>(c) * maxBlock_, buffer.getReadPointer(c, offset),
                    sizeof(float) * static_cast<size_t>(n));

    const int mainIn = static_cast<int>(ports_.mainIn());
    if (mainIn == 1 && dryCh >= 2)
    {
        // Mono plugin on a stereo bus: (L + R) / 2.
        const float* l = dry_.data();
        const float* r = dry_.data() + maxBlock_;
        for (int i = 0; i < n; ++i)
            fold_[static_cast<size_t>(i)] = 0.5f * (l[i] + r[i]);
        inPtrs_[0] = fold_.data();
    }
    else
    {
        for (int c = 0; c < mainIn; ++c)
        {
            if (dryCh == 0)
                inPtrs_[static_cast<size_t>(c)] = zeros_.data();
            else  // a stereo plugin on a mono bus reads channel 0 twice
                inPtrs_[static_cast<size_t>(c)] = dry_.data() + static_cast<size_t>(std::min(c, dryCh - 1)) * maxBlock_;
        }
    }

    // Main outputs write straight into the buffer; anything else is discarded.
    const int mainOut = static_cast<int>(ports_.mainOut());
    for (int c = 0; c < static_cast<int>(outPtrs_.size()); ++c)
    {
        if (c < mainOut && c < bufCh)
            outPtrs_[static_cast<size_t>(c)] = buffer.getWritePointer(c, offset);
        else
            outPtrs_[static_cast<size_t>(c)] = discard_.data() + static_cast<size_t>(c) * maxBlock_;
    }
}

void ClapPluginInstance::finishOutputs(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept
{
    // Mono plugin output on a stereo (or wider) bus: same signal everywhere.
    if (ports_.mainOut() == 1)
        for (int c = 1; c < buffer.getNumChannels(); ++c)
            buffer.copyFrom(c, offset, buffer, 0, offset, n);
}

void ClapPluginInstance::restoreDry(juce::AudioBuffer<float>& buffer, int offset, int n) noexcept
{
    const int dryCh = std::min(buffer.getNumChannels(), dryChannels_);
    for (int c = 0; c < dryCh; ++c)
        std::memcpy(buffer.getWritePointer(c, offset), dry_.data() + static_cast<size_t>(c) * maxBlock_,
                    sizeof(float) * static_cast<size_t>(n));
}

bool ClapPluginInstance::fillTransport() noexcept
{
    auto* playHead = getPlayHead();
    if (playHead == nullptr)
        return false;
    const auto pos = playHead->getPosition();
    if (!pos.hasValue())
        return false;

    transport_ = {};
    transport_.header.size     = sizeof(clap_event_transport_t);
    transport_.header.time     = 0;
    transport_.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    transport_.header.type     = CLAP_EVENT_TRANSPORT;
    std::uint32_t flags = 0;
    if (const auto bpm = pos->getBpm())
    {
        flags |= CLAP_TRANSPORT_HAS_TEMPO;
        transport_.tempo = *bpm;
    }
    if (const auto ppq = pos->getPpqPosition())
    {
        flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
        transport_.song_pos_beats = static_cast<clap_beattime>(std::llround(*ppq * (double)CLAP_BEATTIME_FACTOR));
        if (const auto bar = pos->getPpqPositionOfLastBarStart())
            transport_.bar_start = static_cast<clap_beattime>(std::llround(*bar * (double)CLAP_BEATTIME_FACTOR));
        if (const auto barCount = pos->getBarCount())
            transport_.bar_number = static_cast<std::int32_t>(*barCount);
    }
    if (const auto seconds = pos->getTimeInSeconds())
    {
        flags |= CLAP_TRANSPORT_HAS_SECONDS_TIMELINE;
        transport_.song_pos_seconds = static_cast<clap_sectime>(std::llround(*seconds * (double)CLAP_SECTIME_FACTOR));
    }
    if (const auto sig = pos->getTimeSignature())
    {
        flags |= CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
        transport_.tsig_num   = static_cast<std::uint16_t>(sig->numerator);
        transport_.tsig_denom = static_cast<std::uint16_t>(sig->denominator);
    }
    if (pos->getIsPlaying())   flags |= CLAP_TRANSPORT_IS_PLAYING;
    if (pos->getIsRecording()) flags |= CLAP_TRANSPORT_IS_RECORDING;
    if (pos->getIsLooping())
    {
        flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
        if (const auto loop = pos->getLoopPoints())
        {
            transport_.loop_start_beats = static_cast<clap_beattime>(std::llround(loop->ppqStart * (double)CLAP_BEATTIME_FACTOR));
            transport_.loop_end_beats   = static_cast<clap_beattime>(std::llround(loop->ppqEnd * (double)CLAP_BEATTIME_FACTOR));
        }
    }
    transport_.flags = flags;
    return true;
}

void ClapPluginInstance::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numSamples = buffer.getNumSamples();
    processCalls_.fetch_add(1, std::memory_order_relaxed);
    lastAudioMs_.store(nowMs(), std::memory_order_release);

    // Take the audio role; the main thread holds it while it stops processing
    // or flushes - then this block is bypass.
    int expected = kRoleFree;
    if (!audioRole_.compare_exchange_strong(expected, kRoleAudio, std::memory_order_acquire))
    {
        passThrough(buffer);
        return;
    }
    ScopedAudioThread asAudio;
    struct RoleRelease
    {
        std::atomic<int>& role;
        ~RoleRelease() { role.store(kRoleFree, std::memory_order_release); }
    } roleRelease{ audioRole_ };

    // Restart / teardown / not activated: acknowledge a stop request on this
    // thread, then bypass.
    if (bypassAudio_.load(std::memory_order_seq_cst) || !activeForAudio_.load(std::memory_order_acquire))
    {
        if (processingStarted_.load(std::memory_order_relaxed))
        {
            plugin_->stop_processing(plugin_);
            processingStarted_.store(false, std::memory_order_release);
            stopsOnAudio_.fetch_add(1, std::memory_order_relaxed);
        }
        passThrough(buffer);
        return;
    }
    if (numSamples <= 0)
        return;

    if (resetRequested_.exchange(false, std::memory_order_acq_rel))
        plugin_->reset(plugin_);
    if (host_->takeTailChanged())
        refreshTail();

    const bool inputSilent   = mainInputSilent(buffer, numSamples);
    const bool pendingEvents = anyParamDirty();

    if (sleeping_)
    {
        if (!pendingEvents && inputSilent)
        {
            // Asleep (SLEEP / TAIL / CONTINUE_IF_NOT_QUIET said so) until an
            // event or input arrives. The silent input is the output.
            passThrough(buffer);
            steadyTime_ += numSamples;
            return;
        }
        sleeping_ = false;
        silentRunSamples_ = 0;
    }

    if (!processingStarted_.load(std::memory_order_relaxed))
    {
        if (!plugin_->start_processing(plugin_))
        {
            passThrough(buffer);   // dirty bits untouched: retried next block
            return;
        }
        processingStarted_.store(true, std::memory_order_release);
    }

    inEvents_.clear();
    collectHostParamEvents();

    clap_process_status status = CLAP_PROCESS_CONTINUE;
    const bool haveTransport = fillTransport();
    for (int offset = 0; offset < numSamples;)
    {
        const int n = std::min(maxBlock_, numSamples - offset);
        bindBuffers(buffer, offset, n);
        outEvents_.clear();
        process_.steady_time  = steadyTime_;
        process_.frames_count = static_cast<std::uint32_t>(n);
        process_.transport    = haveTransport ? &transport_ : nullptr;
        process_.in_events    = inEvents_.clapList();
        process_.out_events   = outEvents_.clapList();

        status = plugin_->process(plugin_, &process_);

        if (status == CLAP_PROCESS_ERROR)
            restoreDry(buffer, offset, n);   // "the output buffer must be discarded"
        else
            finishOutputs(buffer, offset, n);
        handleOutputEvents();
        inEvents_.clear();                   // events go with the first chunk only
        steadyTime_ += n;
        offset += n;
    }

    // Sleep decisions (process.h). Sleeping = stop_processing now, and no
    // process() calls until input or an event shows up.
    silentRunSamples_ = inputSilent ? silentRunSamples_ + numSamples : 0;
    bool goToSleep = false;
    switch (status)
    {
        case CLAP_PROCESS_SLEEP:
            goToSleep = inputSilent;
            break;
        case CLAP_PROCESS_CONTINUE_IF_NOT_QUIET:
        {
            bool quiet = inputSilent;
            for (int c = 0; quiet && c < buffer.getNumChannels(); ++c)
                quiet = buffer.getMagnitude(c, 0, numSamples) < kQuietLevel;
            goToSleep = quiet;
            break;
        }
        case CLAP_PROCESS_TAIL:
        {
            const auto tail = tailSamples_.load(std::memory_order_acquire);
            goToSleep = inputSilent && tail < static_cast<std::uint32_t>(INT32_MAX)
                     && silentRunSamples_ >= static_cast<std::int64_t>(tail);
            break;
        }
        default:
            break;
    }
    if (goToSleep)
    {
        plugin_->stop_processing(plugin_);
        processingStarted_.store(false, std::memory_order_release);
        sleeping_ = true;
        sleeps_.fetch_add(1, std::memory_order_relaxed);
    }
}

} // namespace xleth::clap
