#include "Metrics.hpp"
#include <cstdlib>
#include <new>

// Ordinary C++ new only. This deliberately does not intercept malloc or Qt's
// private allocator. Keep the unmodified control free of replacement operators.
void *operator new(std::size_t n) {
    if (void *p = std::malloc(n ? n : 1)) {
        ++bench::alloc.calls;
        bench::alloc.bytes += n;
        return p;
    }
    throw std::bad_alloc();
}
void *operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }
void *operator new(std::size_t n, const std::nothrow_t &) noexcept {
    try { return ::operator new(n); } catch (...) { return nullptr; }
}
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept {
    try { return ::operator new[](n); } catch (...) { return nullptr; }
}
void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { std::free(p); }
