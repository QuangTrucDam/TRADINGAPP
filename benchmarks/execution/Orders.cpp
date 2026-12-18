#include "Components.hpp"
#include "Metrics.hpp"
#include "Tape.hpp"
#include "recording/SegmentFormat.hpp"

namespace bench {
// Grow legitimate paper records through a real momentum strategy. No private
// state injection. One live order is sampled before its fill, rejection or expiry.
static QJsonObject history(std::string type, unsigned limit) {
    SessionConfiguration c;
    c.realtime_confirmed = true;
    c.strategy = {StrategyKind::Momentum, "default", {}, 1, 1};
    if (type == "rejected") c.initial_cash = {0};
    c.maximum_records = std::max<std::size_t>(10000, limit);
    LiveSession session(c, "synthetic-paper");
    session.setHealth(true, base, 0, 1);
    QJsonObject rows;
    unsigned seq = 1;
    Histogram submit, fills, expiry, quotes;
    auto quote = [&](EventTime time, Tick ns) {
        session.onQuote({{2000000}, {2000000}, time, ns, {}}, time, ns, ++seq);
    };
    for (unsigned i = 0; i <= limit; ++i) {
        const auto b = bar(i, 2000000 + (type == "filled" ? i % 2 : i));
        const auto time = b.end + 2s;
        const Tick ns = (time - base).count();
        session.onTrade(b.close, b.end - 1s);
        auto begin = now();
        quote(time - 1ms, ns - 1000000);
        quotes.add(now() - begin);
        session.onBar(b, time, ns, ++seq);
        const auto transitions = session.takeTransitions();
        for (auto &x : transitions) if (x.decision_to_submit_ns) submit.add(*x.decision_to_submit_ns);
        const bool point = i == 0 || i == 10 || i == 100 || i == 1000 || i == 10000 || i == 20000;
        QJsonObject row;
        if (i && type != "rejected") {
            if (point) {
                check(session.snapshot().pending == 1, "missing active order");
                row["active_snapshot"] = measure(100, [&](auto) { return session.snapshot().pending; });
            }
            if (type == "filled") {
                const auto before = now();
                quote(time + 1ms, ns + 1000000);
                fills.add(now() - before);
            } else {
                const auto before = now();
                session.onTimer(time + 10s, ns + 10000000000LL, ++seq);
                expiry.add(now() - before);
            }
            session.takeTransitions();
        }
        if (!point) continue;
        auto paper = session.snapshot();
        check(paper.orders == i && !paper.pending && !paper.reserved_cash.units && !paper.reserved_shares &&
              (type == "filled" ? paper.fills : type == "rejected" ? paper.rejected : paper.expired) == i,
              "history outcome");
        row["quote_band"] = quotes.json();
        quotes = {};
        if (i) {
            if (expiry.count) row["expiry_band"] = expiry.json();
            expiry = {};
            row["submit_band"] = submit.json();
            if (fills.count) row["fill_quote_band"] = fills.json();
            submit = {}; fills = {};
        }
        const auto at = type == "expired" && i ? time + 10s : time + 2ms;
        const Tick clock = (at - base).count();
        row["timeout"] = measure(300, [&](auto) { session.onTimer(at, clock, ++seq); return seq; });
        row["snapshot"] = measure(300, [&](auto) { return session.snapshot().orders; });
        row["timer_snapshot"] = measure(300, [&](auto) {
            session.onTimer(at, clock, ++seq);
            return session.snapshot().orders;
        });
        row["view_copy"] = measure(300, [&](auto) { auto copy = paper; return copy.recent_orders.size(); });
        ProcessorState projection;
        projection.paper = paper;
        row["state_json"] = measure(50, [&](auto) { return segment::encode(stateJson(projection)).size(); });
        rows[QString::number(i)] = row;
    }
    return rows;
}
QJsonObject accounting(unsigned limit) {
    QJsonObject rows;
    PortfolioAccounting account({100000000});
    account.updateMark(1, {2000000});
    for (unsigned i = 0; i <= limit; ++i) {
        ExecutionReport x{i + 1, i + 1, {1, "AAPL"}, base + std::chrono::seconds(i),
            i % 2 ? Side::Sell : Side::Buy, 1, {2000000}, {}, OrderStatus::Filled, {}};
        if (i == 0 || i == 10 || i == 100 || i == 1000 || i == 10000) {
            QJsonObject row;
            row["account_copy"] = measure(30, [&](auto) { auto next = account; return next.cash().units; });
            row["mark_view"] = measure(300, [&](auto) { return account.snapshotAtMark(1, {2000000}).cash.units; });
            row["update_mark"] = measure(300, [&](auto) { account.updateMark(1, {2000000}); return account.quantity(1); });
            Histogram fill;
            std::uint64_t calls = 0, bytes = 0;
            for (int k = 0; k < 30; ++k) {
                auto copy = account;
                const auto initial = alloc;
                auto start = now();
                const auto result = copy.applyFill(x);
                fill.add(now() - start);
                calls += alloc.calls - initial.calls;
                bytes += alloc.bytes - initial.bytes;
                check(result.status == FillApplyStatus::Applied && copy.equity() == Money{100000000}, "fill");
            }
            row["apply_fill"] = fill.json();
            row["calls_per_fill"] = calls / 30.;
            row["bytes_per_fill"] = bytes / 30.;
            rows[QString::number(i)] = row;
        }
        check(account.applyFill(x).status == FillApplyStatus::Applied, "grow account");
    }
    return rows;
}
QJsonObject lookup(bool quick) {
    QJsonObject rows;
    for (unsigned n : { 0, 10, 100, 1000, 10000, 100000 }) {
        if (quick && n > 1000) break;
        // Layout stress only. No account, execution or invented live history.
        std::vector<Order> data(n);
        for (auto &order : data) order.status = OrderStatus::Filled;
        QJsonObject row;
        for (unsigned active : { 0, 1, 10, 64 }) {
            if (n < active) continue;
            for (unsigned i = 0; i < active; ++i) data[n - 1 - i].status = OrderStatus::Accepted;
            row[QString::number(active)] = measure(200, [&](auto) {
                return PendingOrderView(data).orders().size();
            });
        }
        rows[QString::number(n)] = row;
    }
    return rows;
}
QJsonObject orders(unsigned size) {
    QJsonObject result;
    for (auto type : { "filled", "expired", "rejected" }) result[type] = history(type, size);
    result["session_bytes"] = int(sizeof(LiveSession));
    return result;
}
}
