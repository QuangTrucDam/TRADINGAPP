#pragma once
#include "marketdata/live/LiveTypes.hpp"
#include <QColor>
#include <QString>

namespace trading_app_desktop::market {
using trading_app_cli::live::AggressorSide;
inline QColor color(AggressorSide side) {
    switch (side) {
    case AggressorSide::Buy: return QColor("#46ce99");
    case AggressorSide::Sell: return QColor("#ff777c");
    default: return QColor("#a5afbe");
    }
}
inline QString direction(trading_app_cli::live::BuyerEvidence evidence) {
    using trading_app_cli::live::BuyerEvidence;
    switch (evidence) {
    case BuyerEvidence::Maker: return "Sell";
    case BuyerEvidence::Taker: return "Buy";
    case BuyerEvidence::Missing: return "Unknown · m missing";
    case BuyerEvidence::Invalid: return "Unknown · m invalid";
    default: return "Unknown · unavailable";
    }
}
inline QString quantity(std::int64_t atoms) {
    constexpr auto scale = trading_app_cli::live::quantity_scale;
    return QString("%1.%2").arg(atoms / scale).arg(atoms % scale, 8, 10, QChar('0'));
}
inline QString size(trading_app_cli::live::DisplaySize value) {
    using Status = trading_app_cli::live::DisplaySize::Status;
    switch (value.status()) {
    case Status::Available: return quantity(*value.atoms());
    case Status::Missing: return "— missing";
    case Status::Invalid: return "— invalid";
    default: return "— unavailable";
    }
}
}

namespace trading_app_desktop::market {
inline QString analyticalPrice(std::optional<long double> atoms) {
    return atoms ? QString::number(double(*atoms / trading_app_cli::usd_scale),'f',6) : QString("—");
}
inline QString amount(std::optional<trading_app_cli::live::Wide> atoms) {
    return atoms ? QString::number(double(*atoms)/trading_app_cli::live::quantity_scale,'f',8) : QString("—");
}
}
