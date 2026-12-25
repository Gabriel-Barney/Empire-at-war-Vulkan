// Owners for what the host file and environment helpers acquire, so a throw between acquire and release (a std::bad_alloc
// while the value is copied out) leaks nothing (docs/DECISIONS.md "Memory safety, leaks and ownership"). No <windows.h>
// here: a HANDLE is a void*.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <utility>

namespace alamo {

// A Win32 HANDLE closed with CloseHandle. Move-only. Null and INVALID_HANDLE_VALUE (CreateFileW's failure) are both empty,
// and an empty one gives null from get(). Not for a write whose CloseHandle result matters (atomic_file.cpp).
class unique_handle {
public:
    unique_handle() noexcept = default;
    explicit unique_handle(void* h) noexcept : h_(owned(h)) {}
    ~unique_handle() { reset(); }
    unique_handle(unique_handle&& o) noexcept : h_(o.release()) {}
    unique_handle& operator=(unique_handle&& o) noexcept {
        if (this != &o) reset(o.release());
        return *this;
    }
    unique_handle(const unique_handle&) = delete;
    unique_handle& operator=(const unique_handle&) = delete;

    void* get() const noexcept { return h_; }
    explicit operator bool() const noexcept { return h_ != nullptr; }
    void* release() noexcept { return std::exchange(h_, nullptr); }
    void reset(void* h = nullptr) noexcept {
        if (void* old = std::exchange(h_, owned(h))) close(old);
    }

private:
    static void* owned(void* h) noexcept { return reinterpret_cast<intptr_t>(h) == -1 ? nullptr : h; }
    static void close(void* h) noexcept;  // file_provider.cpp
    void* h_ = nullptr;
};

// A buffer the C runtime allocated for the caller (_dupenv_s, _wdupenv_s).
struct crt_free {
    void operator()(void* p) const noexcept { std::free(p); }
};
template <class T>
using unique_crt_buffer = std::unique_ptr<T, crt_free>;

}  // namespace alamo
