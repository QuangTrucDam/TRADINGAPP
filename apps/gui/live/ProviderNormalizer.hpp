#pragma once
#include "marketdata/live/LiveTypes.hpp"
#include <QString>
namespace trading_app_cli::live {
DepthEvent decodeDepth(const std::string &, DepthRequest = {}, int http = 0, int retry = 0);
struct DecodeResult {
    std::optional<DepthEvent> depth;
    std::vector<Trade> trades;
    std::vector<LiveQuote> quotes;
    bool quote_unavailable{};
    int http_status{};
    std::optional<LiveQuote> invalid_quote;
    std::vector<std::string> reasons;
    // Wire positions of rejected rows in a Finnhub trade array, in ascending order.
    std::vector<std::size_t> rejected_rows;
    bool heartbeat{}, acknowledgement{};
    bool fatal{}, discarded_batch{};
};
// Parse prices/volumes without silently rounding unsupported precision.
std::int64_t decimalAtoms(const QString &text, int places);
DecodeResult decode(Provider provider, const std::string &symbol, const std::string &raw, EventTime receipt);
} // namespace trading_app_cli::live
