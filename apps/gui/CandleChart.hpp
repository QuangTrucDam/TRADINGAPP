#pragma once
#include "core/Types.hpp"
#include <QPainter>
#include <QLocale>
#include <algorithm>
#include <cmath>
#include <optional>

namespace trading_app_desktop::chart {
using trading_app_cli::EventTime;
using trading_app_cli::usd_scale;
using trading_app_cli::market_volume_scale;

struct Viewport {
    std::chrono::minutes duration{1};
    int count{45};
    static constexpr int padding = 3;
    EventTime latest{};
    std::optional<EventTime> first;
    void zoom(int steps) { count = std::clamp(count - steps * 5, 15, 120); }
    EventTime begin() const {
        const auto rolling = latest - duration * (count - 1);
        return first ? std::max(*first, rolling) : rolling;
    }
    EventTime end() const { return begin() + duration * count; }
    double slot(double width) const { return width / (count + padding); }
    double x(EventTime time, QRectF area) const {
        return area.left() + slot(area.width()) * (std::chrono::duration<double>(time - begin()) / duration);
    }
    double center(EventTime time, QRectF area) const { return x(time,area) + slot(area.width()) / 2; }
    EventTime at(double x, QRectF area) const {
        return begin() + duration * int(std::floor((x-area.left()) / slot(area.width())));
    }
};

struct Scale {
    double low{}, high{};
    void include(double value) {
        if (value <= 0 || !std::isfinite(value)) return;
        low = low ? std::min(low,value) : value;
        high = std::max(high,value);
    }
    void pad() {
        const double range = high-low;
        const double margin = std::max({1.,range*.07,high*.00005-range*.5});
        low -= margin;
        high += margin;
    }
    double y(double value, QRectF area) const {
        return area.bottom() - area.height() * ((value-low)/(high-low));
    }
    double tick(double height) const {
        const double raw = (high-low) / std::clamp(height/65., 5., 7.);
        const double base = std::pow(10., std::floor(std::log10(raw)));
        return std::max(1.,std::round(raw/base*2)*base/2);
    }
};

inline QString price(double atoms, int decimals) {
    return QLocale(QLocale::English,QLocale::UnitedStates).toString(atoms/usd_scale,'f',decimals);
}
inline QString volumeLabel(std::int64_t atoms, bool btc) {
    const double units = double(atoms)/market_volume_scale;
    if (units >= 1000) {
        const bool millions = units >= 1e6;
        return QString::number(units/(millions ? 1e6 : 1e3),'g',4) + (millions ? "M" : "K");
    }
    auto label = QString::number(units,'f',8);
    while (label.endsWith('0') && (!btc || label.size()-label.indexOf('.')>3)) label.chop(1);
    if (label.endsWith('.')) label.chop(1);
    return label;
}
template<class Bar> bool valid(const Bar &b) {
    return b.low.units > 0 && b.low.units <= std::min(b.open.units,b.close.units) &&
           b.high.units >= std::max(b.open.units,b.close.units);
}
template<class Bar> QColor color(const Bar &b) {
    return b.close.units > b.open.units ? QColor("#26A69A") :
           b.close.units < b.open.units ? QColor("#EF5350") : QColor("#a5afbe");
}
struct Candle {
    QRectF body;
    QLineF upper, lower;
    QColor ink;
    QRectF volume(QRectF pane, double fraction) const {
        const double h = pane.height()*fraction/1.1;
        return {body.left(),pane.bottom()-h,body.width(),h};
    }
    void draw(QPainter &p) const {
        p.setPen(QPen(ink,1,Qt::SolidLine,Qt::FlatCap));
        p.drawLine(upper);
        p.drawLine(lower);
        if (body.height() < 1)
            p.drawLine(QPointF(body.left(),body.center().y()),QPointF(body.right(),body.center().y()));
        else p.fillRect(body,ink);
    }
};
template<class Bar> Candle geometry(const Bar &b, double x, double step, Scale scale, QRectF pane) {
    const double top = scale.y(double(std::max(b.open.units,b.close.units)),pane);
    const double bottom = scale.y(double(std::min(b.open.units,b.close.units)),pane);
    return {{x-step*.375,top,step*.75,bottom-top},
            {x,scale.y(double(b.high.units),pane),x,top},
            {x,bottom,x,scale.y(double(b.low.units),pane)},color(b)};
}
} // namespace trading_app_desktop::chart
