#include "CliConfiguration.hpp"
#include "core/FixedPoint.hpp"
#include "core/Validation.hpp"
#include "strategy/StrategyFactory.hpp"
#include <charconv>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <ranges>

namespace trading_app_cli {
namespace {
using Fields = std::map<std::string, std::string>;
std::vector<std::string> split(std::string_view text, char separator) {
    std::vector<std::string> fields;
    for(auto part :text | std::ranges::views::split(separator)){
        fields.emplace_back(part.begin(),part.end());
    }
    return fields;
}
template<class T> T integer(std::string_view value, const std::string& field) {
    T result{};
    const auto parsed = std::from_chars(value.data(), value.data()+value.size(), result);
    if (value.empty() || parsed.ec != std::errc{} || parsed.ptr != value.data()+value.size())
        throw std::invalid_argument("Invalid integer for " + field + ": " + std::string(value));
    return result;
}
std::string get(const Fields& fields, const std::string& key, const std::string& fallback = "") {
    const auto it = fields.find(key);
    return it == fields.end() ? fallback : it->second;
}
std::string required(const Fields& fields, const std::string& key) {
    auto value = get(fields, key);
    if (value.empty()) throw std::invalid_argument("Required option/column: " + key);
    return value;
}
void validateSymbol(const std::string& symbol) {
    if (symbol.empty() || symbol == "." || symbol == "..") throw std::invalid_argument("Invalid symbol");
    for (const char c : symbol)
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
            || c == '.' || c == '-' || c == '_'))
            throw std::invalid_argument("Symbol must contain letters, digits, dot, dash or underscore");
}
std::vector<ScriptedDecision> decisions(const std::string& text) {
    std::vector<ScriptedDecision> result;
    if (text.empty()) return result;
    for (const auto& entry : split(text, ';')) {
        const auto parts = split(entry, ':');
        if (parts.size() != 3) throw std::invalid_argument("Decision syntax is bar:buy|sell:quantity");
        Side side;
        if (parts[1] == "buy") side = Side::Buy;
        else if (parts[1] == "sell") side = Side::Sell;
        else throw std::invalid_argument("Decision side must be buy or sell");
        result.push_back({integer<std::uint64_t>(parts[0], "decision bar"), side,
            integer<Quantity>(parts[2], "decision quantity")});
    }
    return result;
}
RunConfiguration makeRun(const Fields& fields, InstrumentId id, const std::filesystem::path& base) {
    RunConfiguration result;
    auto& simulation = result.simulation;
    auto& strategy = result.strategy;
    const auto mode = get(fields, "mode", "historical");
    if (mode != "historical") 
        throw std::invalid_argument("Only --mode historical is supported in M1");
    
        const auto symbol = required(fields, "symbol"); validateSymbol(symbol);
    simulation.instrument = {id, symbol, Currency::USD, usd_scale, 1};
    const auto path = std::filesystem::path(required(fields, "data"));
    simulation.dataset_path = (path.is_absolute() ? path : base/path).lexically_normal().string();
    simulation.initial_cash = parseMoney(required(fields, "initial-cash"));
    
    if (simulation.initial_cash.units <= 0) 
        throw std::invalid_argument("Initial cash must be positive");
    
        simulation.source_timezone = required(fields, "source-timezone");
    simulation.execution.flat_fee = parseMoney(get(fields, "fee", "0"));
    simulation.execution.slippage_units = integer<std::int64_t>(get(fields, "slippage-units", "0"), "slippage-units");
    
    if (simulation.execution.flat_fee.units < 0 || simulation.execution.slippage_units < 0)
        throw std::invalid_argument("Fee/slippage must be nonnegative");
    
    simulation.session_coverage = get(fields, "session-coverage", "unknown");
    simulation.price_adjustment_assumption = get(fields, "price-adjustment", "unknown");
    const auto kind = get(fields, "strategy", "donothing");
    strategy.strategy_id = kind + ":" + symbol;

    if (kind == "donothing") 
        strategy.kind = StrategyKind::DoNothing;
    else if 
        (kind == "scripted") strategy.kind = StrategyKind::Scripted;
    else if 
        (kind == "momentum") strategy.kind = StrategyKind::Momentum;
    else 
        throw std::invalid_argument("Strategy must be donothing, scripted or momentum");
    
    strategy.lookback = integer<std::size_t>(get(fields, "lookback", "1"), "lookback");
    strategy.buy_quantity = integer<Quantity>(get(fields, "quantity", "1"), "quantity");
    strategy.decisions = decisions(get(fields, "decisions"));
    
    if (strategy.kind == StrategyKind::Scripted && strategy.decisions.empty())
        throw std::invalid_argument("Scripted strategy requires at least one decision");
    if (strategy.kind != StrategyKind::Scripted && !strategy.decisions.empty())
        throw std::invalid_argument("Decisions apply only to scripted strategy");
    
        validateStrategyConfiguration(strategy, simulation.instrument);
    return result;
}
const std::set<std::string> runKeys{"mode", "symbol", "data", "initial-cash", "source-timezone", "strategy",
    "lookback", "quantity", "fee", "slippage-units", "decisions", "session-coverage", "price-adjustment"};
