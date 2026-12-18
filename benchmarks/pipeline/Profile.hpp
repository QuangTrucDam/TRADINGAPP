#pragma once
#include "Metrics.hpp"

namespace bench {
struct Resources {
    Tick cpu{};
    Allocations allocations;
    void finish() { cpu = threadCpu(); allocations = alloc; }
    QJsonObject json() const {
        QJsonObject obj{{"cpu_ns", double(cpu)}};
#ifdef BENCH_PROFILE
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

#define BENCH_SERIES(X) \
 X(lateness) X(push) X(input_depth) X(recorder_depth) X(queue) X(dispatch) X(decode) X(apply) \
 X(fill_commit) X(step) X(encode) X(append) X(recorder_wait) X(writer) X(write) \
 X(flush) X(rotation) X(rotated_service) X(manifest) X(finalize) X(receipt_write) X(receipt_admit) \
 X(service) X(scheduled_completion) X(receipt_completion) X(update) X(summary) X(terminal_summary) X(sort) X(publish) \
 X(snapshot_read) X(snapshot_bytes) X(gui_age) X(telemetry_age) X(receipt_gui) X(timer_late) X(chart_update) X(render)
struct Metrics {
#define DECLARE(x) Histogram x;
    BENCH_SERIES(DECLARE)
#undef DECLARE
    QJsonObject json() const {
        QJsonObject j;
#define STORE(x) if (x.count) j[#x] = x.json();
        BENCH_SERIES(STORE)
#undef STORE
        return j;
    }
};
#undef BENCH_SERIES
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
        auto &x = stamp[current];
        x.done = t;
        if (t - x.due > 25000000) ++late25;
        if (t - x.due > 1000000) {
            if (!above) above = x.due;
            longest = std::max(longest, t - above);
        } else above = 0;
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
