#include "DepthPanel.hpp"
#include "GuiCallback.hpp"
#include "ProviderNormalizer.hpp"
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QToolTip>
#include <QVBoxLayout>
#include <cmath>

namespace trading_app_desktop {
using namespace trading_app_cli::live;
namespace {
const QColor green("#49deb0"), red("#ff858e"), muted("#9db2c9");
QString price(long double p) { return QString::number(double(p/10000),'f',4); }
QString quantity(Wide q) {
    auto t=QString::number(double(q)/1e8,'f',8);
    while (t.endsWith('0') && t.size()-t.indexOf('.')>4) t.chop(1);
    return t;
}
}
class DepthPlot final : public QWidget {
    bool chart_;
    std::shared_ptr<const DepthView> view_;
    std::size_t n_{};
    struct Point { double x; QString text; };
    std::vector<Point> hover_;
  public:
    DepthPlot(bool chart,QWidget *parent) : QWidget(parent),chart_(chart) {
        setMouseTracking(chart);
        setObjectName(chart?"cumulativeDepth":"depthLadder");
        setMinimumWidth(630);
        setMinimumHeight(chart?165:50);
    }
    void display(std::shared_ptr<const DepthView> v,std::size_t n) {
        view_=std::move(v);
        n_=n;
        if (!chart_) setMinimumHeight(30+21*int(n));
        hover_.clear();
        update();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        if (hover_.empty()) return;
        auto distance=[&](auto &p){return std::abs(e->position().x()-p.x);};
        auto it=std::min_element(hover_.begin(),hover_.end(),[&](auto &a,auto &b){return distance(a)<distance(b);});
        QToolTip::showText(e->globalPosition().toPoint(),it->text,this);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#101b28"));
        p.setPen(muted);
        hover_.clear();
        if (!view_) { p.drawText(rect(),Qt::AlignCenter,"Waiting for reliable two-sided depth"); return; }
        auto f=font();
        f.setPixelSize(12);
        p.setFont(f);
        const auto &v=*view_;
        auto last=[&](auto &side)->const DepthRow & {return side[std::min(n_,side.size())-1];};
        const double peak=double(std::max(last(v.bids).cumulative,last(v.asks).cumulative));
        const auto low=last(v.bids).level.price.units, high=last(v.asks).level.price.units;
        const double base=height()-27;
        if (chart_) {
            p.drawText(12,18,"Cumulative BTC");
            p.drawText(12,height()-8,price(low));
            p.drawText(width()-108,height()-8,price(high));
            p.drawText(width()/2-47,height()-8,"Price · USDT");
            for (int i=0;i<4;++i) {
                int y=int(base-(base-34)*i/3);
                p.setPen(QColor("#263749"));
                p.drawLine(65,y,width()-20,y);
                p.setPen(muted);
                p.drawText(8,y+4,QString::number(peak*i/3e8,'g',4));
            }
        } else {
            const QStringList headers{"Σ BTC","Size BTC","Bid USDT","Ask USDT","Size BTC","Σ BTC"};
            for (int i=0;i<6;++i)
                p.drawText(i*width()/6,0,width()/6-10,26,Qt::AlignRight|Qt::AlignVCenter,headers[i]);
            p.setPen(QColor("#36485c"));
            p.drawLine(width()/2,0,width()/2,height());
        }
        for (bool bid:{true,false}) {
            auto &rows=bid?v.bids:v.asks;
            QColor color=bid?green:red,fill=color;
            fill.setAlpha(44);
            p.setPen(color);
            if (chart_) p.drawText(width()/2+(bid?-80:25),19,bid?"BIDS":"ASKS");
            QPointF previous;
            for (std::size_t i=0;i<std::min(n_,rows.size());++i) {
                const auto &r=rows[i];
                auto value=r.level.price.units;
                if (chart_) {
                    auto x=65.+(width()-85.)*(value-low)/(high-low);
                    auto y=base-(base-34)*double(r.cumulative)/peak;
                    if (!i) previous={x,base};
                    p.fillRect(QRectF(previous,QPointF(x,base)).normalized(),fill);
                    p.drawLine(previous,{x,previous.y()});
                    p.drawLine(QPointF(x,previous.y()),QPointF(x,y));
                    previous={x,y};
                    hover_.push_back({x,QString("%1 · %2 USDT\n%3 BTC · cumulative %4 BTC")
                        .arg(bid?"Bid":"Ask",price(value),quantity(r.level.atoms),quantity(r.cumulative))});
                } else {
                    int y=27+int(i)*21;
                    int bar=int((width()/2-2)*double(r.cumulative)/peak);
                    p.fillRect(width()/2+(bid?-bar-1:1),y,bar,20,fill);
                    for (int j=0;j<3;++j) {
                        auto text=j==0?price(value):quantity(j==1?r.level.atoms:r.cumulative);
                        p.setPen(!j ? color : QColor("#d3e2ef"));
                        int col=bid ? 2-j : 3+j;
                        p.drawText(col*width()/6,y,width()/6-10,21,Qt::AlignRight|Qt::AlignVCenter,text);
                    }
                }
            }
        }
    }
};
DepthPanel::DepthPanel(QWidget *parent) : QWidget(parent) {
    setStyleSheet("DepthPanel, QWidget#depthPanel {background:#0b1521;} QLabel {color:#dae6f4; font-size:13px;}"
        "QComboBox,QLineEdit {color:#e4edfa; background:#1b2a3c; padding:5px; border:1px solid #40536a;}"
        "QScrollArea {border:0;}");
    setObjectName("depthPanel");
    auto *layout=new QVBoxLayout(this);
    auto *controls=new QHBoxLayout;
    controls->addWidget(new QLabel("BTCUSDT   /   SPOT   ·   LEVEL 2",this));
    controls->addStretch();
    controls->addWidget(new QLabel("Levels per side",this));
    count_=new QComboBox(this);
    count_->setObjectName("depthCount");
    count_->addItems({"1","5","10","20","50","100"});
    count_->setCurrentIndex(3);
    controls->addWidget(count_);
    layout->addLayout(controls);
    status_=new QLabel(this);
    status_->setObjectName("depthStatus");
    stats_=new QLabel(this);
    for (auto *label:{status_,stats_}) { label->setWordWrap(true); layout->addWidget(label); }
    chart_=new DepthPlot(true,this);
    layout->addWidget(chart_,2);
    auto *scroll=new QScrollArea(this);
    scroll->setWidgetResizable(true);
    ladder_=new DepthPlot(false,scroll);
    scroll->setWidget(ladder_);
    layout->addWidget(scroll,5);
    auto *inspect=new QHBoxLayout;
    inspect->addWidget(new QLabel("Displayed liquidity estimate   ·   read only",this));
    inspect->addStretch();
    direction_=new QComboBox(this);
    direction_->setObjectName("depthDirection");
    direction_->addItems({"BUY","SELL"});
    quantity_=new QLineEdit("2.00",this);
    quantity_->setObjectName("depthQuantity");
    quantity_->setMaxLength(24);
    quantity_->setMaximumWidth(145);
    inspect->addWidget(direction_);
    inspect->addWidget(quantity_);
    inspect->addWidget(new QLabel("BTC",this));
    layout->addLayout(inspect);
    result_=new QLabel(this);
    result_->setObjectName("depthEstimate");
    result_->setWordWrap(true);
    layout->addWidget(result_);
    for (auto *box:{direction_,count_})
        connect(box,&QComboBox::currentIndexChanged,this,guiSlot([this]{refresh();}));
    connect(quantity_,&QLineEdit::textChanged,this,guiSlot([this]{refresh();}));
    refresh();
}
void DepthPanel::showDepth(std::shared_ptr<const DepthView> v,std::int64_t now) {
    view_=std::move(v);
    now_=now;
    refresh();
}
void DepthPanel::refresh() {
    auto n=count_->currentText().toUInt();
    bool valid=view_ && view_->valid(now_);
    for (auto plot:{chart_,ladder_}) plot->display(valid?view_:nullptr,n);
    stats_->clear();
    result_->setText("Estimate unavailable");
    if (!view_) {
        status_->setText("Depth unavailable. Enable Binance Level 2 before connecting.");
        return;
    }
    auto &v=*view_;
    auto &s=v.status;
    status_->setText(QString("%1   ·   ID %2   ·   %3   ·   Known %4 / %5   ·   Recoveries %6   ·   Last fault %7")
        .arg(s.phase==DepthPhase::Live && !valid?"Stale":name(s.phase)).arg(s.local)
        .arg(s.phase==DepthPhase::Live?QString("%1 ms").arg((now_-s.receipt)/1000000):"Waiting")
        .arg(v.bid.known).arg(v.ask.known).arg(s.recoveries).arg(name(s.fault)));
    if (!valid) return;
    auto m=metrics(v,n,now_);
    auto bid=v.bids[0].level.price.units,ask=v.asks[0].level.price.units;
    stats_->setText(QString("Bid %1   /   Ask %2   ·   Spread %3 USDT   ·   OBI %4   ·   %5 / %6 BTC   ·   Visible %7 / %8")
        .arg(price(bid),price(ask),price(ask-bid),m.obi?QString::number(double(*m.obi),'f',4):"— incomplete",
             quantity(m.bids),quantity(m.asks)).arg(std::min<std::size_t>(n,v.bids.size()))
        .arg(std::min<std::size_t>(n,v.asks.size())));
    std::int64_t q{};
    try { q=decimalAtoms(quantity_->text(),8); } catch (const std::exception &) {}
    if (!q) {result_->setText("Enter a positive BTC quantity with up to 8 decimals."); return;}
    auto x=estimate(v,!direction_->currentIndex(),q,n,now_);
    result_->setText(QString("Top %1 only   ·   %2   ·   Fillable %3 BTC   ·   Remaining %4 BTC   ·   %5 levels\n"
        "VWAP %6 USDT/BTC   ·   Notional %7 USDT   ·   Slippage %8 USDT (%9 bps)")
        .arg(n).arg(x.covered?"Covered":"Partial · deeper liquidity unknown",quantity(x.filled),quantity(x.remaining))
        .arg(x.levels).arg(price(*x.vwap)).arg(double(x.notional)/1e12,0,'f',4)
        .arg(double(x.cost)/1e12,0,'f',4).arg(double(*x.bps),0,'f',4));
}
}
