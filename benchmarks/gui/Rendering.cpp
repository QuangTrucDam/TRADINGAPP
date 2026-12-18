#include "Metrics.hpp"
#include "DepthPanel.hpp"
#include "LiveMarketChart.hpp"
#include "LivePipeline.hpp"
#include <QApplication>
#include <QImage>

using namespace trading_app_desktop;
using namespace trading_app_cli::live;
using namespace std::chrono_literals;

QJsonObject rendering(const DepthBook &b, const DepthStatus &s, bool quick) {
    QJsonObject j;
    DepthPanel panel;
    panel.resize(940, 910);
    panel.show();
    LiveMarketChart chart;
    chart.resize(820, 420);
    Snapshot snap;
    snap.symbol = "BTCUSDT";
    snap.analytics.emplace();
    snap.unit = "USDT / BTC";
    for (int k = 0; k < 120; ++k) {
        Bar row;
        row.start = trading_app_cli::EventTime(std::chrono::minutes(k + 1));
        row.end = row.start + 1min;
        row.open = {1000000000 + (k % 7) * 10000};
        row.close = {row.open.units + 10000};
        row.low = {row.open.units - 5000};
        row.high = {row.close.units + 5000};
        row.volume_atoms = 100000000;
        row.classified.emplace();
        row.direction.delta = (k % 5 - 2) * 1000000;
        row.notional = Wide(row.volume_atoms) * row.open.units;
        snap.bars.push_back(row);
    }
    chart.select(1, 1);
    chart.setSnapshot(snap);
    snap.depth = std::make_shared<DepthView>(project(b, s, 100, 0));
    panel.showDepth(snap.depth, 0);
    QApplication::processEvents();
    for (auto key : { "depthLadder", "cumulativeDepth", "combined" }) {
        auto *widget = panel.findChild<QWidget *>(key);
        bench::check(widget || std::string_view(key) == "combined", "missing depth widget");
        auto size = widget ? widget->size() : panel.size();
        QImage canvas(size, QImage::Format_ARGB32_Premultiplied);
        QImage market(chart.size(), QImage::Format_ARGB32_Premultiplied);
        j[key] = bench::measure(quick ? 2 : 120, [&](int) {
            if (widget) widget->render(&canvas);
            else { panel.render(&canvas); chart.render(&market); }
            return canvas.pixel(0, 0);
        });
    }
    j["refresh"] = bench::measure(quick ? 5 : 500, [&](int i) { panel.showDepth(snap.depth, i); return i; });
    return j;
}
