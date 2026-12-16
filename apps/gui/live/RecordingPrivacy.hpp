#pragma once
#include <QUuid>
#include <algorithm>
#include <string>
#include <string_view>

namespace trading_app_cli::live {
// Reason strings can originate in a provider adapter or an injected stream. Only these
// local categories can cross the diagnostic boundary. Two quote reasons affect health.
inline std::string safeReason(std::string_view value) {
    static constexpr std::string_view allowed[] = {
        "", "other", "Transport failed", "bid/ask permission denied", "bid/ask rate limited",
        "bid/ask unavailable", "user stop", "synthetic stop", "feed ended or disconnected",
        "provider rejected subscription", "invalid decimal", "unsupported precision", "decimal overflow",
        "invalid integer", "invalid number", "number range", "unexpected symbol", "timestamp range",
        "timestamp outside receipt window", "non-positive trade price", "non-positive quantity or price-only update",
        "malformed JSON", "unexpected quote instrument", "invalid quote timestamp", "future quote timestamp",
        "crossed or nonpositive quote", "unexpected subscription response", "unexpected Binance event",
        "unexpected Finnhub event", "trade batch exceeds limit", "invalid trade object",
        "DNS lookup failed", "connection refused", "server closed the connection", "socket timed out",
        "network error", "TLS handshake failed", "proxy authentication required", "WebSocket error",
        "WebSocket disconnected", "WebSocket connection timed out", "heartbeat timed out",
        "UTC clock discontinuity; restart feed", "conflicting_quote", "invalid_quote_timestamp",
        "crossed_or_invalid_quote", "Session already running", "Start configuration missing",
        "Start instrument differs from subscription", "Start needs recent trades and fresh timestamped bid/ask",
        "feed disconnected", "processing failure", "feed integrity lost", "order timeout", "quote stale",
        "fresh account; warm-up uses new bars", "buy price overflows after slippage",
        "quote outside price protection", "gross execution notional limit", "feed, quote or strategy warm-up not ready",
        "invalid instrument/strategy/order", "order quantity limit", "pending order limit",
        "duplicate submission at decision position", "order notional limit", "total position limit",
        "insufficient available cash including fee", "insufficient available holdings",
        "sell proceeds cannot cover fee", "checked risk arithmetic rejected order"};
    if (value.size() <= 96 && std::find(std::begin(allowed),std::end(allowed),value) != std::end(allowed))
        return std::string(value);
    return "other";
}
inline QString paperIdentity(const std::string &value) {
    if (value.empty() || value == "synthetic-paper")
        return QString::fromStdString(value);
    const auto id = QUuid(QString::fromStdString(value));
    return id.isNull() ? "custom" : id.toString(QUuid::WithoutBraces);
}
inline QString strategyIdentity(const std::string &value, const std::string &symbol) {
    if (value == "synthetic-script" || value == "default" || value == "live-" + symbol)
        return QString::fromStdString(value);
    return "custom";
}
}
