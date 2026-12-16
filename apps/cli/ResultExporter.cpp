#include "ResultExporter.hpp"
#include "core/FixedPoint.hpp"
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#ifndef M1_BUILD_ID
#define M1_BUILD_ID "unknown"
#endif
namespace trading_app_cli {
namespace {
std::string quote(const std::string& value) {
    std::string result = "\"";
    for (const char c : value) { if (c == '"') result += '"'; result += c; }
    return result + '"';
}
template<class T> void cell(std::ostream& out, const T& value, bool& first) {
    if (!first) out << ',';
    first = false;
    out << quote(value);
}
void cell(std::ostream& out, std::uint64_t value, bool& first) { cell(out, std::to_string(value), first); }
void cell(std::ostream& out, std::int64_t value, bool& first) { cell(out, std::to_string(value), first); }
std::string money(const std::optional<Money>& value) { return value ? formatMoney(*value) : ""; }
std::string price(const std::optional<Price>& value) { return value ? formatPrice(*value) : ""; }
std::string time(EventTime value) {
    // floor handles negative epoch values without truncating toward zero.
    const auto seconds = std::chrono::floor<std::chrono::seconds>(value);
    const auto days = std::chrono::floor<std::chrono::days>(seconds);
    const std::chrono::year_month_day date{days};
    const std::chrono::hh_mm_ss tod{seconds-days};
    const auto nanos = (value-seconds).count();
    std::ostringstream out; out.imbue(std::locale::classic());
    out << std::setfill('0') << std::setw(4) << int(date.year()) << '-'
        << std::setw(2) << unsigned(date.month()) << '-' << std::setw(2) << unsigned(date.day()) << 'T'
        << std::setw(2) << tod.hours().count() << ':' << std::setw(2) << tod.minutes().count() << ':'
        << std::setw(2) << tod.seconds().count() << '.' << std::setw(9) << nanos << 'Z';
    return out.str();
}
std::string side(Side value) { return value == Side::Buy ? "Buy" : "Sell"; }
std::string status(OrderStatus value) {
    switch (value) {
    case OrderStatus::Submitted: return "Submitted";
    case OrderStatus::Accepted: return "Accepted";
    case OrderStatus::Filled: return "Filled";
    case OrderStatus::Rejected: return "Rejected";
    case OrderStatus::Expired: return "Expired";
    default: throw std::logic_error("Unknown order status");
    }
}
std::string strategy(StrategyKind value) {
    switch (value) {
    case StrategyKind::DoNothing: return "donothing";
    case StrategyKind::Scripted: return "scripted";
    case StrategyKind::Momentum: return "momentum";
    default: throw std::logic_error("Unknown strategy kind");
    }
}
Position position(const PortfolioSnapshot& portfolio, const Instrument& instrument) {
    for (const auto& p : portfolio.positions) if (p.instrument.id == instrument.id) return p;
    return {instrument, 0, {}, std::nullopt};
}
std::ofstream file(const std::filesystem::path& path) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path); out.imbue(std::locale::classic()); return out;
}
void manifest(std::ostream& out, const std::string& key, const std::string& value) {
    out << quote(key) << ',' << quote(value) << '\n';
}
}
ResultExporter::ResultExporter(std::filesystem::path directory) : directory_(std::move(directory)) {
    if (!std::filesystem::create_directory(directory_)) throw std::runtime_error("Run export directory already exists");
    equity_ = file(directory_/"equity.csv");
    equity_ << "time_utc,dispatch_sequence,source_sequence,cash,quantity,acquisition_cost,realized_pnl,unrealized_pnl,equity,total_fees\n";
}
void ResultExporter::onClose(const CloseObservation& observation) {
    const auto& p = observation.portfolio;
    Quantity quantity = 0; Money cost{};
    for (const auto& pos : p.positions) { quantity += pos.quantity; cost = checkedAdd(cost, pos.remaining_acquisition_cost); }
    bool first = true;
    cell(equity_, time(observation.context.processing_time), first);
    cell(equity_, observation.context.dispatch_sequence, first); 
    cell(equity_, observation.source_sequence, first);
    cell(equity_, formatMoney(p.cash), first); 
    cell(equity_, quantity, first); 
    cell(equity_, formatMoney(cost), first);
    cell(equity_, formatMoney(p.realized_pnl), first); 
    cell(equity_, money(p.unrealized_pnl), first);
    cell(equity_, money(p.equity), first); 
    cell(equity_, formatMoney(p.total_fees), first); equity_ << '\n';
}
void ResultExporter::finish(const RunResult& result) {
    if (result.status != RunStatus::Completed) throw std::logic_error("Only completed runs can be exported as successful");
    equity_.close();
    auto orders = file(directory_/"orders.csv");
    orders << "order_id,symbol,strategy_id,submission_time_utc,submission_dispatch_sequence,side,requested_quantity,status,reason\n";
    for (const auto& order : result.orders) {
        bool first = true;
        cell(orders, order.id, first); 
        cell(orders, order.request.instrument.symbol, first);
        cell(orders, order.request.strategy_id, first); 
        cell(orders, time(order.submission_time), first);
        cell(orders, order.submission_dispatch_sequence, first); 
        cell(orders, side(order.request.side), first);
        cell(orders, order.request.quantity, first); 
        cell(orders, status(order.status), first); 
        cell(orders, order.reason, first); orders << '\n';
    }
    orders.close();
    auto executions = file(directory_/"executions.csv");
    executions << "execution_id,order_id,symbol,time_utc,dispatch_sequence,source_sequence,side,quantity,price,fee,status,reason\n";
    for (const auto& observation : result.executions) {
        const auto& report = observation.report; bool first = true;
        cell(executions, report.execution_id, first); 
        cell(executions, report.order_id, first);
        cell(executions, report.instrument.symbol, first); 
        cell(executions, time(report.fill_time), first);
        cell(executions, observation.context.dispatch_sequence, first);
        cell(executions, observation.source_sequence ? std::to_string(*observation.source_sequence) : "", first);
        cell(executions, side(report.side), first); 
        cell(executions, report.quantity, first);
        cell(executions, formatPrice(report.price), first); 
        cell(executions, formatMoney(report.fee), first);
        cell(executions, status(report.status), first); 
        cell(executions, report.reason, first); executions << '\n';
    }
    executions.close();
    auto metadata = file(directory_/"manifest.csv"); metadata << "key,value\n";
    const auto& c = result.configuration; const auto& sim = c.simulation;
    manifest(metadata,"status","Completed"); 
    manifest(metadata,"mode","historical");
    manifest(metadata,"symbol",sim.instrument.symbol); 
    manifest(metadata,"currency","USD");
    manifest(metadata,"initial_cash",formatMoney(sim.initial_cash)); 
    manifest(metadata,"dataset_path",sim.dataset_path);
    manifest(metadata,"dataset_checksum","unknown"); 
    manifest(metadata,"provider","unknown"); 
    manifest(metadata,"build_id",M1_BUILD_ID);
    manifest(metadata,"compiler", __VERSION__);
    manifest(metadata,"input_format","headerless DateTime,Open,High,Low,Close,Volume");
    manifest(metadata,"source_timezone",sim.source_timezone); 
    manifest(metadata,"bar_interval_seconds","60");
    manifest(metadata,"session_coverage",sim.session_coverage); 
    manifest(metadata,"price_adjustment",sim.price_adjustment_assumption);
    manifest(metadata,"strategy",strategy(c.strategy.kind)); 
    manifest(metadata,"strategy_id",c.strategy.strategy_id);
    manifest(metadata,"lookback",std::to_string(c.strategy.lookback));
    manifest(metadata,"buy_quantity",std::to_string(c.strategy.buy_quantity));
    std::string scripted;
    for (const auto& d : c.strategy.decisions) {
        if (!scripted.empty()) scripted += ';';
        scripted += std::to_string(d.completed_bar_index)+":"+(d.side==Side::Buy ? "buy" : "sell")+":"+std::to_string(d.quantity);
    }
    manifest(metadata,"decisions",scripted); 
    manifest(metadata,"flat_fee",formatMoney(sim.execution.flat_fee));
    manifest(metadata,"slippage_units",std::to_string(sim.execution.slippage_units));
    manifest(metadata,"execution_assumption","full next-eligible-open fill; ignores volume/liquidity; absolute slippage");
    manifest(metadata,"end_policy","expire pending; retain holdings at final completed close");
    manifest(metadata,"capital_policy","independent account per instrument; no shared cash");
    manifest(metadata,"equity_export","all completed closes, streamed"); 
    metadata.close();
}
void writeSummaryHeader(std::ostream& out) {
    out << "symbol,strategy,status,initial_cash,final_cash,quantity,acquisition_cost,final_mark,equity,realized_pnl,unrealized_pnl,total_fees,bars,gaps,requests,accepted,request_rejections,execution_attempts,fills,execution_rejections,expired\n";
}
void writeSummaryRow(std::ostream& out, const RunResult& r) {
    const auto& c = r.configuration; const auto& p = r.portfolio;
    const auto pos = position(p,c.simulation.instrument); const auto& s = r.statistics;
    bool first = true;
    cell(out,c.simulation.instrument.symbol,first); 
    cell(out,strategy(c.strategy.kind),first); 
    cell(out,std::string("Completed"),first);
    cell(out,formatMoney(p.initial_cash),first); 
    cell(out,formatMoney(p.cash),first); 
    cell(out,pos.quantity,first);
    cell(out,formatMoney(pos.remaining_acquisition_cost),first); 
    cell(out,price(r.final_mark),first);
    cell(out,money(p.equity),first); 
    cell(out,formatMoney(p.realized_pnl),first); 
    cell(out,money(p.unrealized_pnl),first);
    cell(out,formatMoney(p.total_fees),first); 
    cell(out,s.completed_bars,first); 
    cell(out,s.gaps,first);
    cell(out,s.requests_submitted,first); 
    cell(out,s.requests_accepted,first); 
    cell(out,s.requests_rejected,first);
    cell(out,s.execution_attempts,first); 
    cell(out,s.executions_filled,first); 
    cell(out,s.executions_rejected,first);
    cell(out,s.orders_expired,first); out << '\n';
}
void printSummary(std::ostream& out, const RunResult& r) {
    out << r.configuration.simulation.instrument.symbol << " [" << strategy(r.configuration.strategy.kind) << "]"
        << " initial=" << formatMoney(r.portfolio.initial_cash) << " cash=" << formatMoney(r.portfolio.cash)
        << " equity=" << (r.portfolio.equity ? formatMoney(*r.portfolio.equity) : "unavailable")
        << " realized=" << formatMoney(r.portfolio.realized_pnl) << " fees=" << formatMoney(r.portfolio.total_fees)
        << " bars=" << r.statistics.completed_bars << " fills=" << r.statistics.executions_filled
        << " rejected=" << r.statistics.executions_rejected << " expired=" << r.statistics.orders_expired << '\n';
}
} // namespace trading_app_cli