std::string columnKey(std::string name) {
    if (name == "initial_cash") return "initial-cash";
    if (name == "source_timezone") return "source-timezone";
    if (name == "slippage_units") return "slippage-units";
    if (name == "session_coverage") return "session-coverage";
    if (name == "price_adjustment") return "price-adjustment";
    return name;
}
std::vector<RunConfiguration> readRuns(const std::filesystem::path& file) {
    std::ifstream input(file);
    if (!input) throw std::runtime_error("Cannot open runs configuration: " + file.string());
    std::string line;
    if (!std::getline(input, line)) throw std::invalid_argument("Empty runs configuration");
    if (!line.empty() && line.back() == '\r') line.pop_back();
    auto header = split(line, ','); std::set<std::string> seen;
    for (auto& key : header) {
        key = columnKey(key);
        if (!runKeys.contains(key) || !seen.insert(key).second)
            throw std::invalid_argument("Unknown/duplicate runs column: " + key);
    }
    for (const auto& key : {"symbol", "data", "initial-cash", "strategy", "source-timezone"})
        if (!seen.contains(key)) throw std::invalid_argument("Missing runs column: " + std::string(key));
    std::vector<RunConfiguration> runs; std::set<std::string> symbols; std::size_t lineNumber = 1;
    while (std::getline(input, line)) {
        ++lineNumber;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        try {
            if (line.empty() || line.find('"') != std::string::npos)
                throw std::invalid_argument("Blank lines/quoted fields are unsupported in runs CSV");
            const auto values = split(line, ',');
            if (values.size() != header.size()) throw std::invalid_argument("Runs field count mismatch");
            Fields fields;
            for (std::size_t i=0; i<header.size(); ++i) {
                // Empty optional cells use documented defaults; required cells must have content.
                if (!values[i].empty()) fields.emplace(header[i], values[i]);
            }
            if (!fields.contains("strategy")) throw std::invalid_argument("Strategy column must have content");
            auto run = makeRun(fields, checkedNext(static_cast<std::uint64_t>(runs.size())), file.parent_path());
            if (!symbols.insert(run.simulation.instrument.symbol).second)
                throw std::invalid_argument("Duplicate instrument symbol in runs configuration");
            runs.push_back(std::move(run));
        } catch (const std::exception& error) {
            throw std::invalid_argument("Runs CSV line " + std::to_string(lineNumber) + ": " + error.what());
        }
    }
    if (input.bad()) throw std::runtime_error("Error reading runs configuration");
    if (runs.empty()) throw std::invalid_argument("Runs configuration has no instruments");
    return runs;
}
}
CliConfiguration parseCommandLine(int argc, const char* const* argv) {
    CliConfiguration result;
    Fields fields; 
    std::set<std::string> seen;
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        result.help = true;
        return result; 
    }
    for (int i=1; i<argc; ++i) {
        const std::string option = argv[i];
        if (!option.starts_with("--")) 
            throw std::invalid_argument("Expected --option, got " + option);
        const auto key = option.substr(2);
        if (key == "help") 
            throw std::invalid_argument("Use --help alone");
        if (!runKeys.contains(key) && key != "output" && key != "runs" && key != "decision"&& key != "workers")
            throw std::invalid_argument("Unknown option: " + option);
        if (i+1 == argc || std::string_view(argv[i+1]).starts_with("--"))
            throw std::invalid_argument("Missing value for " + option);
        const std::string value = argv[++i];
        if (key == "decision") {
            if (seen.contains("decisions")) 
                throw std::invalid_argument("Do not mix --decision and --decisions");
            
        auto& text = fields["decisions"]; 
        if (!text.empty()) text += ';'; 
        text += value;
        seen.insert("decision");
        } else {
            if (!seen.insert(key).second) 
                throw std::invalid_argument("Duplicate option: " + option);
            if (key == "decisions" && seen.contains("decision")) 
                throw std::invalid_argument("Do not mix decision options");
            fields.emplace(key, value);
        }
    }
    result.workers =integer<std::size_t> (get(fields, "workers", "1"), "workers");

    if(result.workers==0)
        throw std::invalid_argument("Workers must be positive");
    result.output_directory = get(fields, "output", "results");

    if (result.output_directory.empty()) 
        throw std::invalid_argument("Output directory must not be empty");
    if (fields.contains("runs")) {
        for (const auto& key : seen)
            if (key != "runs" && key != "output"&& key != "workers") 
                throw std::invalid_argument("--runs accepts only --output alongside it");
        result.runs = readRuns(required(fields, "runs"));
    } else 
        result.runs.push_back(makeRun(fields, 1, std::filesystem::current_path()));

    return result;
}
void printHelp(std::ostream& output) {
    output << R"(M1 historical trading CLI — independent USD account per instrument

Single instrument:
  trading_cli --symbol SPY --data SPY_1min.csv --source-timezone UTC
              --initial-cash 10000 --strategy momentum --lookback 2 --quantity 10
              --fee 1 --slippage-units 250 --output results_spy

Multiple instruments:
  trading_cli --runs runs.csv --output results_batch

Required single-run options: --symbol, --data, --source-timezone, --initial-cash
Strategy: --strategy donothing|scripted|momentum (default donothing)
Momentum: --lookback positive integer (default 1), --quantity positive integer (default 1)
Scripted: repeat --decision bar:buy|sell:quantity, or --decisions separated by semicolons
Costs: --fee exact nonnegative USD (default 0), --slippage-units integer (default 0)
Metadata: --session-coverage text, --price-adjustment text (default unknown)
Mode: --mode historical only. Output directory defaults to results and must not exist.

Runs CSV requires: symbol,data,initial_cash,strategy,source_timezone
Optional columns: lookback,quantity,fee,slippage_units,decisions,session_coverage,price_adjustment,mode
Header is required; no quoted fields, commas in values or blank rows. Paths may contain spaces.
Dataset paths in CSV resolve relative to the configuration file. Decision separator is semicolon.
CSV dataset filename must be <symbol>_1min.csv. Source timezone is never inferred.

Exports: summary.csv plus per-run orders.csv, executions.csv, equity.csv and manifest.csv.
Equity contains every completed close, streamed to disk. Rejected executions charge no fee.
Exit 0: all runs and exports completed. Exit 1: configuration, run or export failure.
Multiple instruments have separate capital and are not a shared multi-asset portfolio.
)";
}
} // namespace trading_app_cli
