#include "Config.hpp"
#include "LivePipeline.hpp"
#include <QApplication>
#include <QJsonArray>
#include <random>
#ifdef __linux__
#include <sys/resource.h>
#endif

using namespace trading_app_cli::live;
using bench::now;
using bench::check;

QJsonObject rendering(const DepthBook &, const DepthStatus &, bool quick);
QJsonObject depthReplay(bool burst, bool quick);

namespace {
using Pair = std::pair<std::int64_t, std::int64_t>;
using Vector = std::vector<Pair>;
using Tree = DepthBook::Levels;
template<class Store>
auto locate(Store &s, int k) {
    if constexpr (std::is_same_v<Store, Vector>)
        return std::lower_bound(s.begin(), s.end(), k, [](auto x, int y) { return x.first < y; });
    else return s.lower_bound(k);
}
template<class Store>
void assign(Store &s, int k, int q) {
    auto it = locate(s, k);
    if (it != s.end() && it->first == k) {
        if (q) it->second = q;
        else s.erase(it);
    } else if (q) s.insert(it, Pair{k, q});
}
template<class Store>
Vector compare(int n, unsigned seed, QJsonArray &rows, bool quick) {
    constexpr bool flat = std::is_same_v<Store, Vector>;
    QJsonObject j{{"levels", n}, {"store", flat ? "vector" : "map"}};
    std::mt19937 rng(seed);
    Store s;
    auto build = [&](int) {
        Store candidate;
        if constexpr (flat) candidate.reserve(n + 8);
        for (int i = 1; i <= n; ++i) candidate.insert(candidate.end(), Pair{2 * i, i});
        s.swap(candidate);
        return s.size();
    };
    j["build"] = bench::measure(1, build);
    j["rebuild"] = bench::measure(quick ? 5 : 100, build);
    j["lookup"] = bench::measure(quick ? 5 : 10000, [&](int) { return locate(s, 2 * (1 + rng() % n))->second; });
    j["best"] = bench::measure(quick ? 5 : 10000, [&](int) { return s.begin()->second; });
    j["replace"] = bench::measure(quick ? 5 : 4000, [&](int i) {
        int key = 2 * (1 + rng() % n);
        auto it = locate(s, key);
        it->second = i + 1;
        return s.size();
    });
    const int iterations = quick ? 10 : 2000;
    for (auto key : { 1, n*2 - 1 }) {
        bench::Histogram add, remove;
        auto mem = bench::alloc;
        for (int k = 0; k < iterations; ++k) {
            auto start = now();
            assign(s, key, k + 1);
            auto inserted = now();
            assign(s, key, 0);
            auto erased = now();
            add.add(inserted - start); remove.add(erased - inserted);
        }
        auto end = bench::alloc;
        auto a = add.json();
        a["calls"] = double(end.calls - mem.calls) / iterations;
        a["bytes"] = double(end.bytes - mem.bytes) / iterations;
        j[key == 1 ? "near_insert" : "deep_insert"] = a;
        j[key == 1 ? "near_delete" : "deep_delete"] = remove.json();
    }
    for (int batch : { 1, 10, 50, 100, 500 }) {
        j["mixed_" + QString::number(batch)] = bench::measure(quick ? 5 : (batch < 100 ? 1200 : 200), [&](int) {
            for (int k = 0; k < batch; ++k) {
                int key = 1 + rng() % (2 * n);
                int q = rng() % 3 ? 1 + rng() % 500 : 0;
                assign(s, key, q);
            }
            return s.size();
        });
    }
    for (auto count : { 20, 100 }) {
        j["top_" + QString::number(count)] = bench::measure(quick ? 5 : 1000, [&](int i) {
            Vector rows;
            rows.reserve(count);
            for (auto &row : s) {
                rows.push_back(row);
                if (int(rows.size()) == count) break;
            }
            return rows[i % rows.size()].second;
        });
    }
    j["walk"] = bench::measure(quick ? 5 : 1000, [&](int i) {
        std::int64_t value = 0, remaining = n * 100 + i;
        for (auto [p, q] : s) {
            auto take = std::min(q, remaining);
            value += take * p;
            remaining -= take;
            if (!remaining) break;
        }
        return value;
    });
    rows.append(j);
    return {s.begin(), s.end()};
}
QJsonObject domain(int n, bool quick, bool render) {
    DepthBook b;
    DepthStatus s;
    s.phase = DepthPhase::Live;
    DepthEvent initial;
    initial.kind = DepthKind::Snapshot;
    for (int i = 1; i <= n; ++i) {
        initial.bids.push_back({{1000000000 - i * 100}, i * 100000L});
        initial.asks.push_back({{1000000000 + i * 100}, i * 100000L});
    }
    QJsonObject j{{"levels", n}, {"store", "production"}};
    if (render) {
        check(b.apply(initial) == DepthFault::None, "render fixture");
        // Recreate the final bid quantities after the 500-update batch series.
        // For 1000 levels the stride visits each index 0..998 exactly once.
        DepthEvent updates;
        for (int i = 0; i < 999; ++i)
            updates.bids.push_back({{1000000000 - 100 * (1 + (i * 31 % n))}, (i + 1) * 10000L});
        check(b.apply(updates) == DepthFault::None, "render updates");
        return rendering(b, s, quick);
    }
    j["rebuild"] = bench::measure(quick ? 5 : 40, [&](int) { check(b.apply(initial) == DepthFault::None, "load"); return b.levels(true).size(); });
    for (int batch : { 1, 10, 50, 100, 500 }) {
        DepthEvent e;
        e.bids.resize(batch);
        j["batch_" + QString::number(batch)] = bench::measure(quick ? 5 : 500, [&](int i) {
            for (int k = 0; k < batch; ++k)
                e.bids[k] = {{1000000000 - 100 * (1 + ((k + i) * 31 % n))}, (k + i + 1) * 10000L};
            check(b.apply(e) == DepthFault::None, "batch");
            return b.coverage(true).fingerprint;
        });
    }
    for (int count : { 20, 50, 100 }) {
        j["publish_" + QString::number(count)] = bench::measure(quick ? 5 : 1000, [&](int) {
            auto v = std::make_shared<const DepthView>(project(b, s, count, 0));
            return v->bids.back().cumulative;
        });
    }
    j["copy"] = bench::measure(quick ? 5 : 60, [&](int) { auto copy = b; return copy.levels(false).size(); });
    j["analysis"] = bench::measure(quick ? 5 : 500, [&](int) {
        auto r = band(b, s, 5, 0);
        auto x = estimate(b, s, true, 200000000, 0);
        return r->asks + x.notional;
    });
    return j;
}

QJsonObject execute(std::string_view name, unsigned seed, bool quick) {
    if (name == "render") return domain(1000, quick, true);
    if (name == "depth-replay" || name == "depth-burst")
        return depthReplay(name == "depth-burst", quick);
    check(name == "order-book" || name == "containers", "unknown depth workload");
    QJsonArray rows;
    for (int n : { 20, 100, 500, 1000, 5000, 7500 }) {
        if (quick && n != 100) continue;
        if (name == "order-book") {
            rows.append(domain(n, quick, false));
        } else {
            auto tree = compare<Tree>(n, seed, rows, quick);
            auto flat = compare<Vector>(n, seed, rows, quick);
            check(tree == flat, "different stores");
        }
    }
    return {{"books", rows}};
}
}

int main(int argc, char **argv) try {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    check(argc == 4, "usage: depth_bench name seed quick|full");
    const auto seed = bench::number(argv[2]);
    auto result = execute(argv[1], seed, bench::quickMode(argv[3]));
#ifdef __linux__
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) result["rss_kib"] = double(usage.ru_maxrss);
#endif
    bench::writeResult(result, seed);
}
catch (const std::exception &error) {
    std::cerr << "benchmark failed: " << error.what() << '\n';
    return 1;
}
