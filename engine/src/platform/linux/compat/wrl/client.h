#pragma once
// Microsoft::WRL::ComPtr for DXVK's native (Linux) D3D11 headers, which ship the
// COM interfaces but not WRL. Only what the engine uses, with WRL's semantics:
// operator& releases the held pointer first.
#include <unknwn.h>

#include <cstddef>
#include <utility>

namespace Microsoft::WRL {

template <typename T>
class ComPtr
{
public:
    using InterfaceType = T;

    ComPtr() noexcept = default;
    ComPtr(std::nullptr_t) noexcept {}
    ComPtr(T* p) noexcept : p_(p) { addRef(); }
    ComPtr(const ComPtr& o) noexcept : p_(o.p_) { addRef(); }
    ComPtr(ComPtr&& o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    ~ComPtr() { Reset(); }

    ComPtr& operator=(std::nullptr_t) noexcept { Reset(); return *this; }
    ComPtr& operator=(T* p) noexcept { ComPtr(p).Swap(*this); return *this; }
    ComPtr& operator=(const ComPtr& o) noexcept { ComPtr(o).Swap(*this); return *this; }
    ComPtr& operator=(ComPtr&& o) noexcept { ComPtr(std::move(o)).Swap(*this); return *this; }

    T*  Get() const noexcept { return p_; }
    T*  operator->() const noexcept { return p_; }
    explicit operator bool() const noexcept { return p_ != nullptr; }

    T* const* GetAddressOf() const noexcept { return &p_; }
    T**       GetAddressOf() noexcept { return &p_; }
    T**       ReleaseAndGetAddressOf() noexcept { Reset(); return &p_; }
    T**       operator&() noexcept { return ReleaseAndGetAddressOf(); }

    unsigned long Reset() noexcept
    {
        T* old = std::exchange(p_, nullptr);
        return old != nullptr ? static_cast<unsigned long>(old->Release()) : 0ul;
    }
    void Attach(T* p) noexcept { Reset(); p_ = p; }
    T*   Detach() noexcept { return std::exchange(p_, nullptr); }
    void Swap(ComPtr& o) noexcept { std::swap(p_, o.p_); }

    template <typename U>
    HRESULT As(ComPtr<U>* out) const noexcept
    {
        return p_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out->ReleaseAndGetAddressOf()));
    }
    // WRL's `device.As(&other)`: operator& above already yields U**.
    template <typename U>
    HRESULT As(U** out) const noexcept
    {
        return p_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out));
    }

    friend bool operator==(const ComPtr& a, const ComPtr& b) noexcept { return a.p_ == b.p_; }
    friend bool operator==(const ComPtr& a, std::nullptr_t) noexcept { return a.p_ == nullptr; }

private:
    void addRef() noexcept { if (p_ != nullptr) p_->AddRef(); }
    T* p_ = nullptr;
};

} // namespace Microsoft::WRL
