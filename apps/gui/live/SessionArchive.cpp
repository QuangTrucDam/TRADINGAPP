#include "SessionArchive.hpp"
#include "RecordingPrivacy.hpp"
#include "core/FixedPoint.hpp"
#include <QCryptographicHash>
#include <QFile>
#include <QDateTime>
#include <QUuid>
#include <QRegularExpression>
#include <array>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSysInfo>
#include <QThread>
#include <algorithm>
#include <chrono>
#include <charconv>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <thread>
namespace trading_app_cli::live {
namespace {
template<class T> QJsonValue number(T n) { return QString::number(n); }

// Table order is the frozen v3 wire code. V4 always uses the explicit string.
using K = Input::Kind;
constexpr std::pair<K, const char *> kinds[] = {
    {K::Connected,"connected"}, {K::Subscribed,"subscribed"}, {K::Heartbeat,"heartbeat"},
    {K::Trade,"trade"}, {K::Quote,"quote"}, {K::Timer,"timer"}, {K::Gap,"gap"},
    {K::Reject,"reject"}, {K::Start,"start"}, {K::Stop,"stop"}, {K::Indicator,"indicator"},
    {K::End,"end"}, {K::Failure,"failure"}, {K::Rolling,"rolling_vwap"}, {K::Depth,"depth"}};
constexpr std::pair<StrategyKind, const char *> strategies[] = {
    {StrategyKind::DoNothing,"idle"}, {StrategyKind::Scripted,"scripted"},
    {StrategyKind::Momentum,"momentum"}, {StrategyKind::VNMomentum,"vn_momentum"}};
constexpr std::pair<OrderStatus, const char *> statuses[] = {
    {OrderStatus::Submitted,"submitted"}, {OrderStatus::Accepted,"accepted"},
    {OrderStatus::Filled,"filled"}, {OrderStatus::Rejected,"rejected"}, {OrderStatus::Expired,"expired"}};
constexpr std::pair<ChannelStatus, const char *> channels[] = {
    {ChannelStatus::Awaiting,"awaiting"}, {ChannelStatus::Active,"active"}, {ChannelStatus::Quiet,"quiet"},
    {ChannelStatus::Unavailable,"unavailable"}, {ChannelStatus::Denied,"denied"},
    {ChannelStatus::Limited,"limited"}, {ChannelStatus::Disabled,"disabled"}};

QJsonValue wire(const auto &table, auto value, bool legacy = false) {
    int code = 0;
    for (auto [key, name] : table) {
        if (key == value)
            return legacy ? QJsonValue(code) : QJsonValue(name);
        ++code;
    }
    throw UnsupportedArchive("Unsupported enum value");
}
auto decodeEnum(const auto &table, QJsonValue value) {
    int code = 0;
    for (auto [key, name] : table)
        if (value.toInt(-1) == code++ || value.toString() == name)
            return key;
    throw UnsupportedArchive("Unsupported wire identifier");
}
std::int64_t integer(const QJsonObject &o, const char *key) {
    if (!o.value(key).isString())
        throw std::invalid_argument(std::string("Missing exact integer: ") + key);
    bool ok = false;
    auto n = o.value(key).toString().toLongLong(&ok);
    if (!ok)
        throw std::invalid_argument("Invalid integer in archive");
    return n;
}
std::uint64_t natural(const QJsonObject &o, const char *key) {
    bool ok = false;
    const auto value = o.value(key).toString();
    const auto n = value.toULongLong(&ok);
    if (!ok || value != QString::number(n))
        throw std::invalid_argument("Invalid unsigned archive field");
    return n;
}
QString text(const std::string &s) { return QString::fromStdString(s); }
QByteArray canonical(QJsonObject o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }
std::string string(const QJsonObject &o, const char *key) {
    if (!o.value(key).isString())
        throw std::invalid_argument("Missing archive text field");
    return o.value(key).toString().toStdString();
}
EventTime time(const QJsonObject &o, const char *key) {
    return EventTime{std::chrono::nanoseconds(integer(o, key))};
}
QJsonObject instrumentJson(const Instrument &i) {
    return {{"id", number(i.id)},
            {"symbol", text(i.symbol)},
            {"currency", "USD"},
            {"price_scale", number(i.price_scale)},
            {"step", number(i.whole_share_step)}};
}
Instrument instrumentFromJson(const QJsonObject &o) {
    if (o.value("currency").toString() != "USD")
        throw std::invalid_argument("Unsupported account currency");
    return {natural(o, "id"), string(o, "symbol"), Currency::USD, integer(o, "price_scale"),
            integer(o, "step")};
}
constexpr std::pair<BuyerEvidence, const char *> buyers[] = {
    {BuyerEvidence::Unavailable,"unavailable"}, {BuyerEvidence::Missing,"missing"},
    {BuyerEvidence::Invalid,"invalid"}, {BuyerEvidence::Maker,"maker"}, {BuyerEvidence::Taker,"taker"}};

QJsonValue sizeJson(DisplaySize size) {
    switch (size.status()) {
    case DisplaySize::Status::Available: return number(*size.atoms());
    case DisplaySize::Status::Missing: return "missing";
    case DisplaySize::Status::Invalid: return "invalid";
    default: return "unavailable";
    }
}
DisplaySize readSize(const QJsonObject &o, const char *key) {
    const auto value = o.value(key);
    if (value.isUndefined() || value == "unavailable") return {};
    if (value == "missing") return DisplaySize::missing();
    if (value == "invalid") return DisplaySize::invalid();
    return DisplaySize::fromAtoms(integer(o,key));
}
QJsonObject tradeJson(const Trade &t, bool explicitEvidence = false) {
    QJsonObject o{{"time", number(t.time.time_since_epoch().count())},
                  {"price", number(t.price.units)},
                  {"quantity_atoms", number(t.quantity_atoms)}};
    if (explicitEvidence || t.buyer != BuyerEvidence::Unavailable)
        o["buyer"] = wire(buyers,t.buyer);
    if (t.event_time)
        o["event_ns"] = number(t.event_time->time_since_epoch().count());
    if (t.id)
        o["id"] = number(*t.id);
    return o;
}
QJsonObject quoteJson(const LiveQuote &q, bool explicitEvidence = false) {
    QJsonObject o{
        {"bid", number(q.bid.units)}, {"ask", number(q.ask.units)}, {"receipt_ns", number(q.receipt_ns)}};
    if (explicitEvidence || q.bid_size != DisplaySize{} || q.ask_size != DisplaySize{}) {
        o["bid_atoms"] = sizeJson(q.bid_size);
        o["ask_atoms"] = sizeJson(q.ask_size);
    }
    if (q.source_time)
        o["time"] = number(q.source_time->time_since_epoch().count());
    if (q.update_id)
        o["update_id"] = number(*q.update_id);
    return o;
}
// Canonical, locale-free decimal tuples. An underscore means no evidence.
// Only the exact inputs of ratios are authoritative. See E2-1 wire table.
class Tuple {
    QByteArray bytes_;
  public:
    Tuple() { bytes_.reserve(128); }
    void push(Wide n) {
        if (!bytes_.isEmpty()) bytes_ += ',';
        char buffer[41];
        if (n >= INT64_MIN && n <= INT64_MAX) {
            auto end = std::to_chars(buffer, buffer+sizeof(buffer), static_cast<std::int64_t>(n)).ptr;
            bytes_.append(buffer, end-buffer);
            return;
        }
        const bool negative = n < 0;
        auto end = buffer + sizeof(buffer);
        auto p = end;
        do {
            const int digit = int(n % 10);
            *--p = char('0' + std::abs(digit));
            n /= 10;
        } while (n);
        if (negative) *--p = '-';
        bytes_.append(p,end-p);
    }
    template<class T> void push(std::optional<T> n) {
        if (n) push(*n);
        else bytes_ += bytes_.isEmpty() ? "_" : ",_";
    }
    template<class... Ts> void fields(Ts... values) { (push(values), ...); }
    const QByteArray &bytes() const { return bytes_; }
};

QString levelTuple(const std::vector<DepthLevel> &side) {
    Tuple row;
    for (auto [p,q]:side) row.fields(p.units,q);
    return QString::fromLatin1(row.bytes());
}
std::vector<DepthLevel> parseLevels(const QJsonValue &v,std::size_t limit) {
    if (!v.isString()) throw std::invalid_argument("Depth rows");
    auto data=v.toString().toLatin1();
    auto begin=data.constData(),end=begin+data.size();
    std::vector<DepthLevel> result;
    auto count=(std::count(begin,end,',')+1)/2;
    if (std::size_t(count)>limit) throw std::invalid_argument("Too many depth rows");
    result.reserve(count);
    auto atom=[&] {
        std::int64_t n{};
        auto [p,ec]=std::from_chars(begin,end,n);
        if (ec!=std::errc{} || (p!=end && *p!=',') || n<0)
            throw std::invalid_argument("Invalid depth atom");
        begin=p+(p!=end);
        return n;
    };
    while (begin!=end) {
        auto price=atom();
        if (!price) throw std::invalid_argument("Depth price");
        result.push_back({{price},atom()});
    }
    return result;
}
QJsonObject depthInput(const DepthEvent &e) {
    return {{"type",int(e.kind)},{"request",number(e.request.id)},{"generation",number(e.request.generation)},
        {"limit",e.request.limit},{"first",number(e.first)},{"last",number(e.last)},
        {"event_ms",number(e.event_ms)},{"http",e.http},{"retry",e.retry_seconds},{"bytes",number(e.bytes)},
        {"bids",levelTuple(e.bids)},{"asks",levelTuple(e.asks)}};
}
DepthMessage parseDepth(const QJsonObject &o,std::uint64_t epoch) {
    auto e=std::make_shared<DepthEvent>();
    int kind=o["type"].toInt(-1);
    if (kind<0 || kind>int(DepthKind::Denied)) throw UnsupportedArchive("Depth input version");
    e->kind=DepthKind(kind);
    e->first=natural(o,"first");
    e->last=natural(o,"last");
    e->event_ms=natural(o,"event_ms");
    e->bytes=natural(o,"bytes");
    e->request={epoch,natural(o,"generation"),natural(o,"request"),o["limit"].toInt()};
    e->http=o["http"].toInt();
    e->retry_seconds=o["retry"].toInt();
    const bool rest=e->kind==DepthKind::Snapshot || e->kind==DepthKind::RestError;
    if (!epoch || !e->request.generation || rest!=bool(e->request.id) ||
        e->retry_seconds<0 || e->bytes>DepthSync::maxSnapshot ||
        (rest && (e->request.limit<1 || e->request.limit>7500)))
        throw std::invalid_argument("Invalid depth identity");
    e->bids=parseLevels(o["bids"],rest ? e->request.limit : DepthSync::maxDelta);
    e->asks=parseLevels(o["asks"],rest ? e->request.limit : DepthSync::maxDelta-e->bids.size());
    return e;
}
QJsonObject depthCommit(const ProcessorState &state) {
    auto &v=*state.depth;
    auto &s=v.status;
    Tuple sync;
    sync.fields(int(s.phase),int(s.fault),s.epoch,s.generation,s.request_id,s.snapshot,s.local,
                s.recoveries,s.duplicates,s.failed_first,s.failed_last,s.expected,s.events,s.levels,
                s.bytes,s.retries,s.receipt,s.deadline,s.retry_at,s.fresh(state.clock_ns));
    QJsonObject result{{"sync",QString::fromLatin1(sync.bytes())}};
    for (bool bid:{true,false}) {
        auto &c=bid?v.bid:v.ask;
        auto &side=bid?v.bids:v.asks;
        Tuple t;
        t.fields(c.boundary,c.initial,c.known,c.reliable,c.fingerprint);
        if (!side.empty()) {
            t.fields(side.front().level.price.units,side.front().level.atoms);
            for (auto n:{5u,10u,20u,50u,100u})
                if (side.size()>=n) t.fields(side[n-1].cumulative,side[n-1].notional);
            t.fields(side.back().cumulative,side.back().notional);
        }
        result[bid?"bid":"ask"]=QString::fromLatin1(t.bytes());
        if (state.checkpoint)
            result[bid?"bids":"asks"]=levelTuple(bid?state.checkpoint->bids:state.checkpoint->asks);
    }
    return result;
}

QByteArray tradeTuple(const TradeTotals &t) {
    Tuple row;
    row.fields(t.period,t.samples,t.cursor,t.revision,t.rolling.numerator,t.rolling.quantity,
               t.session.numerator,t.session.quantity,t.cvd.known,t.cvd.unknown,t.cvd.sum,t.cvd.current);
    return row.bytes();
}

struct AnalyticsEvidence {
    QByteArray book, pending, trades;
    explicit AnalyticsEvidence(const ProcessorState &s) {
        const auto &a = *s.analytics;
        const auto &b = a.book;
        const auto &p = b.point;
        const auto &i = p.interval;
        Tuple q;
        q.fields(int(b.status),b.started,p.segment,p.observed.time_since_epoch().count(),
                 i.start.time_since_epoch().count(),i.eligible,i.transitions,i.invalid,i.breaks,
                 i.complete,i.ofi,b.event,p.cumulative);
        if (b.baseline) {
            const auto &v = *b.baseline;
            q.fields(v.bid.units,v.ask.units,v.bid_size.atoms(),v.ask_size.atoms(),v.receipt_ns,v.update_id);
        }
        book = q.bytes();
        Tuple rows;
        rows.push(a.last_signed);
        for (const auto &m : s.pending) {
            if (!m.notional) break;
            // The forming commitment already includes the newest minute's
            // key and all six buckets. Earlier minutes need the full tuple.
            if (s.forming && s.forming->start == m.start) {
                rows.push(m.notional);
            } else {
                const auto &v = m.classified;
                rows.fields(m.start.time_since_epoch().count(),m.notional,v.buy_atoms,v.sell_atoms,
                            v.unknown_atoms,v.buy_count,v.sell_count,v.unknown_count);
            }
        }
        pending = rows.bytes();
        // An empty tuple denotes precisely the versioned initial totals.
        if (a.trades != TradeTotals{}) trades = tradeTuple(a.trades);
    }
};
QJsonObject barJson(const Bar &b, bool legacy, bool intermediate = false) {
    QJsonObject o{{"start", number(b.start.time_since_epoch().count())},
            {"end", number(b.end.time_since_epoch().count())},
            {"open", number(b.open.units)},
            {"high", number(b.high.units)},
            {"low", number(b.low.units)},
            {"close", number(b.close.units)},
            {"volume_atoms", number(b.volume_atoms)},
            {"sequence", number(b.sequence)}};
    if (b.finalized && !legacy) {
        Tuple row;
        row.fields(b.notional,b.direction.delta);
        o["flow"] = QString::fromLatin1(row.bytes());
        if (intermediate) o["totals"] = QString::fromLatin1(tradeTuple(*b.finalized));
    }
    if (b.classified && !legacy) {
        const auto &v = *b.classified;
        o["classified"] = QJsonArray{number(v.buy_atoms), number(v.sell_atoms), number(v.unknown_atoms),
                                     number(v.buy_count), number(v.sell_count), number(v.unknown_count)};
    }
    if (!legacy)
        o["trade_count"] = number(b.trade_count);
    return o;
}
QJsonObject portfolioJson(const PortfolioSnapshot &p) {
    QJsonArray positions;
    for (const auto &pos : p.positions) {
        QJsonObject q{{"instrument", instrumentJson(pos.instrument)},
                      {"quantity", number(pos.quantity)},
                      {"cost", number(pos.remaining_acquisition_cost.units)}};
        if (pos.mark)
            q["mark"] = number(pos.mark->units);
        positions.append(q);
    }
    QJsonObject out{{"initial_cash", number(p.initial_cash.units)},
                    {"cash", number(p.cash.units)},
                    {"realized", number(p.realized_pnl.units)},
                    {"fees", number(p.total_fees.units)},
                    {"positions", positions}};
    if (p.equity)
        out["equity"] = number(p.equity->units);
    if (p.unrealized_pnl)
        out["unrealized"] = number(p.unrealized_pnl->units);
    return out;
}
QJsonObject orderJson(const PaperOrder &p, bool legacy) {
    const auto &o = p.order;
    return {{"id", number(o.id)},
            {"instrument", instrumentJson(o.request.instrument)},
            {"strategy", legacy ? text(o.request.strategy_id) :
                strategyIdentity(o.request.strategy_id,o.request.instrument.symbol)},
            {"side", o.request.side == Side::Buy ? "buy" : "sell"},
            {"quantity", number(o.request.quantity)},
            {"status", wire(statuses, o.status, legacy)},
            {"time", number(o.submission_time.time_since_epoch().count())},
            {"sequence", number(o.submission_dispatch_sequence)},
            {"reason", text(legacy ? o.reason : safeReason(o.reason))},
            {"protection", number(p.protection.units)},
            {"reserved_cash", number(p.reserved_cash.units)},
            {"reserved_shares", number(p.reserved_shares)},
            {"submitted_ns", number(p.submitted_ns)},
            {"expiry_ns", number(p.expiry_ns)}};
}
Side side(const QJsonObject &o) {
    auto s = o.value("side").toString();
    if (s != "buy" && s != "sell")
        throw std::invalid_argument("Invalid side");
    return s == "buy" ? Side::Buy : Side::Sell;
}
PaperOrder orderFromJson(const QJsonObject &o) {
    PaperOrder p;
    p.order.id = natural(o, "id");
    p.order.request = {instrumentFromJson(o.value("instrument").toObject()), string(o, "strategy"), side(o),
                       integer(o, "quantity"), OrderType::Market};
    p.order.status = decodeEnum(statuses, o.value("status"));
    p.order.submission_time = time(o, "time");
    p.order.submission_dispatch_sequence = natural(o, "sequence");
    p.order.submission_sequence = p.order.submission_dispatch_sequence;
    p.order.reason = string(o, "reason");
    p.protection = {integer(o, "protection")};
    p.reserved_cash = {integer(o, "reserved_cash")};
    p.reserved_shares = integer(o, "reserved_shares");
    p.submitted_ns = integer(o, "submitted_ns");
    p.expiry_ns = integer(o, "expiry_ns");
    return p;
}
QJsonObject executionJson(const ExecutionReport &e) {
    return {{"order_id", number(e.order_id)},
            {"execution_id", number(e.execution_id)},
            {"instrument", instrumentJson(e.instrument)},
            {"time", number(e.fill_time.time_since_epoch().count())},
            {"side", e.side == Side::Buy ? "buy" : "sell"},
            {"quantity", number(e.quantity)},
            {"price", number(e.price.units)},
            {"fee", number(e.fee.units)}};
}
ExecutionReport executionFromJson(const QJsonObject &o) {
    return {natural(o, "order_id"),
            natural(o, "execution_id"),
            instrumentFromJson(o.value("instrument").toObject()),
            time(o, "time"),
            side(o),
            integer(o, "quantity"),
            Price{integer(o, "price")},
            Money{integer(o, "fee")},
            OrderStatus::Filled,
            {}};
}
QJsonObject paperJson(const PaperSnapshot &p, bool legacy) {
    QJsonObject o{{"id", legacy ? text(p.id) : paperIdentity(p.id)},
                  {"state", text(p.state)},
                  {"reserved_cash", number(p.reserved_cash.units)},
                  {"reserved_shares", number(p.reserved_shares)},
                  {"bars", number(p.bars)},
                  {"orders", number(p.orders)},
                  {"fills", number(p.fills)},
                  {"rejected", number(p.rejected)},
                  {"expired", number(p.expired)},
                  {"pending", number(p.pending)},
                  {"warmup_required", number(p.warmup_required)},
                  {"warmup_completed", number(p.warmup_completed)}};
    if (p.account)
        o["account"] = portfolioJson(*p.account);
    if (p.mark_time)
        o["mark_time"] = number(p.mark_time->time_since_epoch().count());
    return o;
}
QByteArray digest(const QJsonObject &object) {
    return QCryptographicHash::hash(canonical(object), QCryptographicHash::Sha256).toHex();
}
}
QJsonObject configurationJson(const SessionConfiguration &c) {
    QJsonArray decisions;
    for (const auto &d : c.strategy.decisions)
        decisions.append(QJsonObject{{"bar", number(d.completed_bar_index)},
                                     {"side", d.side == Side::Buy ? "buy" : "sell"},
                                     {"quantity", number(d.quantity)}});
    return {{"instrument", instrumentJson(c.instrument)},
            {"initial_cash", number(c.initial_cash.units)},
            {"strategy", wire(strategies, c.strategy.kind)},
            {"strategy_id", strategyIdentity(c.strategy.strategy_id,c.instrument.symbol)},
            {"lookback", number(c.strategy.lookback)},
            {"buy_quantity", number(c.strategy.buy_quantity)},
            {"threshold", c.strategy.threshold},
            {"vol_floor", c.strategy.volFloor},
            {"decisions", decisions},
            {"fee", number(c.execution.flat_fee.units)},
            {"slippage", number(c.execution.slippage_units)},
            {"max_order_quantity", number(c.maximum_order_quantity)},
            {"max_position", number(c.maximum_position)},
            {"max_order_notional", number(c.maximum_order_notional.units)},
            {"max_pending", number(c.maximum_pending)},
            {"max_records", number(c.maximum_records)},
            {"protection_bps", c.protection_bps},
            {"order_timeout_ms", number(c.order_timeout.count())},
            {"quote_max_age_ms", number(c.quote_max_age.count())},
            {"realtime_confirmed", c.realtime_confirmed}};
}
SessionConfiguration configurationFromJson(const QJsonObject &o) {
    SessionConfiguration c;
    c.instrument = instrumentFromJson(o.value("instrument").toObject());
    c.initial_cash = {integer(o, "initial_cash")};
    c.strategy.kind = decodeEnum(strategies, o.value("strategy"));
    c.strategy.strategy_id = string(o, "strategy_id");
    c.strategy.lookback = natural(o, "lookback");
    c.strategy.buy_quantity = integer(o, "buy_quantity");
    c.strategy.threshold = o.value("threshold").toDouble();
    c.strategy.volFloor = o.value("vol_floor").toDouble();
    for (auto value : o.value("decisions").toArray()) {
        auto d = value.toObject();
        c.strategy.decisions.push_back({natural(d, "bar"), side(d), integer(d, "quantity")});
    }
    c.execution.flat_fee = {integer(o, "fee")};
    c.execution.slippage_units = integer(o, "slippage");
    c.maximum_order_quantity = integer(o, "max_order_quantity");
    c.maximum_position = integer(o, "max_position");
    c.maximum_order_notional = {integer(o, "max_order_notional")};
    c.maximum_pending = natural(o, "max_pending");
    c.maximum_records = natural(o, "max_records");
    c.protection_bps = o.value("protection_bps").toInt(-1);
    c.order_timeout = std::chrono::milliseconds(integer(o, "order_timeout_ms"));
    c.quote_max_age = std::chrono::milliseconds(integer(o, "quote_max_age_ms"));
    c.realtime_confirmed = o.value("realtime_confirmed").toBool();
    validateSession(c);
    return c;
}
QJsonObject inputJson(const Input &i, MarketPolicy market) {
    QJsonObject o{{"kind", wire(kinds, i.kind)},   {"sequence", number(i.sequence)},
                  {"command_id", number(i.command_id)}, {"time", number(i.time.time_since_epoch().count())},
                  {"clock_ns", number(i.clock_ns)},     {"receipt_ns", number(i.receipt_ns)},
                  {"reason", text(safeReason(i.reason))}, {"session_id", paperIdentity(i.session_id)},
                  {"period", number(i.period)}};
    if (i.depth) o["depth"]=depthInput(*i.depth);
    if (i.discarded_batch)
        o["discarded_batch"] = true;
    if (i.receipt_utc) {
        o["receipt_utc_ns"] = number(i.receipt_utc->time_since_epoch().count());
        o["envelope_sequence"] = number(i.envelope_sequence);
        o["observation_index"] = number(i.observation_index);
    }
    if (i.dispatch_utc)
        o["dispatch_utc_ns"] = number(i.dispatch_utc->time_since_epoch().count());
    if (i.epoch)
        o["epoch"] = number(i.epoch);
    if (i.trade)
        o["trade"] = tradeJson(*i.trade,market != MarketPolicy::R3D);
    if (i.quote)
        o["quote"] = quoteJson(*i.quote,market != MarketPolicy::R3D);
    if (i.configuration) {
        auto cfg = configurationJson(*i.configuration);
        o["configuration"] = cfg;
        o["configuration_hash"] = QString::fromLatin1(digest(cfg));
    }
    return o;
}
Input inputFromJson(const QJsonObject &o) {
    Input i;
    i.kind = decodeEnum(kinds, o.value("kind"));
    i.sequence = natural(o, "sequence");
    i.discarded_batch = o.value("discarded_batch").toBool();
    if (o.contains("receipt_utc_ns")) {
        i.receipt_utc = time(o, "receipt_utc_ns");
        i.envelope_sequence = natural(o, "envelope_sequence");
        i.observation_index = natural(o, "observation_index");
    }
    if (o.contains("dispatch_utc_ns"))
        i.dispatch_utc = time(o, "dispatch_utc_ns");
    if (o.contains("epoch"))
        i.epoch = natural(o, "epoch");
    if (i.kind==K::Depth) i.depth=parseDepth(o["depth"].toObject(),i.epoch);
    i.command_id = natural(o, "command_id");
    i.time = time(o, "time");
    i.clock_ns = integer(o, "clock_ns");
    i.receipt_ns = integer(o, "receipt_ns");
    i.reason = string(o, "reason");
    i.session_id = string(o, "session_id");
    i.period = natural(o, "period");
    if (o.contains("trade")) {
        auto t = o.value("trade").toObject();
        Trade trade{time(t, "time"), Price{integer(t, "price")}, integer(t, "quantity_atoms"), {}};
        if (t.contains("id"))
            trade.id = natural(t, "id");
        if (t.contains("buyer"))
            trade.buyer = decodeEnum(buyers,t.value("buyer"));
        if (t.contains("event_ns"))
            trade.event_time = time(t,"event_ns");
        i.trade = trade;
    }
    if (o.contains("quote")) {
        auto q = o.value("quote").toObject();
        LiveQuote quote{Price{integer(q, "bid")}, Price{integer(q, "ask")}, {}, integer(q, "receipt_ns"), {}};
        if (q.contains("time"))
            quote.source_time = time(q, "time");
        if (q.contains("update_id"))
            quote.update_id = natural(q, "update_id");
        quote.bid_size = readSize(q,"bid_atoms");
        quote.ask_size = readSize(q,"ask_atoms");
        i.quote = quote;
    }
    if (o.contains("configuration")) {
        auto cfg = o.value("configuration").toObject();
        if (o.value("configuration_hash").toString().toLatin1() != digest(cfg))
            throw std::invalid_argument("Configuration hash mismatch");
        i.configuration = configurationFromJson(cfg);
    }
    return i;
}
QJsonObject resultJson(const ProcessingResult &r, bool legacy) {
    QJsonArray bars, events;
    for (const auto &b : r.bars)
        // The last seal is already exact in commit.analytics.trades.
        bars.append(barJson(b, legacy, &b != &r.bars.back()));
    for (const auto &t : r.transitions) {
        const auto reason = legacy || t.kind == "decision" ? t.reason : safeReason(t.reason);
        QJsonObject o{{"kind", text(t.kind)}, {"reason", text(reason)}};
        if (t.valuation && !legacy) {
            o["bar_end_ns"] = number(t.valuation->bar_end.time_since_epoch().count());
            o["evaluated_ns"] = number(t.valuation->evaluated_at.time_since_epoch().count());
            if (t.valuation->close_equity)
                o["close_equity"] = number(t.valuation->close_equity->units);
        }
        if (t.order)
            o["order"] = orderJson(*t.order, legacy);
        if (t.execution)
            o["execution"] = executionJson(*t.execution);
        events.append(o);
    }
    QJsonObject result{{"quality", text(r.quality)}, {"bars", bars}, {"events", events}};
    if (r.closed_interval && !legacy) {
        const auto &p = *r.closed_interval;
        const auto &i = p.interval;
        Tuple row;
        row.fields(i.start.time_since_epoch().count(),i.eligible,i.transitions,i.invalid,i.breaks,
                   i.complete,i.ofi,p.cumulative,p.segment,p.observed.time_since_epoch().count());
        result["quote_interval"] = QString::fromLatin1(row.bytes());
    }
    return result;
}
QJsonObject stateJson(const ProcessorState &s, bool legacy) {
    QJsonObject o{{"feed_state", text(s.feed_state)},
                  {"error", text(legacy ? s.error : safeReason(s.error))},
                  {"connected", s.connected},
                  {"subscribed", s.subscribed},
                  {"failed", s.failed},
                  {"processed", number(s.processed)},
                  {"trades", number(s.trades)},
                  {"quotes", number(s.quotes)},
                  {"rejected", number(s.rejected)},
                  {"duplicates", number(s.duplicates)},
                  {"gaps", number(s.gaps)},
                  {"reconnects", number(s.reconnects)},
                  {"late", number(s.late)},
                  {"command_ack", number(s.command_ack)},
                  {"time", number(s.now.time_since_epoch().count())},
                  {"clock_ns", number(s.clock_ns)},
                  {"indicator_period", number(s.indicator_period)},
                  {"warmup", number(s.warmup)},
                  {"paper", paperJson(s.paper,legacy)}};
    if (s.depth) o["depth"]=depthCommit(s);
    if (!legacy) {
        if (s.analytics) {
            const AnalyticsEvidence e(s);
            o["analytics"] = QJsonObject{{"book",QString::fromLatin1(e.book)},
                {"pending",QString::fromLatin1(e.pending)}, {"trades",QString::fromLatin1(e.trades)}};
        }
        const auto &q = s.quote_quality;
        o["quote_quality"] = QJsonObject{{"epoch",number(q.epoch)}, {"blocked",q.blocked},
            {"accepted",number(q.accepted)}, {"duplicates",number(q.duplicates)},
            {"outdated",number(q.outdated)}, {"conflicts",number(q.conflicts)},
            {"invalid",number(q.invalid)}, {"invalid_time",number(q.invalid_time)}, {"obsolete",number(q.obsolete)}};
        const auto &c = s.channels;
        QJsonObject health{{"quote",wire(channels, c.quote_status)}, {"clock_fault",c.clock_fault},
            {"require_trade",c.require_trade}, {"trade_active",c.tradeActive(s.now,s.clock_ns)}};
        auto evidence = [&](const char *key, auto value) {
            if (value)
                health[key] = number(*value);
        };
        evidence("connected_ns",c.connected_ns);
        evidence("ack_ns",c.ack_ns);
        evidence("heartbeat_ns",c.heartbeat_ns);
        evidence("first_trade_ns",c.first_trade_ns);
        evidence("trade_ns",c.trade_ns);
        evidence("quote_ns",c.quote_ns);
        if (c.trade_time)
            health["trade_time"] = number(c.trade_time->time_since_epoch().count());
        o["channels"] = health;
        o["watermark"] = number(s.watermark.time_since_epoch().count());
        o["sealed_through"] = number(s.sealed_through.time_since_epoch().count());
        o["indicator_resets"] = number(s.indicator_resets);
        o["discarded_batches"] = number(s.discarded_batches);
        QJsonArray pending;
        for (const auto &order : s.paper.pending_orders)
            pending.append(orderJson(order, false));
        o["pending_orders"] = pending;
        o["paper_gate"] = text(s.paper.blocked_reason);
    }
    if (s.trade_conflicts) o["trade_conflicts"] = number(s.trade_conflicts);
    if (s.last)
        o["last"] = tradeJson(*s.last);
    if (s.quote)
        o["quote"] = quoteJson(*s.quote);
    if (s.forming)
        o["forming"] = barJson(*s.forming, legacy);
    if (s.sma)
        o["sma"] = *s.sma;
    if (s.ema)
        o["ema"] = *s.ema;
    if (s.rsi)
        o["rsi"] = *s.rsi;
    return o;
}
namespace {
QJsonObject r4Policies() {
    return {{"event","normalized-1"}, {"interpreter","dispatch-1"}, {"strategy","R1A"},
            {"execution","paper-1"}, {"accounting","R1B"}, {"market_data","R3D"}};
}
QJsonObject r5Policies() {
    auto p = r4Policies();
    p["strategy"] = "R5";
    p["execution"] = "paper-2-full-fill-unlimited";
    return p;
}
QJsonObject e1Policies() {
    auto p = r5Policies();
    p["event"] = "normalized-2";
    p["market_data"] = "E1";
    return p;
}
QJsonObject policies() {
    auto p = e1Policies();
    p["analytics"] = "E2-1";
    return p;
}
QJsonObject depthPolicies() {
    auto p=policies();
    p["depth"]="E3-1";
    return p;
}
}
QJsonObject recordingMetadata(const QJsonObject &source) {
    const bool crypto = source["provider"] == "binance";
    QJsonObject m{{"schema",4}, {"kind","metadata"}, {"policies",policies()},
        {"session",source["session"]}, {"symbol",source["symbol"]}, {"provider",source["provider"]},
        {"asset",crypto ? "spot" : "equity"}, {"currency",crypto ? "USDT" : "USD"},
        {"price_scale",number(usd_scale)}, {"money_scale",number(usd_scale)},
        {"quantity_scale",number(quantity_scale)}, {"bar_interval_seconds",60}, {"grace_ms",2000},
        {"source_mode",source["source_mode"]}, {"bidask_enabled",source["bidask_enabled"]},
        {"bidask_poll_ms",source["bidask_poll_ms"]}, {"input_queue_capacity",source["input_queue_capacity"]},
        {"entitlement",crypto ? "public" : "unverified"}, {"account","none_until_start"},
        {"created_utc_ms",number(QDateTime::currentMSecsSinceEpoch())}, {"build_id",M3_BUILD_ID},
        {"code_sha256",M3_SOURCE_HASH}, {"compiler",M3_COMPILER_INFO}, {"qt",qVersion()}};
    if (source["depth_limit"].toInt()) {
        m["policies"]=depthPolicies();
        m["depth_limit"]=source["depth_limit"].toInt();
    }
    validateMetadata(m);
    return m;
}
void validateMetadata(const QJsonObject &m) {
    const bool depth=m["policies"]==depthPolicies();
    if (depth!=m.contains("depth_limit") || (depth && (m["provider"]!="binance" ||
        m["depth_limit"].toInt()<1 || m["depth_limit"].toInt()>7500)))
        throw UnsupportedArchive("Unsupported depth configuration");
    if (m["schema"] != 4 || (!depth && m["policies"] != policies() && m["policies"] != e1Policies() && m["policies"] != r5Policies() && m["policies"] != r4Policies()) || m.contains("required"))
        throw UnsupportedArchive("Unsupported schema, policy or required extension");
    const auto crypto = m["provider"] == "binance";
    static const QRegularExpression symbol("^[A-Z0-9:._/-]{1,64}\\z"), hash("^[a-f0-9]{64}\\z");
    const auto session = QUuid(m["session"].toString());
    if (m["kind"] != "metadata" || session.isNull() || session.toString(QUuid::WithoutBraces) != m["session"] ||
        !symbol.match(m["symbol"].toString()).hasMatch() ||
        (crypto ? m["symbol"] != "BTCUSDT" : m["provider"] != "finnhub") ||
        m["currency"] != (crypto ? "USDT" : "USD") || m["asset"] != (crypto ? "spot" : "equity") ||
        m["entitlement"] != (crypto ? "public" : "unverified") || m["account"] != "none_until_start" ||
        m["price_scale"] != number(usd_scale) || m["money_scale"] != number(usd_scale) ||
        m["quantity_scale"] != number(quantity_scale) || m["bar_interval_seconds"] != 60 || m["grace_ms"] != 2000 ||
        !m["bidask_enabled"].isBool() || m["bidask_poll_ms"].toInt() < 2000 || m["bidask_poll_ms"].toInt() > 60000 ||
        !natural(m,"input_queue_capacity") || !natural(m,"created_utc_ms") ||
        !hash.match(m["build_id"].toString()).hasMatch() || !hash.match(m["code_sha256"].toString()).hasMatch() ||
        m["compiler"].toString().isEmpty() || m["qt"].toString().isEmpty() ||
        (m["source_mode"] != "synthetic_demo" && m["source_mode"] != "injected_fixture" &&
         m["source_mode"] != "provider_stream"))
        throw std::invalid_argument("Missing or invalid recording metadata");
}
ArchiveWriter::ArchiveWriter(const std::string &path, QJsonObject metadata, RecorderOptions options,
                             FailureState *failure) : recorder_(path, std::move(options), failure) {
    write(recordingMetadata(metadata), RecordType::Metadata);
}
void ArchiveWriter::write(QJsonObject body, RecordType type) {
    if (closed_ || !recorder_.append({canonical(body),type}))
        throw std::runtime_error("Audit recorder unavailable/overflow");
}
namespace {
QString commandResult(const Input &i, const ProcessingResult &r) {
    if (!i.command_id)
        return "none";
    for (const auto &event : r.transitions)
        if (event.kind == "start_rejected")
            return "rejected";
    return "applied";
}
}
namespace {
// Schema 4 only. Keys are fixed ASCII literals in Qt's compact object order.
// Let Qt encode dynamic strings, floating point, and all financial records.
// Only exact decimal integer strings and booleans bypass the DOM.
void scalar(QByteArray &out, const QJsonValue &value) {
    const auto array = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    out.append(array.constData() + 1, array.size() - 2);
}
void exact(QByteArray &out, auto value) {
    char digits[32]; // sign + 20 decimal digits + quotes
    digits[0] = '"';
    auto result = std::to_chars(digits + 1, digits + sizeof(digits) - 1, value);
    if (result.ec != std::errc{})
        throw std::overflow_error("Archive integer too wide");
    *result.ptr = '"';
    out.append(digits, result.ptr + 1 - digits);
}
void appendTrade(QByteArray &out, const Trade &t, bool explicitEvidence) {
    out += '{';
    if (explicitEvidence || t.buyer != BuyerEvidence::Unavailable) {
        out += R"("buyer":)";
        scalar(out,wire(buyers,t.buyer));
        out += ',';
    }
    if (t.event_time) {
        out += R"("event_ns":)";
        exact(out,t.event_time->time_since_epoch().count());
        out += ',';
    }
    if (t.id) {
        out += R"("id":)";
        exact(out,*t.id);
        out += ',';
    }
    out += R"("price":)";
    exact(out,t.price.units);
    out += R"(,"quantity_atoms":)";
    exact(out,t.quantity_atoms);
    out += R"(,"time":)";
    exact(out,t.time.time_since_epoch().count());
    out += '}';
}

void appendQuote(QByteArray &out, const LiveQuote &q, bool explicitEvidence) {
    const bool sizes = explicitEvidence || q.bid_size != DisplaySize{} || q.ask_size != DisplaySize{};
    auto size = [&](DisplaySize v) {
        if (auto n = v.atoms()) exact(out,*n);
        else scalar(out,sizeJson(v));
    };
    out += R"({"ask":)";
    exact(out,q.ask.units);
    if (sizes) {
        out += R"(,"ask_atoms":)";
        size(q.ask_size);
    }
    out += R"(,"bid":)";
    exact(out,q.bid.units);
    if (sizes) {
        out += R"(,"bid_atoms":)";
        size(q.bid_size);
    }
    out += R"(,"receipt_ns":)";
    exact(out,q.receipt_ns);
    if (q.source_time) {
        out += R"(,"time":)";
        exact(out,q.source_time->time_since_epoch().count());
    }
    if (q.update_id) {
        out += R"(,"update_id":)";
        exact(out,*q.update_id);
    }
    out += '}';
}

// Common producer path only. Keep all dynamic text and configuration
// behind the same privacy policy and canonical reference encoder.
void appendInput(QByteArray &out, const Input &i) {
    if (i.configuration || !i.reason.empty() || !i.session_id.empty() || i.discarded_batch ||
        (i.kind != K::Trade && i.kind != K::Quote)) {
        out += canonical(inputJson(i));
        return;
    }
    auto field = [&](const char *name, auto n) { out += name; exact(out,n); };
    field(R"({"clock_ns":)",i.clock_ns);
    field(R"(,"command_id":)",i.command_id);
    if (i.dispatch_utc) field(R"(,"dispatch_utc_ns":)",i.dispatch_utc->time_since_epoch().count());
    if (i.receipt_utc) field(R"(,"envelope_sequence":)",i.envelope_sequence);
    if (i.epoch) field(R"(,"epoch":)",i.epoch);
    out += i.kind == K::Trade ? R"(,"kind":"trade")" : R"(,"kind":"quote")";
    if (i.receipt_utc) field(R"(,"observation_index":)",i.observation_index);
    field(R"(,"period":)",i.period);
    if (i.quote) {
        out += R"(,"quote":)";
        appendQuote(out,*i.quote,true);
    }
    field(R"(,"reason":"","receipt_ns":)",i.receipt_ns);
    if (i.receipt_utc) field(R"(,"receipt_utc_ns":)",i.receipt_utc->time_since_epoch().count());
    field(R"(,"sequence":)",i.sequence);
    field(R"(,"session_id":"","time":)",i.time.time_since_epoch().count());
    if (i.trade) {
        out += R"(,"trade":)";
        appendTrade(out,*i.trade,true);
    }
    out += '}';
}
void appendCommit(QByteArray &out, const ProcessorState &s) {
    const auto &c = s.channels;
    const auto &q = s.quote_quality;
    auto integerField = [&](const char *key, auto value) {
        out += key;
        exact(out, value);
    };
    auto flag = [&](const char *key, bool value) {
        out += key;
        out += value ? "true" : "false";
    };
    auto optional = [&](const char *key, auto value) {
        if (value) integerField(key, *value);
    };
    out += '{';
    if (s.analytics) {
        const AnalyticsEvidence e(s);
        out += R"("analytics":{"book":")";
        out += e.book;
        out += R"(","pending":")";
        out += e.pending;
        out += R"(","trades":")";
        out += e.trades;
        out += R"("},)";
    }
    out += R"("channels":{)";
    if (c.ack_ns) integerField(R"("ack_ns":)", *c.ack_ns);
    if (c.ack_ns) out += ',';
    flag(R"("clock_fault":)", c.clock_fault);
    optional(R"(,"connected_ns":)", c.connected_ns);
    optional(R"(,"first_trade_ns":)", c.first_trade_ns);
    optional(R"(,"heartbeat_ns":)", c.heartbeat_ns);
    out += R"(,"quote":)";
    scalar(out, wire(channels, c.quote_status));
    optional(R"(,"quote_ns":)", c.quote_ns);
    flag(R"(,"require_trade":)", c.require_trade);
    flag(R"(,"trade_active":)", c.tradeActive(s.now,s.clock_ns));
    optional(R"(,"trade_ns":)", c.trade_ns);
    if (c.trade_time) integerField(R"(,"trade_time":)", c.trade_time->time_since_epoch().count());
    integerField(R"(},"clock_ns":)", s.clock_ns);
    integerField(R"(,"command_ack":)", s.command_ack);
    flag(R"(,"connected":)", s.connected);
    if (s.depth) {
        out+=R"(,"depth":)";
        out+=canonical(depthCommit(s));
    }
    integerField(R"(,"discarded_batches":)", s.discarded_batches);
    integerField(R"(,"duplicates":)", s.duplicates);
    if (s.ema) {
        out += R"(,"ema":)";
        scalar(out,*s.ema);
    }
    out += R"(,"error":)";
    scalar(out,text(safeReason(s.error)));
    flag(R"(,"failed":)", s.failed);
    out += R"(,"feed_state":)";
    scalar(out,text(s.feed_state));
    if (s.forming) {
        const auto &b = *s.forming;
        out += R"(,"forming":{)";
        if (b.classified) {
            const auto &v = *b.classified;
            integerField(R"("classified":[)", v.buy_atoms);
            integerField(",", v.sell_atoms);
            integerField(",", v.unknown_atoms);
            integerField(",", v.buy_count);
            integerField(",", v.sell_count);
            integerField(",", v.unknown_count);
            out += "],";
        }
        integerField(R"("close":)", b.close.units);
        integerField(R"(,"end":)", b.end.time_since_epoch().count());
        integerField(R"(,"high":)", b.high.units);
        integerField(R"(,"low":)", b.low.units);
        integerField(R"(,"open":)", b.open.units);
        integerField(R"(,"sequence":)", b.sequence);
        integerField(R"(,"start":)", b.start.time_since_epoch().count());
        integerField(R"(,"trade_count":)", b.trade_count);
        integerField(R"(,"volume_atoms":)", b.volume_atoms);
        out += '}';
    }
    integerField(R"(,"gaps":)", s.gaps);
    integerField(R"(,"indicator_period":)", s.indicator_period);
    integerField(R"(,"indicator_resets":)", s.indicator_resets);
    if (s.last) {
        out += R"(,"last":)";
        appendTrade(out,*s.last,false);
    }
    integerField(R"(,"late":)", s.late);
    out += R"(,"paper":)";
    out += canonical(paperJson(s.paper,false));
    out += R"(,"paper_gate":)";
    scalar(out,text(s.paper.blocked_reason));
    out += R"(,"pending_orders":[)";
    bool first = true;
    for (const auto &order : s.paper.pending_orders) {
        if (!first) out += ',';
        out += canonical(orderJson(order,false));
        first = false;
    }
    integerField(R"(],"processed":)", s.processed);
    if (s.quote) {
        out += R"(,"quote":)";
        appendQuote(out,*s.quote,false);
    }
    integerField(R"(,"quote_quality":{"accepted":)", q.accepted);
    flag(R"(,"blocked":)", q.blocked);
    integerField(R"(,"conflicts":)", q.conflicts);
    integerField(R"(,"duplicates":)", q.duplicates);
    integerField(R"(,"epoch":)", q.epoch);
    integerField(R"(,"invalid":)", q.invalid);
    integerField(R"(,"invalid_time":)", q.invalid_time);
    integerField(R"(,"obsolete":)", q.obsolete);
    integerField(R"(,"outdated":)", q.outdated);
    integerField(R"(},"quotes":)", s.quotes);
    integerField(R"(,"reconnects":)", s.reconnects);
    integerField(R"(,"rejected":)", s.rejected);
    if (s.rsi) {
        out += R"(,"rsi":)";
        scalar(out,*s.rsi);
    }
    integerField(R"(,"sealed_through":)", s.sealed_through.time_since_epoch().count());
    if (s.sma) {
        out += R"(,"sma":)";
        scalar(out,*s.sma);
    }
    flag(R"(,"subscribed":)", s.subscribed);
    integerField(R"(,"time":)", s.now.time_since_epoch().count());
    if (s.trade_conflicts) integerField(R"(,"trade_conflicts":)", s.trade_conflicts);
    integerField(R"(,"trades":)", s.trades);
    integerField(R"(,"warmup":)", s.warmup);
    integerField(R"(,"watermark":)", s.watermark.time_since_epoch().count());
    out += '}';
}
}

