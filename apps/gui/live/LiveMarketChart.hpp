#pragma once
#include "CandleChart.hpp"
#include "marketdata/live/LiveTypes.hpp"
#include <QWidget>

namespace trading_app_desktop {
class LiveMarketChart final : public QWidget {
  public:
    explicit LiveMarketChart(QWidget *parent = nullptr);
    void select(int panel, int overlay);
    void setClassified(bool enabled);
    void setSnapshot(const trading_app_cli::live::Snapshot &snapshot);
    void resetZoom();
    void follow();
    QString inspectionAt(double x) const;
    double center(trading_app_cli::EventTime t) const;
    int visibleCount() const { return view_.count; }

  protected:
    void paintEvent(QPaintEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;

  private:
    using Time = trading_app_cli::EventTime;
    using Bar = trading_app_cli::live::Bar;
    struct Layout { QRectF price,volume,flow,plot; };
    Layout layoutForChart() const;
    const Bar *find(Time) const;
    QString details(const Bar &) const;
    QString summary(const Bar &) const;
    struct Sample {
        Time minute;
        double value;
        bool partial;
        std::uint64_t segment;
    };
    void project();
    void projectPanel();
    void inspect();
    void drawPanel(QPainter &, const QRectF &) const;
    void drawHeader(QPainter &, const Layout &, Time) const;
    void drawMarket(QPainter &, const Layout &) const;
    void drawAxes(QPainter &, const Layout &) const;
    chart::Viewport view_;
    chart::Scale scale_;
    std::vector<Sample> samples_;
    double panelPeak_{};
    QString header_,detail_;
    void resizeEvent(QResizeEvent *) override;
    std::vector<Bar> bars_;
    std::vector<trading_app_cli::live::QuotePoint> quotes_;
    std::vector<std::pair<Time,double>> overlayPoints_;
    std::optional<trading_app_cli::live::Trade> last_;
    std::optional<double> sma_,ema_;
    std::optional<Time> pinned_,pending_;
    Time latest_{},dragTime_{};
    QPointF hover_{-1,-1};
    double dragX_{};
    std::int64_t peak_{};
    int panel_{}, overlay_{}, decimals_{2};
    bool classified_{}, btc_{}, stale_{}, synthetic_{};
    QString symbol_, unit_, session_;
};
} // namespace trading_app_desktop
