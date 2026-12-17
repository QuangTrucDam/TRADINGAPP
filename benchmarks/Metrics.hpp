#pragma once
#include <QJsonObject>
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

namespace r6 {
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
        QJsonObject j{{"n",int(count)},{"min",double(low)},{"mean",mean},{"max",double(high)},
                      {"sd",std::sqrt(m2 / count)},{"p50",double(percentile(.50))},
                      {"p90",double(percentile(.90))},{"p95",double(percentile(.95))},
                      {"p99",double(percentile(.99))}};
        if (count >= 1000) j["p999"] = double(percentile(.999));
        return j;
    }
};
struct Allocations { std::uint64_t calls{}, bytes{}; };
inline thread_local Allocations alloc;
struct Resources {
    Tick cpu{};
    Allocations allocations;
    void finish() { cpu = threadCpu(); allocations = alloc; }
    QJsonObject json() const {
        QJsonObject obj{{"cpu_ns",double(cpu)}};
#ifdef R6_PROFILE
        obj["new_calls"] = double(allocations.calls);
        obj["new_bytes"] = double(allocations.bytes);
#endif
        return obj;
    }
};
struct EndThread {
    Resources &out;
    ~EndThread() { out.finish(); }
};

#define R6_SERIES(X) \
 X(lateness) X(push) X(input_depth) X(recorder_depth) X(queue) X(dispatch) X(decode) X(apply) \
 X(fill_commit) X(step) X(json_build) X(encode) X(append) X(recorder_wait) X(writer) X(write) \
 X(flush) X(rotation) X(rotated_service) X(manifest) X(finalize) X(receipt_write) X(receipt_admit) \
 X(service) X(scheduled_completion) X(receipt_completion) X(update) X(summary) X(terminal_summary) X(sort) X(publish) \
 X(snapshot_read) X(snapshot_bytes) X(gui_age) X(telemetry_age) X(receipt_gui) X(timer_late) X(chart_update) X(render)
struct Metrics {
#define DECLARE(x) Histogram x;
    R6_SERIES(DECLARE)
#undef DECLARE
    QJsonObject json() const {
        QJsonObject j;
#define STORE(x) if (x.count) j[#x] = x.json();
        R6_SERIES(STORE)
#undef STORE
        return j;
    }
};
#undef R6_SERIES
// Sequence i crosses both queues exactly once on the main equity tape.
// The queue handoffs publish each field before it is read by the next owner.
struct Stamp { Tick due{}, sent{}, recording{}, done{}; };
struct Run {
    Metrics m;
    Resources producer, processor, disk, reporter;
    std::vector<Stamp> stamp;
    std::atomic<Tick> lastSent{}, completed{}, written{};
    std::atomic<unsigned> admittedSteps{}, consumedSteps{};
    unsigned warm{}, fills{}, decisions{}, holds{}, released{}, bars{};
    bool record{}, telemetry{}, publish{};
    Tick start{}, serviceStart{};
    unsigned current{}, late25{};
    Tick above{}, longest{};
    bool active(unsigned index) const { return index > warm; }
    void popped(unsigned index) {
        current = index;
        serviceStart = now();
        if (active(index)) m.queue.add(serviceStart - stamp[index].sent);
    }
    void done() {
        const auto t = now();
        completed.store(t, std::memory_order_relaxed);
        if (!active(current)) return;
        auto &x=stamp[current];
        x.done=t;
        if (t-x.due>25000000) ++late25;
        if (t-x.due>1000000) {
            if (!above) above=x.due;
            longest=std::max(longest,t-above);
        } else above=0;
        m.service.add(t - serviceStart);
        m.scheduled_completion.add(t - stamp[current].due);
        m.receipt_completion.add(t - stamp[current].sent);
    }
};
inline Run *run{};
struct Scope {
    Histogram &target;
    Tick t = now();
    ~Scope() { target.add(now() - t); }
};
}
