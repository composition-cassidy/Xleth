#pragma once
// The preview memory preview_openMemory() creates, and how to read it (ENGINE_API.md).
// Standard C++ only, so a UI can use this file as it is.
//
//   [Header, kHeaderBytes reserved] [pictures, wherever their slots say]
//
// Two slots, one picture each. Picture number N is in slot N % 2. The engine makes a
// slot's sequence odd, writes the picture and its details, and makes it even again. So
// a copy is whole if the sequence was even before it and is the same after it.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace xleth::preview {

constexpr std::uint32_t kMagic = 0x564C5058;     // "XPLV"
constexpr std::uint32_t kVersion = 1;            // goes up when an old reader would misread
constexpr std::uint32_t kHeaderBytes = 4096;
constexpr std::uint32_t kFormatBgra8 = 1;        // 4 bytes a pixel: blue, green, red, alpha
constexpr int kSlots = 2;

struct Slot                       // 64 bytes
{
    std::atomic<std::uint32_t> sequence;
    std::uint32_t width, height;
    std::uint32_t stride;         // bytes from one row to the next
    std::uint32_t format;
    std::uint32_t reserved0;
    std::uint64_t offset;         // of the first pixel, from the start of the memory
    std::uint64_t frame;          // this picture's number
    std::int64_t  publishedNs;    // when it was finished, on the clock of the events' timeNs
    double        seconds;        // the project time it shows, or -1 for none (a black picture)
    std::uint64_t reserved1;
};

struct Header                     // 160 bytes
{
    std::uint32_t magic, version;
    std::uint32_t headerBytes, slotCount;   // not "slots": Qt defines that word away
    std::atomic<std::uint64_t> newest;   // number of the newest picture, 0 before the first.
                                         // Always rises, sometimes by more than one.
    std::uint64_t reserved;
    Slot slot[kSlots];
};
static_assert(sizeof(Slot) == 64 && sizeof(Header) == 160, "readers in other languages use these offsets");
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

struct Picture
{
    std::uint32_t width = 0, height = 0, stride = 0, format = 0;
    std::uint64_t frame = 0;
    std::int64_t  publishedNs = 0;
    double        seconds = -1;
};

enum class Read { New, Nothing, Torn, NotPreviewMemory };

// Copies the newest picture to `to` if its number is not `shown`. Anything but New
// leaves `picture` alone, and the UI should keep what it has: `to` may hold half a
// picture after Torn, which is only returned when the engine overtook several tries.
inline Read read(const void* memory, std::size_t bytes, std::uint64_t shown,
                 void* to, std::size_t toBytes, Picture& picture)
{
    const auto* header = static_cast<const Header*>(memory);
    if (bytes < kHeaderBytes || header->magic != kMagic || header->version != kVersion)
        return Read::NotPreviewMemory;
    for (int attempt = 0; attempt < 4; ++attempt)
    {
        const std::uint64_t newest = header->newest.load(std::memory_order_acquire);
        if (newest == 0 || newest == shown) return Read::Nothing;
        const Slot& slot = header->slot[newest % kSlots];
        const std::uint32_t before = slot.sequence.load(std::memory_order_acquire);
        if (before & 1) continue;
        Picture p;
        p.width = slot.width;  p.height = slot.height;
        p.stride = slot.stride; p.format = slot.format;
        p.frame = slot.frame;  p.publishedNs = slot.publishedNs; p.seconds = slot.seconds;
        const std::uint64_t offset = slot.offset;
        const std::uint64_t size = std::uint64_t{p.stride} * p.height;
        // Before the pixels are touched: the numbers may be half old and half new.
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.sequence.load(std::memory_order_relaxed) != before) continue;
        if (offset > bytes || size > bytes - offset || size > toBytes) return Read::NotPreviewMemory;
        std::memcpy(to, static_cast<const char*>(memory) + offset, static_cast<std::size_t>(size));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (slot.sequence.load(std::memory_order_relaxed) != before) continue;
        picture = p;
        return Read::New;
    }
    return Read::Torn;
}

} // namespace xleth::preview
