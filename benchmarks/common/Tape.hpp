#pragma once
#include "LivePipeline.hpp"
#include "SessionArchive.hpp"
#include <QJsonDocument>

namespace bench {
using namespace trading_app_cli;
using namespace trading_app_cli::live;
using namespace std::chrono_literals;
using Kind = Envelope::Kind;
inline constexpr EventTime base = std::chrono::sys_days{std::chrono::year{2026} / 11 / 2} + 9h + 59min;
inline BarEvent bar(unsigned index, std::int64_t units) {
    const auto time = base + std::chrono::minutes(index);
    return {{1, "AAPL"}, time, time + 60s, {units}, {units}, {units}, {units}, 1, index + 1};
}
inline SessionConfiguration script() {
    SessionConfiguration c;
    c.realtime_confirmed = true;
    c.execution = {{1000}, 100};
    c.order_timeout = 5s;
    c.strategy = {StrategyKind::Scripted, "default", {{1, Side::Buy, 10}, {2, Side::Sell, 10}}};
    return c;
}
// Independent of wall pacing. The first four positions establish the account.
// Each complete 256-position block seals one bar, then supplies a later quote.
inline Envelope event(unsigned i, unsigned n, unsigned seed) {
    Envelope e;
    e.sequence = i;
    e.epoch = 1;
    const unsigned block = i <= 4 ? 0 : (i - 5) / 256;
    const unsigned slot = i <= 4 ? 0 : (i - 5) % 256;
    auto offset = 60s * (block + 1) + 4s + 200ms * slot;
    if (i <= 4) offset = i == 1 ? 0ms : 60s + 1ms * i;
    else if (slot >= 253) offset = 60s * (block + 2) + 1990ms + (slot - 253) * 10ms;
    e.receipt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(offset).count();
    e.receipt_utc = base + offset;
    const auto t = std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
        e.receipt_utc.time_since_epoch()).count());
    if (i == n) e.kind = Kind::End;
    else if (i == 1) e.kind = Kind::Connected;
    else if (i == 4) {
        Input start;
        start.sequence = i;
        start.kind = Input::Kind::Start;
        start.session_id = "synthetic-paper";
        start.time = e.receipt_utc;
        start.clock_ns = start.receipt_ns = e.receipt_ns;
        start.configuration = script();
        e.kind = Kind::Normalized;
        e.epoch = 0;
        e.text = QJsonDocument(inputJson(start)).toJson(QJsonDocument::Compact).toStdString();
    } else if (slot == 254) e.kind = Kind::Timer;
    else if (i == 3 || slot % 4 == 3 || slot == 253) {
        const auto prices = block == 0 ? (slot == 255 ? "199.98,\"a\":200.02" : "199.99,\"a\":200")
            : (slot == 255 ? "204.98,\"a\":205.02" : "205,\"a\":205.01");
        e.text = std::string(R"({"type":"bidask","s":"AAPL","b":)") + prices + ",\"t\":" + t + "}";
    } else {
        unsigned x = i ^ seed;
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        e.text = std::string(R"({"type":"trade","data":[{"s":"AAPL","p":)") +
            (block ? "205" : "200") + ",\"v\":" + std::to_string(1 + x % 9) + ",\"t\":" + t + "}]}";
    }
    return e;
}
}

namespace bench {
// Exactly one dispatch per position, including the two repeats per complete minute.
inline Envelope binanceEvent(unsigned i, unsigned n, unsigned seed) {
    Envelope e;
    e.sequence = i;
    e.epoch = 1;
    const unsigned block = i == 1 ? 0 : (i - 2) / 256;
    const unsigned slot = i == 1 ? 0 : (i - 2) % 256;
    const auto offset = i == 1 ? 0ms : 60s * (block + 1) +
        (slot < 254 ? 4000ms + slot * 200ms : 62000ms + (slot - 254) * 10ms);
    e.receipt_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(offset).count();
    e.receipt_utc = base + offset;
    if (i == 1) e.kind = Kind::Connected;
    else if (i == n) e.kind = Kind::End;
    else if (slot == 254) e.kind = Kind::Timer;
    else if (slot % 4 == 3) {
        const auto id = slot == 15 ? i - 4 : i;
        e.text = R"({"s":"BTCUSDT","b":"99999","a":"100000","B":"1.)" +
            std::to_string((id + seed) % 100 + 100) + R"(","A":"0.80","u":)" + std::to_string(id) + "}";
    } else {
        const auto id = slot == 9 ? i - 1 : i;
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            e.receipt_utc.time_since_epoch()).count() - (slot == 9 ? 200 : 0);
        const char *flags[] = {R"(,"m":true)", R"(,"m":false)", R"(,"m":null)", ""};
        e.text = R"({"e":"trade","s":"BTCUSDT","p":"100000","q":"0.00100001","t":)" +
            std::to_string(id) + R"(,"T":)" + std::to_string(ms) + R"(,"E":)" + std::to_string(ms + 1) +
            flags[((id / 4) + seed) % 4] + "}";
    }
    return e;
}
}
