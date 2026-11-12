#include "audio/clap/ClapEventLists.h"

#include <cstring>

namespace xleth::clap {

// ── Input ───────────────────────────────────────────────────────────────────

ClapInputEventList::ClapInputEventList()
{
    list_.ctx  = this;
    list_.size = &ClapInputEventList::cbSize;
    list_.get  = &ClapInputEventList::cbGet;
}

void ClapInputEventList::reserve(std::uint32_t capacity)
{
    slots_.assign(capacity, ClapEventSlot{});
    count_ = 0;
}

bool ClapInputEventList::pushParamValue(clap_id paramId, double value, std::uint32_t time) noexcept
{
    if (count_ >= slots_.size())
        return false;
    auto& e = slots_[count_].value;
    e.header.size     = sizeof(clap_event_param_value_t);
    e.header.time     = time;
    e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.header.type     = CLAP_EVENT_PARAM_VALUE;
    e.header.flags    = 0;
    e.param_id   = paramId;
    e.cookie     = nullptr;   // allowed by params.h; never stale after a rescan
    e.note_id    = -1;
    e.port_index = -1;
    e.channel    = -1;
    e.key        = -1;
    e.value      = value;
    ++count_;
    return true;
}

bool ClapInputEventList::pushGesture(std::uint16_t type, clap_id paramId, std::uint32_t time) noexcept
{
    if (count_ >= slots_.size())
        return false;
    auto& e = slots_[count_].gesture;
    e.header.size     = sizeof(clap_event_param_gesture_t);
    e.header.time     = time;
    e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
    e.header.type     = type;
    e.header.flags    = 0;
    e.param_id = paramId;
    ++count_;
    return true;
}

std::uint32_t CLAP_ABI ClapInputEventList::cbSize(const clap_input_events_t* list)
{
    return static_cast<const ClapInputEventList*>(list->ctx)->count_;
}

const clap_event_header_t* CLAP_ABI ClapInputEventList::cbGet(const clap_input_events_t* list,
                                                              std::uint32_t index)
{
    auto* self = static_cast<const ClapInputEventList*>(list->ctx);
    if (index >= self->count_)
        return nullptr;
    return &self->slots_[index].header;
}

// ── Output ──────────────────────────────────────────────────────────────────

ClapOutputEventList::ClapOutputEventList()
{
    list_.ctx      = this;
    list_.try_push = &ClapOutputEventList::cbTryPush;
}

void ClapOutputEventList::reserve(std::uint32_t capacity)
{
    slots_.assign(capacity, ClapEventSlot{});
    count_ = 0;
}

bool CLAP_ABI ClapOutputEventList::cbTryPush(const clap_output_events_t* list,
                                             const clap_event_header_t* event)
{
    auto* self = static_cast<ClapOutputEventList*>(list->ctx);
    if (event == nullptr)
        return false;

    std::uint32_t needed = 0;
    if (event->space_id == CLAP_CORE_EVENT_SPACE_ID)
    {
        if (event->type == CLAP_EVENT_PARAM_VALUE)
            needed = sizeof(clap_event_param_value_t);
        else if (event->type == CLAP_EVENT_PARAM_GESTURE_BEGIN || event->type == CLAP_EVENT_PARAM_GESTURE_END)
            needed = sizeof(clap_event_param_gesture_t);
    }
    if (needed == 0)
        return true;   // accepted, not used by an effect host (note end, MIDI out, ...)
    if (event->size < needed || event->size > sizeof(ClapEventSlot))
        return true;   // malformed size: never read past what the plugin wrote

    if (self->count_ >= self->slots_.size())
    {
        ++self->dropped_;
        return false;
    }
    std::memcpy(&self->slots_[self->count_], event, event->size);
    ++self->count_;
    return true;
}

} // namespace xleth::clap
