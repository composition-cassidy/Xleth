#pragma once

// ─── CLAP event lists (P6) ───────────────────────────────────────────────────
// Fixed-capacity input and output event lists. Storage is allocated once, on
// the main thread (constructor / reserve), and never again: every method used
// by process() / flush() is allocation-free, lock-free and log-free.
//
// Input list: the host writes CLAP_EVENT_PARAM_VALUE / GESTURE_BEGIN / END
// events (core space) before process()/flush(); the plugin reads them.
// Output list: the plugin pushes copies. Only core-space parameter value and
// gesture events are kept (the only output an effect host acts on in v1);
// every other event is accepted and discarded. try_push fails only when full.

#include <clap/clap.h>

#include <cstdint>
#include <vector>

namespace xleth::clap {

union ClapEventSlot
{
    clap_event_header_t        header;
    clap_event_param_value_t   value;
    clap_event_param_gesture_t gesture;
};

class ClapInputEventList
{
public:
    ClapInputEventList();
    ClapInputEventList(const ClapInputEventList&) = delete;
    ClapInputEventList& operator=(const ClapInputEventList&) = delete;

    // Main thread only, while no process()/flush() can run.
    void reserve(std::uint32_t capacity);

    void clear() noexcept { count_ = 0; }
    std::uint32_t size() const noexcept { return count_; }
    std::uint32_t capacity() const noexcept { return static_cast<std::uint32_t>(slots_.size()); }

    // Return false when full (nothing is written).
    bool pushParamValue(clap_id paramId, double value, std::uint32_t time) noexcept;
    bool pushGesture(std::uint16_t type, clap_id paramId, std::uint32_t time) noexcept;

    const clap_input_events_t* clapList() const noexcept { return &list_; }

private:
    static std::uint32_t CLAP_ABI cbSize(const clap_input_events_t* list);
    static const clap_event_header_t* CLAP_ABI cbGet(const clap_input_events_t* list, std::uint32_t index);

    std::vector<ClapEventSlot> slots_;
    std::uint32_t              count_ = 0;
    clap_input_events_t        list_{};
};

class ClapOutputEventList
{
public:
    ClapOutputEventList();
    ClapOutputEventList(const ClapOutputEventList&) = delete;
    ClapOutputEventList& operator=(const ClapOutputEventList&) = delete;

    // Main thread only, while no process()/flush() can run.
    void reserve(std::uint32_t capacity);

    void clear() noexcept { count_ = 0; }
    std::uint32_t size() const noexcept { return count_; }
    const ClapEventSlot& get(std::uint32_t index) const noexcept { return slots_[index]; }
    std::uint64_t droppedCount() const noexcept { return dropped_; }

    const clap_output_events_t* clapList() const noexcept { return &list_; }

private:
    static bool CLAP_ABI cbTryPush(const clap_output_events_t* list, const clap_event_header_t* event);

    std::vector<ClapEventSlot> slots_;
    std::uint32_t              count_   = 0;
    std::uint64_t              dropped_ = 0;
    clap_output_events_t       list_{};
};

} // namespace xleth::clap