QByteArray encodeStep(const Input &in, const ProcessingResult &result, const ProcessorState &state,
                      std::optional<std::int64_t> processing_ns) {
    QByteArray out;
    out.reserve(3072);
    out += R"({"command":)";
    scalar(out,commandResult(in,result));
    out += R"(,"commit":)";
    appendCommit(out,state);
    out += R"(,"input":)";
    appendInput(out,in);
    out += R"(,"kind":"step","output":)";
    out += canonical(resultJson(result));
    if (processing_ns) {
        out += R"(,"processing_ns":)";
        exact(out,*processing_ns);
    }
    out += '}';
    return out;
}
void ArchiveWriter::step(const Input &in, const ProcessingResult &result, const ProcessorState &state,
                         std::optional<std::int64_t> processing_ns) {
    if (ended_ || in.sequence != recorder_.progress().admitted + 1 || state.processed != in.sequence)
        throw std::invalid_argument("Non-contiguous processor dispatch");
    if (closed_ || !recorder_.append({encodeStep(in,result,state,processing_ns),RecordType::Step}))
        throw std::runtime_error("Audit recorder unavailable/overflow");
    ended_ = in.kind == K::End;
}
void ArchiveWriter::finish(const ProcessorState &state, const Snapshot *snapshot) {
    const auto failure = snapshot ? snapshot->failure :
        state.failed ? FailureCause::Processing : FailureCause::None;
    const bool success = failure == FailureCause::None && !state.failed;
    const auto admitted = recorder_.progress().admitted;
    if (success && (!ended_ || state.processed != admitted || state.paper.pending ||
                    state.paper.reserved_cash.units || state.paper.reserved_shares))
        throw std::invalid_argument("Unsettled terminal state");
    QJsonObject end{{"kind","terminal"}, {"complete",success}, {"steps",number(admitted)},
                    {"final",stateJson(state)}, {"failure",description(failure)}};
    if (snapshot) {
        const auto &c = snapshot->envelopes;
        end["envelopes"] = QJsonObject{{"offered",number(c.offered)}, {"admitted",number(c.admitted)},
            {"processed",number(c.processed)}, {"rejected",number(c.rejected)},
            {"discarded",number(c.discarded)}, {"failed",number(c.failed)}};
        end["last_command"] = number(snapshot->command_ack);
        end["recorder_rejected"] = number(recorder_.overflows());
        end["settlement"] = snapshot->settlement == Settlement::Unreconciled ? "unreconciled" : "settled";
        QJsonArray receipts;
        for (const auto &o : snapshot->outcomes) {
            if (o.status == CommandStatus::Cancelled || o.status == CommandStatus::Failed)
                receipts.append(QJsonObject{{"id",number(o.id)},
                    {"status",o.status == CommandStatus::Failed ? "failed" : "cancelled"}});
        }
        end["undispatched"] = receipts;
        if (!success) {
            QJsonArray pending;
            for (const auto &o : snapshot->outcomes) {
                const auto status = o.status == CommandStatus::Failed ? "failed" :
                    o.status == CommandStatus::Cancelled ? "cancelled" :
                    o.status == CommandStatus::Rejected ? "rejected" : "applied";
                pending.append(QJsonObject{{"id",number(o.id)},{"status",status}});
            }
            end["outstanding_receipts"] = pending;
        }
    }
    write(end,success ? RecordType::Complete : RecordType::Failed);
    closed_ = true;
    recorder_.close();
}
std::size_t ArchiveWriter::highWater() const { return recorder_.highWater(); }
namespace {
struct Difference { std::string message; };
std::string evidence(const QJsonValue &v) {
    if (v.isUndefined())
        return "missing";
    if (v.isBool())
        return v.toBool() ? "true" : "false";
    if (v.isDouble())
        return QString::number(v.toDouble(),'g',17).toStdString();
    if (v.isString()) {
        static const QRegularExpression numeric("^-?[0-9]{1,20}\\z");
        if (numeric.match(v.toString()).hasMatch())
            return v.toString().toStdString();
    }
    return "sha256/" + digest({{"value",v}}).left(16).toStdString();
}
// Field names come from locally generated state. Never echo arbitrary archive keys or text.
void compare(const std::string &key, QJsonValue recorded, QJsonValue actual) {
    if (recorded == actual)
        return;
    if (key=="commit.depth.bids" || key=="commit.depth.asks") {
        auto a=parseLevels(recorded,DepthBook::maxStored);
        auto b=parseLevels(actual,DepthBook::maxStored);
        for (std::size_t i=0;i<std::min(a.size(),b.size());++i)
            if (a[i]!=b[i]) throw Difference{key+" expected price "+std::to_string(a[i].price.units)+
                " quantity "+std::to_string(a[i].atoms)+" actual price "+std::to_string(b[i].price.units)+
                " quantity "+std::to_string(b[i].atoms)};
    }
    if (recorded.isObject() && actual.isObject()) {
        const auto expected = recorded.toObject(), generated = actual.toObject();
        for (auto it = generated.begin(); it != generated.end(); ++it)
            compare(key + "." + it.key().toStdString(), expected[it.key()], it.value());
    } else if (recorded.isArray() && actual.isArray()) {
        const auto expected = recorded.toArray(), generated = actual.toArray();
        for (qsizetype j=0; j<std::min(expected.size(),generated.size()); ++j)
            compare(key + "[" + std::to_string(j) + "]",expected[j],generated[j]);
        compare(key+".length",expected.size(),generated.size());
    }
    throw Difference{key + " expected " + evidence(recorded) + " actual " + evidence(actual)};
}
QString identity(const Archive &a) {
    QUuid id(a.metadata["session"].toString());
    return id.isNull() ? "unknown" : id.toString(QUuid::WithoutBraces);
}
std::string position(const Archive &a, const Input &i) {
    return QString("session %1 segment %2 record %3 dispatch %4 %5 UTC ns %6 ")
        .arg(identity(a)).arg(a.segment).arg(a.record).arg(i.sequence)
        .arg(wire(kinds,i.kind).toString()).arg(i.time.time_since_epoch().count()).toStdString();
}
}
ReviewResult decisionReplay(const Archive &archive, double speed, std::atomic<bool> *stop,
                            const std::function<void(const ProcessorState &)> &progress) {
    ReviewResult result;
    std::string where;
    auto start = std::chrono::steady_clock::now();
    TimingSeries timings;
    try {
        if (!std::isfinite(speed) || speed < 0 || speed > 10000)
            throw std::invalid_argument("Replay speed outside 0..10000");
        const bool legacy = archive.metadata["schema"] == 3;
        const auto symbol = string(archive.metadata, "symbol");
        const auto provider = archive.metadata.value("provider").toString();
        LiveProcessor processor(symbol, provider == "binance" || (provider.isEmpty() && symbol == "BTCUSDT")
                                            ? Provider::Binance : Provider::Finnhub,
                                legacy || archive.metadata["policies"] == r4Policies()
                                    ? PaperPolicy::R4 : PaperPolicy::R5,
                                archive.metadata["policies"] == policies() || archive.metadata.contains("depth_limit") ? MarketPolicy::E2 :
                                archive.metadata["policies"] == e1Policies() ? MarketPolicy::E1 : MarketPolicy::R3D,
                                DepthConfig{archive.metadata.contains("depth_limit"),archive.metadata["depth_limit"].toInt(1000)});
        std::optional<std::int64_t> origin;
        visitSteps(archive, [&](const QJsonObject &step, const Archive &location) {
            auto input = inputFromJson(step.value("input").toObject());
            where = position(location,input);
            if (input.depth) where+="epoch "+std::to_string(input.epoch)+" generation "+
                std::to_string(input.depth->request.generation)+" update "+std::to_string(input.depth->last)+" ";
            if (!origin)
                origin = input.clock_ns;
            if (speed > 0) {
                const auto due = std::chrono::duration<double>(std::chrono::nanoseconds(input.clock_ns - *origin)) / speed;
                while (std::chrono::steady_clock::now() - start < due) {
                    if (stop && stop->load())
                        throw Difference{"cancelled"};
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            auto before = std::chrono::steady_clock::now();
            auto output = processor.apply(input);
            auto after = std::chrono::steady_clock::now();
            timings.add(std::chrono::duration_cast<std::chrono::nanoseconds>(after - before).count());
            compare("output",step["output"],resultJson(output,legacy));
            compare("commit",step["commit"],stateJson(processor.state(),legacy));
            if (!legacy)
                compare("command",step["command"],commandResult(input,output));
            for (const auto &event : output.transitions)
                if (event.execution)
                    ++result.executions;
            ++result.steps;
            if (progress && result.steps % 100 == 0)
                progress(processor.state());
        },stop);
        compare("terminal",archive.terminal["final"],stateJson(processor.state(),legacy));
        result.state = processor.state();
        result.passed = true;
        result.message = legacy ? "Schema 3 current-code comparison passed. Historical semantics unverified."
                                : "Decision replay matches declared policies and checked state";
    } catch (const Difference &e) {
        result.message = where + e.message;
    } catch (...) {
        result.message = where + "Replay could not process input or recording changed";
    }
    if (stop && stop->load()) {
        result.cancelled = true;
        result.passed = false;
        result.message = "Review cancelled";
    }
    result.processing = timings.summary();
    result.elapsed_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}
ReviewResult ledgerAudit(const Archive &archive, std::atomic<bool> *stop) {
    ReviewResult result;
    std::string where;
    auto start = std::chrono::steady_clock::now();
    try {
        std::unique_ptr<PortfolioAccounting> account;
        std::map<OrderId, PaperOrder> orders;
        std::set<ExecutionId> executions;
        std::optional<SessionConfiguration> config;
        std::vector<ExecutionReport> ledger_executions;
        QJsonObject lastCommit;
        visitSteps(archive, [&](const QJsonObject &step, const Archive &location) {
            auto input = inputFromJson(step.value("input").toObject());
            where = position(location,input);
            auto commit = step.value("commit").toObject();
            lastCommit = commit;
            auto paper = commit.value("paper").toObject();
            auto events = step.value("output").toObject().value("events").toArray();
            for (const auto &value : events) {
                auto event = value.toObject();
                auto kind = event.value("kind").toString();
                if (kind == "start") {
                    if (!input.configuration || input.kind != Input::Kind::Start)
                        throw std::runtime_error("Start ledger configuration missing");
                    config = input.configuration;
                    account = std::make_unique<PortfolioAccounting>(config->initial_cash);
                    orders.clear();
                    executions.clear();
                    ledger_executions.clear();
                }
                if (!event.contains("order"))
                    continue;
                if (!account || !config)
                    throw std::runtime_error("Order before account start");
                auto order = orderFromJson(event.value("order").toObject());
                if (kind == "order") {
                    if (orders.size() >= config->maximum_records || orders.contains(order.order.id) || order.order.id != orders.size() + 1)
                        throw std::runtime_error("Duplicate/missing order identity");
                    if (order.order.status == OrderStatus::Accepted) {
                        auto qty = order.order.request.quantity;
                        if (qty <= 0 || qty > config->maximum_order_quantity ||
                            order.order.request.instrument != config->instrument ||
                            order.protection.units <= 0)
                            throw std::runtime_error("Invalid accepted order");
                        auto notional = checkedNotional(qty, order.protection);
                        if (notional.units > config->maximum_order_notional.units)
                            throw std::runtime_error("Accepted notional risk violation");
                        if (order.order.request.side == Side::Buy) {
                            if (order.reserved_cash != checkedAdd(notional, config->execution.flat_fee) ||
                                order.reserved_shares)
                                throw std::runtime_error("Buy reservation mismatch");
                        } else if (order.reserved_cash.units || order.reserved_shares != qty)
                            throw std::runtime_error("Sell reservation mismatch");
                    } else if (order.order.status != OrderStatus::Rejected || order.reserved_cash.units ||
                               order.reserved_shares)
                        throw std::runtime_error("Invalid rejected order transition");
                    orders.emplace(order.order.id, order);
                } else if (kind == "fill" || kind == "expire") {
                    auto old = orders.find(order.order.id);
                    if (old == orders.end() || old->second.order.status != OrderStatus::Accepted ||
                        old->second.order.request != order.order.request || order.reserved_cash.units ||
                        order.reserved_shares)
                        throw std::runtime_error("Invalid terminal order transition/reservation release");
                    if (kind == "fill") {
                        auto e = executionFromJson(event.value("execution").toObject());
                        if (order.order.status != OrderStatus::Filled || e.order_id != order.order.id ||
                            e.quantity != order.order.request.quantity ||
                            e.side != order.order.request.side || e.instrument != config->instrument ||
                            e.fee != config->execution.flat_fee || !executions.insert(e.execution_id).second)
                            throw std::runtime_error("Execution identity/quantity/fee mismatch or duplicate");
                        if (input.kind != Input::Kind::Quote || !input.quote ||
                            input.sequence <= old->second.order.submission_dispatch_sequence ||
                            input.clock_ns >= old->second.expiry_ns ||
                            input.quote->receipt_ns < old->second.submitted_ns ||
                            !freshQuote(*input.quote, input.time, input.clock_ns, config->quote_max_age))
                            throw std::runtime_error("Ineligible recorded execution opportunity");
                        auto expected = e.side == Side::Buy
                                            ? checkedAdd(Money{input.quote->ask.units},
                                                         Money{config->execution.slippage_units})
                                                  .units
                                            : checkedSubtract(Money{input.quote->bid.units},
                                                              Money{config->execution.slippage_units})
                                                  .units;
                        if (e.price.units != expected || e.fill_time != input.time ||
                            (e.side == Side::Buy ? e.price.units > old->second.protection.units
                                                 : e.price.units < old->second.protection.units))
                            throw std::runtime_error("Fill price/protection mismatch");
                        if (checkedNotional(e.quantity, e.price).units > config->maximum_order_notional.units)
                            throw std::runtime_error("Gross execution notional risk violation");
                        if (account->applyFill(e).status != FillApplyStatus::Applied)
                            throw std::runtime_error("Ledger account rejected fill");
                        ++result.executions;
                        ledger_executions.push_back(e);
                    } else if (order.order.status != OrderStatus::Expired)
                        throw std::runtime_error("Invalid expiry status");
                    old->second = order;
                } else
                    throw std::runtime_error("Unknown ledger transition");
            }
            if (account) {
                auto recorded = paper.value("account").toObject();
                for (const auto &v : recorded.value("positions").toArray()) {
                    auto pos = v.toObject();
                    if (pos.contains("mark"))
                        account->updateMark(natural(pos.value("instrument").toObject(), "id"),
                                            Price{integer(pos, "mark")});
                }
                compare("paper.account",recorded,portfolioJson(account->snapshot()));
                Money reserved;
                Quantity shares = 0, pending_buys = 0;
                std::size_t pending = 0;
                for (const auto &[id, p] : orders) {
                    (void)id;
                    if (p.order.status != OrderStatus::Accepted)
                        continue;
                    ++pending;
                    reserved = checkedAdd(reserved, p.reserved_cash);
                    shares += p.reserved_shares;
                    if (p.order.request.side == Side::Buy)
                        pending_buys += p.order.request.quantity;
                }
                if (natural(paper, "orders") != orders.size() || natural(paper, "fills") != executions.size())
                    throw std::runtime_error("Ledger order/fill count mismatch");
                if (reserved.units != integer(paper, "reserved_cash") ||
                    shares != integer(paper, "reserved_shares") || pending != natural(paper, "pending") ||
                    reserved.units > account->cash().units ||
                    shares > account->quantity(config->instrument.id) || pending > config->maximum_pending ||
                    pending_buys + account->quantity(config->instrument.id) > config->maximum_position)
                    throw std::runtime_error("Ledger reservations/position constraints do not reconcile");
            } else if (paper.contains("account"))
                throw std::runtime_error("Unexpected account without start");
            ++result.steps;
        },stop);
        if (archive.steps)
            compare("terminal",archive.terminal["final"],lastCommit);
        if (account) {
            const auto final_paper = archive.terminal.value("final").toObject().value("paper").toObject();
            result.state.paper.account = account->snapshot();
            result.state.paper.id = string(final_paper, "id");
            result.state.paper.state = string(final_paper, "state");
            result.state.paper.orders = orders.size();
            result.state.paper.fills = executions.size();
            result.state.processed = result.steps;
            for (const auto &[id, p] : orders) {
                (void)id;
                result.state.paper.recent_orders.push_back(p);
            }
            if (result.state.paper.recent_orders.size() > 200)
                result.state.paper.recent_orders.erase(result.state.paper.recent_orders.begin(),
                                                       result.state.paper.recent_orders.end() - 200);
            result.state.paper.recent_executions = ledger_executions;
            if (result.state.paper.recent_executions.size() > 200)
                result.state.paper.recent_executions.erase(result.state.paper.recent_executions.begin(),
                                                           result.state.paper.recent_executions.end() - 200);
        }
        result.passed = true;
        result.message =
            "Ledger audit reconciles fills, reservations, cash, holdings, cost, fees and PnL";
    } catch (const Difference &e) {
        result.message = where + e.message;
    } catch (const std::runtime_error &e) {
        result.message = where + e.what();
    } catch (...) {
        result.message = where + "Ledger validation failed or recording changed";
    }
    if (stop && stop->load()) {
        result.cancelled = true;
        result.passed = false;
        result.message = "Audit cancelled";
    }
    result.elapsed_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}
QString replayPerformanceMarkdown(const Archive &archive, const ReviewResult &result) {
    const auto &s = result.processing;
    auto optional = [](std::optional<double> n) {
        return n ? QString::number(*n, 'f', 3) : "insufficient samples";
    };
    static const QRegularExpression hash("^[a-f0-9]{64}\\z");
    auto build = archive.metadata.value("build_id").toString();
    if (!hash.match(build).hasMatch())
        build = "unverified legacy build";
    auto mode = archive.metadata.value("source_mode").toString();
    if (mode != "provider_stream" && mode != "synthetic_demo" && mode != "injected_fixture")
        mode = "unknown";
    return QString("# M3 replay performance\n\nBuild: %1. OS: %2. Architecture: %3. Logical CPUs: "
                   "%4.\n\nSynthetic/provider mode: %5. Steps: %6. Replay elapsed: %7 s. Throughput: %8 "
                   "events/s.\n\n| Core apply metric | Microseconds |\n|---|---:|\n| p50 | %9 |\n| p95 | %10 "
                   "|\n| p99 | %11 |\n| p99.9 | %12 |\n| maximum | %13 |\n\nSamples retained: %14 of %15 "
                   "(100,000-sample ring). p99 requires 1,000 retained samples; p99.9 requires 10,000. This "
                   "measures deterministic core apply separately from archive decoding/comparison; total "
                   "throughput includes review overhead. No network/GUI/disk-write cost or "
                   "exchange-to-application latency is implied. Allocation counts, CPU utilization and RSS "
                   "are not measured by this replay-only report.\n\nValidation: %16\n")
        .arg(build, QSysInfo::prettyProductName(),
             QSysInfo::currentCpuArchitecture())
        .arg(QThread::idealThreadCount())
        .arg(mode)
        .arg(result.steps)
        .arg(result.elapsed_seconds, 0, 'f', 6)
        .arg(result.elapsed_seconds > 0 ? result.steps / result.elapsed_seconds : 0, 0, 'f', 2)
        .arg(s.p50_us, 0, 'f', 3)
        .arg(s.p95_us, 0, 'f', 3)
        .arg(optional(s.p99_us), optional(s.p999_us))
        .arg(s.maximum_us, 0, 'f', 3)
        .arg(s.retained)
        .arg(s.count)
        .arg(text(result.message));
}
}

namespace trading_app_cli::live {
ReviewResult reviewRecording(const std::string &path, double speed, std::atomic<bool> *stop, bool ledgerFirst) {
    ReviewResult result;
    const auto a = recoverArchive(path,stop);
    const bool legacy = a.metadata["schema"] == 3;
    QString verdict;
    switch (a.integrity) {
    case Integrity::Complete: verdict = "Complete, integrity passed"; break;
    case Integrity::Prefix: verdict = "Incomplete prefix"; break;
    case Integrity::KnownLoss: verdict = "Failed, known recording loss"; break;
    case Integrity::Failed: verdict = "Failed session"; break;
    case Integrity::Corrupt: verdict = "Corrupt or missing data"; break;
    case Integrity::Unsupported: verdict = "Unsupported format or semantics"; break;
    case Integrity::Cancelled: verdict = "Cancelled"; break;
    }
    const auto policy = legacy ? (a.metadata["market_data_policy"] == "R3" ?
        "R3 market policy only" : "undeclared historical policies") :
        a.metadata["policies"] == depthPolicies() ? "Binance Spot depth E3-1 / market E1 / analytics E2-1" :
        a.metadata["policies"] == policies() ?
        "normalized-2 / dispatch-1 / strategy R5 / paper-2 full fills, unlimited liquidity / accounting R1B / market E1 / analytics E2-1" :
        a.metadata["policies"] == e1Policies() ?
        "normalized-2 / dispatch-1 / strategy R5 / paper-2 full fills, unlimited liquidity / accounting R1B / market E1" :
        a.metadata["policies"] == r5Policies() ?
        "normalized-1 / dispatch-1 / strategy R5 / paper-2 full fills, unlimited liquidity / accounting R1B / market R3D" :
        a.metadata["policies"] == r4Policies() ?
        "normalized-1 / dispatch-1 / strategy R1A / paper-1 / accounting R1B / market R3D" : "unknown";
    auto report = QString("Session %1 · schema %2 · %3\n\n%4 · sealed segments %5 · verified inputs %6\n\n"
                          "Transport gaps %7 · discarded batches %8 · market tape completeness unverified.\n\n")
        .arg(identity(a)).arg(a.metadata["schema"].toInt(-1)).arg(policy,verdict)
        .arg(a.segments).arg(a.steps).arg(a.gaps).arg(a.discarded_batches);
    if (!a.complete()) {
        result.cancelled = a.integrity == Integrity::Cancelled;
        result.message = (verdict + " · " + text(a.reason)).toStdString();
        result.steps = a.steps;
        result.report = (report + QString("Read-only recovery through segment %1 dispatch %2. "
            "Stopped at segment %3 record %4. The remaining history is unverified. "
            "Decision replay and ledger audit not run. No authority or resume.")
            .arg(a.last_segment).arg(a.steps).arg(a.segment).arg(a.record)).toStdString();
        return result;
    }
    ReviewResult replay, ledger;
    if (ledgerFirst)
        ledger = ledgerAudit(a,stop);
    replay = decisionReplay(a,ledgerFirst ? 0 : speed,stop);
    if (!ledgerFirst)
        ledger = ledgerAudit(a,stop);
    result = replay;
    result.cancelled = replay.cancelled || ledger.cancelled;
    result.passed = replay.passed && ledger.passed && !result.cancelled;
    result.authoritative = result.passed && !legacy;
    result.message = result.cancelled ? "Review cancelled" :
        !replay.passed ? "Decision divergence · " + replay.message :
        !ledger.passed ? "Ledger reconciliation failed · " + ledger.message :
        legacy ? "Current-code comparison passed. Historical verification unavailable." :
        "Complete recording verified under declared policies";
    result.report = (report + "Recovery not required.\n\nDecision replay · " + text(replay.message) +
        "\n\nLedger · " + text(ledger.message) + "\n\n" + replayPerformanceMarkdown(a,replay)).toStdString();
    return result;
}
}
