#pragma once
#include "engine/TradingEngine.hpp"
#include <filesystem>
#include <fstream>
namespace trading_app_cli {
class ResultExporter final {
public:
    explicit ResultExporter(std::filesystem::path directory);
    void onClose(const CloseObservation& observation);
    void finish(const RunResult& result);
private:
    std::filesystem::path directory_;
    std::ofstream equity_;
};
void writeSummaryHeader(std::ostream& output);
void writeSummaryRow(std::ostream& output, const RunResult& result);
void printSummary(std::ostream& output, const RunResult& result);
} // namespace trading_app_cli
