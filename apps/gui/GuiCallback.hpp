#pragma once
#include <cstdio>
#include <utility>

namespace trading_app_desktop {
// Last resort for unexpected GUI failures. Domain errors are handled at their call site.
inline void reportGuiFailure(const char *where) noexcept {
    std::fprintf(stderr, "Desktop callback failed in %s\n", where);
}

template<class... Args, class F>
auto guiSlot(F operation) {
    return [operation = std::move(operation)](Args... args) noexcept {
        try {
            operation(args...);
        } catch (...) {
            reportGuiFailure(__func__);
        }
    };
}

template<class T, class... Args>
auto guiSlot(T *owner, void (T::*method)(Args...)) {
    return guiSlot<Args...>([owner, method](Args... args) { (owner->*method)(args...); });
}

// QFuture can rethrow a stored exception even from waitForFinished().
template<class Watcher>
void finishWorker(Watcher &watcher) noexcept {
    try {
        watcher.waitForFinished();
    } catch (...) {
        reportGuiFailure("worker shutdown");
    }
}
}
