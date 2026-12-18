#pragma once
#include "LivePipeline.hpp"

namespace bench {
struct DepthTape {
    std::vector<trading_app_cli::live::Envelope> events;
    unsigned generation, lastId, mutations;
    std::int64_t endMs;
};

inline DepthTape depthTape(bool burst, int ticks) {
    using namespace trading_app_cli;
    using namespace trading_app_cli::live;
    using K = Envelope::Kind;
    std::vector<Envelope> tape;
    std::int64_t ms = 1797508800000LL;
    auto push = [&](K kind, std::string text = {}) -> Envelope & {
        Envelope e;
        e.sequence = tape.size() + 1;
        e.epoch = 1;
        e.receipt_ns = (ms - 1797508800000LL) * 1000000;
        e.receipt_utc = EventTime(std::chrono::milliseconds(ms));
        e.kind = kind;
        e.text = std::move(text);
        return tape.emplace_back(std::move(e));
    };
    push(K::Connected);
    push(K::Raw, R"({"id":2,"result":null})");
    push(K::Raw, R"({"id":1,"result":null})");
    unsigned generation = 1, id = 100, mutations = 0;
    auto levels = [](int n, bool bid, int offset, int seed) {
        std::string rows = "[";
        for (int j = 0; j < n; ++j) {
            if (j) rows += ',';
            int d = 1 + (j + offset) % 1000;
            rows += "[\"" + std::to_string(100000 + (bid ? -d : d)) + "\",\"0." +
                  std::to_string(10000000 + (j * 97 + seed) % 100000) + "\"]";
        }
        return rows + "]";
    };
    auto delta = [&](int size, int offset) {
        ++id;
        auto seq = std::to_string(id);
        auto rows = levels(size, true, offset, id);
        push(K::Raw, R"({"e":"depthUpdate","s":"BTCUSDT","E":)" + std::to_string(ms) +
             ",\"U\":" + seq + ",\"u\":" + seq + ",\"b\":" + rows + ",\"a\":[]}");
    };
    auto align = [&] {
        delta(1, 0);
        auto snap = std::to_string(id);
        for (int j = 0; j < (burst ? 20 : 1); ++j) { delta(10, j); mutations += 10; }
        auto &e = push(K::DepthReply, "{\"lastUpdateId\":" + snap + ",\"bids\":" + levels(1000, true, 0, 1) +
                     ",\"asks\":" + levels(1000, false, 0, 1) + "}");
        e.request = {1, generation, generation, 1000}; e.http = 200;
    };
    align();
    for (int k = 0; k < ticks; ++k) {
        ms += 100;
        if (burst && k && k % 200 == 0) {
            ++id;
            delta(1, 0);
            ++generation;
            ms += 1100;
            align();
        }
        auto seq = std::to_string(k + 1);
        push(K::Raw, R"({"s":"BTCUSDT","b":"99999","a":"100001","B":"1.0","A":"0.80","u":)" + seq + "}");
        push(K::Raw, R"({"e":"trade","s":"BTCUSDT","p":"100000","q":"0.001","m":true,"t":)" +
             seq + ",\"T\":" + std::to_string(ms) + "}");
        constexpr int sizes[] = {1, 10, 50, 100, 500};
        auto changes = sizes[k % 5];
        delta(changes, k % 2 ? 0 : (k * 71) % 1000);
        mutations += changes;
        push(K::Timer);
    }
    push(K::End);
    return {std::move(tape), generation, id, mutations, ms};
}
}
