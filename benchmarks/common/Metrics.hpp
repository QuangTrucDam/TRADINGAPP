#pragma once
#include <QJsonObject>
#include <QJsonDocument>
#include <iostream>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <stdexcept>
#include <vector>

namespace bench {
using Clock = std::chrono::steady_clock;
using Tick = std::int64_t;
inline Tick now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
inline Tick threadCpu() {
#ifdef CLOCK_THREAD_CPUTIME_ID
    timespec t{};
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return t.tv_sec * 1000000000LL + t.tv_nsec;
#endif
    return -1;
}
inline void check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}
// Exact small values, 64 equal subintervals per doubling thereafter.
// Only one thread writes each histogram. Query after its owner exits.
struct Histogram {
    std::array<unsigned, 64 * 64> bins{};
    unsigned count{};
    Tick low = INT64_MAX, high{};
    double mean{}, m2{};
    void add(Tick x) {
        if (x < 0) std::terminate();
        const int shift = std::max(0, int(std::bit_width(std::uint64_t(x))) - 7);
        ++bins[64 * shift + (x >> shift)];
        low = std::min(low, x);
        high = std::max(high, x);
        const double delta = x - mean;
        mean += delta / ++count;
        m2 += delta * (x - mean);
    }
    Tick percentile(double p) const {
        auto rank = static_cast<unsigned>(std::ceil(count * p));
        for (int i = 0; i < int(bins.size()); ++i) {
            if (rank <= bins[i]) {
                const int shift = std::max(0, i / 64 - 1);
                return std::max(low, Tick(i - shift * 64) << shift);
            }
            rank -= bins[i];
        }
        throw std::logic_error("empty distribution");
    }
    QJsonObject json() const {
        if (!count) return {};
        QJsonObject j{{"n", int(count)}, {"min", double(low)}, {"mean", mean}, {"max", double(high)},
                      {"sd", std::sqrt(m2 / count)}, {"p50", double(percentile(.50))},
                      {"p90", double(percentile(.90))}, {"p95", double(percentile(.95))},
                      {"p99", double(percentile(.99))}};
        if (count >= 1000) j["p999"] = double(percentile(.999));
        return j;
    }
};
struct Allocations { std::uint64_t calls{}, bytes{}; };
inline thread_local Allocations alloc;
inline std::uint64_t checksum{};
template<class F> QJsonObject measure(unsigned n, F f) {
    Histogram h;
    const auto cpu = threadCpu();
    const auto initial = alloc;
    const auto start = now();
    for (unsigned i = 0; i < n; ++i) {
        const auto begin = now();
        checksum += f(i);
        h.add(now() - begin);
    }
    const auto elapsed = now() - start;
    const auto after = alloc;
    const auto cost = threadCpu() - cpu;
    auto j = h.json();
    j["per_second"] = n * 1e9 / elapsed;
    j["calls"] = double(after.calls - initial.calls) / n;
    j["bytes"] = double(after.bytes - initial.bytes) / n;
    j["cpu_ns"] = double(cost);
    j["new_calls"] = double(after.calls - initial.calls);
    j["new_bytes"] = double(after.bytes - initial.bytes);
    return j;
}
inline void writeResult(QJsonObject result, unsigned seed) {
    result["seed"] = double(seed);
    result["qt"] = qVersion();
    result["checksum"] = double(checksum);
    std::cout << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << '\n';
}
}
