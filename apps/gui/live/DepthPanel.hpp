#pragma once
#include "marketdata/live/DepthAnalytics.hpp"
#include <QWidget>
class QLabel;
class QLineEdit;
class QComboBox;
namespace trading_app_desktop {
class DepthPlot;
class DepthPanel final : public QWidget {
  public:
    explicit DepthPanel(QWidget *parent=nullptr);
    void showDepth(std::shared_ptr<const trading_app_cli::live::DepthView>,std::int64_t now);
  private:
    void refresh();
    std::shared_ptr<const trading_app_cli::live::DepthView> view_;
    std::int64_t now_{};
    QLabel *status_, *stats_, *result_;
    QComboBox *count_, *direction_;
    QLineEdit *quantity_;
    DepthPlot *ladder_, *chart_;
};
}
