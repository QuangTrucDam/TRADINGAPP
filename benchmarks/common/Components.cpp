#include "Components.hpp"
#include "Metrics.hpp"
#include "Tape.hpp"
#include "Config.hpp"
#include <QCoreApplication>
#include <map>
#include <set>

namespace bench {
static QJsonObject allocations(unsigned nodeCount) {
    QJsonObject j;
    auto nodes = [nodeCount](auto &index, auto insert) {
        const auto before = alloc;
        for (unsigned k = 0; k < nodeCount; ++k) insert(index, k);
        check(index.size() == nodeCount, "identity sample");
        return double(alloc.bytes - before.bytes) / index.size();
    };
    std::set<std::uint64_t> keys;
    std::map<std::uint64_t, std::uint64_t> entries;
    j["set_bytes"] = nodes(keys, [](auto &m, unsigned k) { m.emplace(k); });
    j["map_bytes"] = nodes(entries, [](auto &m, unsigned k) { m.emplace(k, k); });
    return j;
}

static QJsonObject execute(std::string_view name, unsigned seed, bool quick) {
    const unsigned size = quick ? 100 : 10000;
    if (name == "processing") return processing(seed, size * 2);
    if (name == "classification") return classification(seed, size);
    if (name == "microstructure") return microstructure(size);
    if (name == "orders") return orders(quick ? 100 : 20000);
    if (name == "accounting") return accounting(size);
    if (name == "lookup") return lookup(quick);
    if (name == "archive") return archive(quick ? 10 : 1000);
    if (name == "historical") return historical(size * 5);
    if (name == "allocations") return allocations(quick ? 1024 : 65536);
    check(name == "layout", "unknown component");
    QJsonObject layout;
#define OBJECT(T) layout[#T]=QJsonObject{{"size",int(sizeof(T))},{"alignment",int(alignof(T))}}
    OBJECT(Envelope); OBJECT(Input); OBJECT(Snapshot); OBJECT(PaperOrder); OBJECT(Order);
    OBJECT(PortfolioAccounting); OBJECT(ExecutionReport); OBJECT(Bar); OBJECT(ProcessorState);
#undef OBJECT
    return layout;
}
}

int main(int argc, char **argv) try {
    QCoreApplication app(argc, argv);
    bench::check(argc == 4, "usage: component_bench name seed quick|full");
    const auto seed = bench::number(argv[2]);
    bench::writeResult(bench::execute(argv[1], seed, bench::quickMode(argv[3])), seed);
} catch (const std::exception &error) {
    std::cerr << "benchmark failed: " << error.what() << '\n';
    return 1;
}
