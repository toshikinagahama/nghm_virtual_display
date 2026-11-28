// Shared helpers for the Windows host: logging, clock, COM pointer.
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>  // must come before windows.h
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

// Writes to stderr and to qvd-host.log next to the exe (the log is what we look at when debugging remotely).
void qlog(const char* fmt, ...);

inline uint64_t nowUs() {
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f; }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return uint64_t(c.QuadPart / freq.QuadPart * 1000000 + (c.QuadPart % freq.QuadPart) * 1000000 / freq.QuadPart);
}

std::string narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
std::string hr(HRESULT h);  // "0x8007000e (message)"

/// Minimal COM smart pointer (avoids depending on WRL so MinGW and MSVC both build).
template <class T>
class Com {
public:
    Com() = default;
    Com(T* p) : p_(p) {}  // takes ownership
    Com(const Com& o) : p_(o.p_) { if (p_) p_->AddRef(); }
    Com(Com&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ~Com() { reset(); }
    Com& operator=(const Com& o) { if (this != &o) { reset(); p_ = o.p_; if (p_) p_->AddRef(); } return *this; }
    Com& operator=(Com&& o) noexcept { if (this != &o) { reset(); p_ = o.p_; o.p_ = nullptr; } return *this; }
    void reset() { if (p_) { p_->Release(); p_ = nullptr; } }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    T** put() { reset(); return &p_; }
    explicit operator bool() const { return p_ != nullptr; }
    template <class U>
    Com<U> as() const {
        Com<U> out;
        if (p_) p_->QueryInterface(__uuidof(U), reinterpret_cast<void**>(out.put()));
        return out;
    }

private:
    T* p_ = nullptr;
};

#define QCHECK(expr)                                                       \
    do {                                                                   \
        HRESULT _h = (expr);                                               \
        if (FAILED(_h)) { qlog("%s failed: %s", #expr, hr(_h).c_str()); return false; } \
    } while (0)
