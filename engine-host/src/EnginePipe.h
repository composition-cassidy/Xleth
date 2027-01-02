#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <list>
#include <mutex>
#include <string>

// One duplex named pipe that only the current Windows user can open, carrying
// framed messages:
//
//   u32 jsonBytes | u32 binaryBytes | json (UTF-8) | binary
//
// read() is for one reader thread. send() is for any thread, also while another one
// is reading or sending. JUCE's NamedPipe is not used here because it creates its
// pipes with the default permissions, which let every user on the PC read them.
class EnginePipe
{
public:
    struct Message
    {
        std::string json;
        std::string binary;
    };

    // A bigger message than this is a broken or hostile peer, not real data.
    static constexpr std::uint64_t kMaxMessageBytes = 1ull << 30;

    ~EnginePipe();

    // False when the name is already taken, by this process or any other.
    bool create(const std::wstring& name, std::string& error);

    // Waits for a client. False on timeout or failure.
    bool accept(unsigned timeoutMs);
    // Drops the current client so accept() can wait for another one.
    void disconnect();

    // Blocks for one whole message. False when the peer has gone, sent something
    // that is not a message, or `timeoutMs` passed.
    bool read(Message& out, unsigned timeoutMs);

    // Never waits for the peer: what does not fit in the pipe is sent as the peer
    // reads. A peer that has gone is noticed by read(), not here.
    void send(const std::string& json, const std::string& binary);

private:
    bool readExact(void* into, std::size_t size, unsigned long long deadlineMs);

    struct Write
    {
        OVERLAPPED ov{};
        std::string bytes;
    };
    HANDLE pipe_ = nullptr;
    HANDLE readEvent_ = nullptr;
    std::mutex sendMutex_;
    std::list<Write> writes_;   // still owned by Windows until they complete
};
