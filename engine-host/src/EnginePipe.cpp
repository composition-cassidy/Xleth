#include "EnginePipe.h"

#include <sddl.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
constexpr unsigned long long kNoDeadline = ~0ull;

unsigned long long deadlineFor(unsigned timeoutMs)
{
    return timeoutMs == INFINITE ? kNoDeadline : ::GetTickCount64() + timeoutMs;
}

// "D:P(A;;GA;;;<sid>)": this user and nobody else, nothing inherited.
std::wstring currentUserOnlySddl()
{
    HANDLE token = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    std::wstring sddl;
    LPWSTR sid = nullptr;
    if (size > 0 && ::GetTokenInformation(token, TokenUser, buffer.data(), size, &size)
        && ::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid))
    {
        sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
        ::LocalFree(sid);
    }
    ::CloseHandle(token);
    return sddl;
}
} // namespace

EnginePipe::~EnginePipe()
{
    if (pipe_ != nullptr)
    {
        ::CancelIoEx(pipe_, nullptr);
        DWORD ignored = 0;
        for (auto& w : writes_)
            ::GetOverlappedResult(pipe_, &w.ov, &ignored, TRUE);
        ::CloseHandle(pipe_);
    }
    if (readEvent_ != nullptr) ::CloseHandle(readEvent_);
}

bool EnginePipe::create(const std::wstring& name, std::string& error)
{
    const std::wstring sddl = currentUserOnlySddl();
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (sddl.empty() || !::ConvertStringSecurityDescriptorToSecurityDescriptorW(
                            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
    {
        error = "could not restrict the pipe to this user (error " + std::to_string(::GetLastError()) + ")";
        return false;
    }
    SECURITY_ATTRIBUTES attributes{ sizeof(attributes), descriptor, FALSE };

    // FIRST_PIPE_INSTANCE: fail if any process already serves this name, instead
    // of becoming a second instance of somebody else's pipe.
    HANDLE pipe = ::CreateNamedPipeW(name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 65536, 65536, 0, &attributes);
    const DWORD code = ::GetLastError();
    ::LocalFree(descriptor);
    if (pipe == INVALID_HANDLE_VALUE)
    {
        error = "could not create the pipe, its name may already be in use (error " + std::to_string(code) + ")";
        return false;
    }
    pipe_ = pipe;
    readEvent_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return readEvent_ != nullptr;
}

bool EnginePipe::accept(unsigned timeoutMs)
{
    OVERLAPPED ov{};
    ov.hEvent = readEvent_;
    if (::ConnectNamedPipe(pipe_, &ov)) return true;
    switch (::GetLastError())
    {
        case ERROR_PIPE_CONNECTED: return true;
        case ERROR_NO_DATA:        return true;   // came and went: read() will say so
        case ERROR_IO_PENDING:     break;
        default:                   return false;
    }
    DWORD ignored = 0;
    if (::WaitForSingleObject(readEvent_, timeoutMs) != WAIT_OBJECT_0)
        ::CancelIoEx(pipe_, &ov);
    // Also waits for a cancelled request to let go of `ov`.
    return ::GetOverlappedResult(pipe_, &ov, &ignored, TRUE) != 0;
}

void EnginePipe::disconnect()
{
    ::DisconnectNamedPipe(pipe_);
}

bool EnginePipe::readExact(void* into, std::size_t size, unsigned long long deadlineMs)
{
    auto* at = static_cast<char*>(into);
    while (size > 0)
    {
        OVERLAPPED ov{};
        ov.hEvent = readEvent_;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(size, 1u << 24));
        if (!::ReadFile(pipe_, at, want, nullptr, &ov) && ::GetLastError() != ERROR_IO_PENDING)
            return false;
        if (deadlineMs != kNoDeadline)
        {
            const auto now = ::GetTickCount64();
            const DWORD left = now >= deadlineMs ? 0 : static_cast<DWORD>(deadlineMs - now);
            if (::WaitForSingleObject(readEvent_, left) != WAIT_OBJECT_0)
                ::CancelIoEx(pipe_, &ov);
        }
        DWORD got = 0;
        if (!::GetOverlappedResult(pipe_, &ov, &got, TRUE) || got == 0)
            return false;
        at += got;
        size -= got;
    }
    return true;
}

bool EnginePipe::read(Message& out, unsigned timeoutMs)
{
    const auto deadline = deadlineFor(timeoutMs);
    std::uint32_t sizes[2] = {};
    if (!readExact(sizes, sizeof(sizes), deadline)) return false;
    if (std::uint64_t{sizes[0]} + sizes[1] > kMaxMessageBytes)
    {
        std::fprintf(stderr, "[EngineHost] refused a message of %u + %u bytes\n", sizes[0], sizes[1]);
        return false;
    }
    out.json.resize(sizes[0]);
    out.binary.resize(sizes[1]);
    return readExact(out.json.data(), out.json.size(), deadline)
        && readExact(out.binary.data(), out.binary.size(), deadline);
}

void EnginePipe::send(const std::string& json, const std::string& binary)
{
    std::lock_guard<std::mutex> lock(sendMutex_);
    while (!writes_.empty() && HasOverlappedIoCompleted(&writes_.front().ov))
        writes_.pop_front();

    const std::uint32_t sizes[2] = { static_cast<std::uint32_t>(json.size()),
                                     static_cast<std::uint32_t>(binary.size()) };
    auto& write = writes_.emplace_back();
    write.bytes.reserve(sizeof(sizes) + json.size() + binary.size());
    write.bytes.append(reinterpret_cast<const char*>(sizes), sizeof(sizes));
    write.bytes.append(json);
    write.bytes.append(binary);
    if (!::WriteFile(pipe_, write.bytes.data(), static_cast<DWORD>(write.bytes.size()), nullptr, &write.ov)
        && ::GetLastError() != ERROR_IO_PENDING)
    {
        // Its caller now waits for the UI's time limit, so say why.
        std::fprintf(stderr, "[EngineHost] could not send a message (error %lu)\n", ::GetLastError());
        writes_.pop_back();
    }
}
