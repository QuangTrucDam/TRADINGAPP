#include "GuiCallback.hpp"
#include "LiveMarketChart.hpp"
#include "MarketDisplay.hpp"
#include <QDateTime>
#include <QMouseEvent>
#include <QWheelEvent>

namespace trading_app_desktop {
using namespace trading_app_cli;
namespace {
const QColor muted("#a9b8ca"), grid("#253441");
QString stamp(EventTime t, QString format = "HH:mm") {
    return QDateTime::fromSecsSinceEpoch(std::chrono::duration_cast<std::chrono::seconds>(
        t.time_since_epoch()).count(),Qt::UTC).toString(format);
}
QString percent(std::optional<double> v) {
    return v ? QString::number(*v*100,'f',2)+"%" : "—";
}
}
LiveMarketChart::LiveMarketChart(QWidget *parent) : QWidget(parent) {
    setMinimumSize(320,300);
    setMouseTracking(true);
    setAttribute(Qt::WA_OpaquePaintEvent);
}
void LiveMarketChart::setSnapshot(const live::Snapshot &s) {
    const auto session = QString::fromStdString(s.session);
    if (session != session_ || symbol_ != QString::fromStdString(s.symbol)) pinned_.reset();
    session_ = session;
    symbol_ = QString::fromStdString(s.symbol);
    btc_ = symbol_=="BTCUSDT" || s.unit.ends_with("BTC");
    unit_ = btc_ ? "BTC" : "shares";
    synthetic_ = s.synthetic;
    stale_ = !s.transport_healthy || s.trade_status != live::ChannelStatus::Active || s.channels.clock_fault;
    last_ = s.last;
    sma_ = s.sma;
    ema_ = s.ema;
    // Keep one extra window for manual navigation, independent of indicator retention.
    bars_.assign(s.bars.end()-std::min<std::ptrdiff_t>(s.bars.size(),240),s.bars.end());
    pending_.reset();
    auto append = [&](const live::Bar &b) {
        if (!bars_.empty() && bars_.back().start >= b.start) return;
        if (!pending_) pending_ = b.start;
        bars_.push_back(b);
    };
    for (const auto &b : s.earlier_pending) append(b);
    if (s.forming) append(*s.forming);
    quotes_.clear();
    if (s.analytics) {
        quotes_ = s.analytics->intervals;
        const auto &book = s.analytics->book;
        if (book.started) {
            quotes_.push_back(book.point);
            if (book.status==live::BookStatus::Stale || book.status==live::BookStatus::Disconnected)
                quotes_.back().prices.reset();
        }
    }
    // Once trading starts, only a new candle can advance the shared time axis.
    view_.first.reset();
    latest_ = {};
    if (!bars_.empty()) {
        view_.first = bars_.front().start;
        latest_ = bars_.back().start;
    } else if (!quotes_.empty()) {
        view_.first = quotes_.front().interval.start;
        latest_ = quotes_.back().interval.start;
    }
    if (bars_.empty() || (pinned_ && *pinned_<bars_.front().start)) pinned_.reset();
    project();
}
void LiveMarketChart::select(int panel, int overlay) {
    panel_=panel;
    overlay_=overlay;
    project();
}
void LiveMarketChart::setClassified(bool enabled) { classified_=enabled; update(); }
void LiveMarketChart::resetZoom() { view_.count=45; follow(); }
void LiveMarketChart::follow() { pinned_.reset(); project(); }

void LiveMarketChart::project() {
    // A drag during startup must not pin the chart before it can scroll.
    if (pinned_ && view_.first) {
        const auto earliestEnd = *view_.first + view_.duration * (view_.count - 1);
        if (earliestEnd >= latest_) pinned_.reset();
        else pinned_ = std::max(*pinned_, earliestEnd);
    }
    view_.latest=pinned_.value_or(latest_);
    scale_={};
    peak_=0;
    decimals_=2;
    overlayPoints_.clear();
    auto add = [&](Time t, std::optional<long double> value) {
        if (!value || !std::isfinite(*value) || *value<=0 || *value>INT64_MAX) return;
        overlayPoints_.emplace_back(t,double(*value));
    };
    const auto sealedEnd=pending_ ? std::lower_bound(bars_.begin(),bars_.end(),*pending_,
        [](const Bar &b,Time t){return b.start<t;}) : bars_.end();
    const auto *completed=sealedEnd==bars_.begin() ? nullptr : &*std::prev(sealedEnd);
    for (const auto &b:bars_) {
        if (b.start<view_.begin() || b.start>=view_.end() || !chart::valid(b)) continue;
        scale_.include(double(b.low.units));
        scale_.include(double(b.high.units));
        peak_=std::max(peak_,b.volume_atoms);
        for (auto v:{b.open,b.high,b.low,b.close})
            if (v.units%(usd_scale/100)) decimals_=4;
        if (b.finalized) {
            const auto &t=*b.finalized;
            if (overlay_==1) add(b.end,t.session.atoms());
            if (overlay_==2 && t.ready()) add(b.end,t.rolling.atoms());
        }
        // Only the latest completed SMA/EMA is published. Never backfill older bars.
        if ((overlay_==5 || overlay_==6) && &b==completed) {
            auto value=overlay_==5 ? sma_ : ema_;
            if (value) add(b.end,*value*usd_scale);
        }
    }
    if (overlay_==3 || overlay_==4) {
        for (const auto &q:quotes_) {
            if (!q.prices || q.observed<view_.begin() || q.observed>=view_.end() ||
                q.observed<q.interval.start || q.observed>=q.interval.start+view_.duration) continue;
            add(q.observed,overlay_==3 ? q.prices->mid : q.prices->micro);
        }
    }
    for (const auto &[t,v]:overlayPoints_) scale_.include(v);
    scale_.pad();
    if (scale_.tick(400)<usd_scale/100) decimals_=4;
    projectPanel();
    inspect();
    update();
}

LiveMarketChart::Layout LiveMarketChart::layoutForChart() const {
    QFont f=font();
    f.setPixelSize(12);
    // Reserve room for sub-cent labels so a trade cannot resize the slots.
    const int axis=QFontMetrics(f).horizontalAdvance("STALE 9,999,999.9999")+14;
    const int top=width()<400 ? 135 : width()<550 ? 112 : width()<1020 ? 83 : 58;
    QRectF plot(10,top,std::max(1,width()-axis-10),std::max(1,height()-top-30));
    QRectF price=plot;
    price.setHeight(plot.height()*(panel_ ? .65 : .8));
    QRectF volume(plot.left(),price.bottom(),plot.width(),plot.height()*(panel_ ? .17 : .20));
    return {price,volume,{plot.left(),volume.bottom(),plot.width(),plot.bottom()-volume.bottom()},plot};
}
double LiveMarketChart::center(Time t) const { return view_.center(t,layoutForChart().plot); }
const live::Bar *LiveMarketChart::find(Time t) const {
    const auto i=std::lower_bound(bars_.begin(),bars_.end(),t,[](const auto &b,Time v){return b.start<v;});
    return i!=bars_.end() && i->start==t && chart::valid(*i) ? &*i : nullptr;
}
QString LiveMarketChart::summary(const Bar &b) const {
    auto price=[&](Price v){return chart::price(double(v.units),decimals_);};
    const auto change=b.close.units-b.open.units;
    const QString sign=change>0 ? "+" : "";
    auto qty=market::quantity(b.volume_atoms);
    if (!btc_ && b.volume_atoms%live::quantity_scale==0) qty=qty.section('.',0,0);
    return QString("O %1   H %2   L %3   C %4   %5 (%6%)   Vol %7 %8")
        .arg(price(b.open),price(b.high),price(b.low),price(b.close),
             sign+chart::price(double(change),decimals_),
             b.open.units ? sign+QString::number(100.*change/b.open.units,'f',3) : "—",qty,unit_);
}
QString LiveMarketChart::details(const Bar &b) const {
    QString text=QString("%1 trades").arg(b.trade_count);
    if (!b.classified) return text+"   Classification unavailable";
    const auto &v=*b.classified;
    text+=QString("   Buy %1   Sell %2   Unknown %3   Coverage %4 / %5")
        .arg(market::quantity(v.buy_atoms),market::quantity(v.sell_atoms),market::quantity(v.unknown_atoms),
             percent(b.volumeCoverage()),percent(b.countCoverage()));
    if (b.notional) text+=QString("   Δ %1   CVD %2   Imbalance %3   VWAP %4")
        .arg(market::amount(b.direction.delta),b.finalized ? market::amount(b.finalized->cvd.current) : "—",
             percent(b.direction.volume_imbalance),market::analyticalPrice(b.vwap()));
    return text;
}
QString LiveMarketChart::inspectionAt(double x) const {
    const auto t=view_.at(x,layoutForChart().plot);
    const auto *b=find(t);
    return stamp(t,"yyyy-MM-dd HH:mm 'UTC'")+"  "+(b ? summary(*b)+"\n"+details(*b) : "no data");
}
void LiveMarketChart::wheelEvent(QWheelEvent *e) {
    view_.zoom(e->angleDelta().y()/120);
    project();
    e->accept();
}
void LiveMarketChart::mousePressEvent(QMouseEvent *e) {
    dragX_=e->position().x();
    dragTime_=view_.latest;
}
void LiveMarketChart::mouseMoveEvent(QMouseEvent *e) {
    hover_=e->position();
    if ((e->buttons() & Qt::LeftButton) && !bars_.empty()) {
        const int shift=qRound((hover_.x()-dragX_)/view_.slot(layoutForChart().plot.width()));
        const auto target=std::max(bars_.front().start,dragTime_-view_.duration*shift);
        if (target>=latest_) follow();
        else { pinned_=target; project(); }
    } else { inspect(); update(); }
}
void LiveMarketChart::leaveEvent(QEvent *) { hover_={-1,-1}; inspect(); update(); }
void LiveMarketChart::resizeEvent(QResizeEvent *) { inspect(); }
void LiveMarketChart::inspect() {
    const auto plot=layoutForChart().plot;
    const auto *bar=find(plot.contains(hover_) ? view_.at(hover_.x(),plot) : view_.latest);
    header_=bar ? summary(*bar) : QString{};
    detail_=bar ? details(*bar) : QString{};
}
void LiveMarketChart::projectPanel() {
    using namespace live;
    auto &samples=samples_;
    samples.clear();
    if (!panel_) return;
    samples.reserve(121);
    if (panel_ >= 5) {
        for (const auto &q : quotes_) {
            const auto &i = q.interval;
            if (i.start < view_.begin() || i.start >= view_.end()) continue;
            const auto value = panel_ == 6 ? i.ofi : q.cumulative;
            if (panel_ == 5) {
                if (q.prices && q.prices->obi && q.observed >= i.start)
                    samples.push_back({i.start,double(*q.prices->obi),!i.complete,q.segment});
            } else if (value && (panel_ == 6 || i.eligible)) {
                samples.push_back({i.start,double(*value)/quantity_scale,!i.complete,q.segment});
            }
        }
    } else {
        for (const auto &b : bars_) {
            if (!b.finalized || b.start<view_.begin() || b.start>=view_.end() || !chart::valid(b)) continue;
            const auto &f = b.direction;
            auto value = panel_ == 3 ? f.volume_imbalance : f.count_imbalance;
            if (panel_ == 1 || panel_ == 2) {
                auto atoms = panel_ == 1 ? std::optional<Wide>(f.delta) : b.finalized->cvd.current;
                if (!atoms) continue;
                value = double(*atoms)/quantity_scale;
            }
            if (value) samples.push_back({b.start,*value,panel_ == 2 ? b.finalized->cvd.unknown != 0 :
                                          f.known < b.volume_atoms,0});
        }
    }
    double &peak=panelPeak_;
    peak = panel_>=3 && panel_<=5 ? 1. : 0.;
    for (const auto &s : samples) peak = std::max(peak,std::abs(s.value));
}
void LiveMarketChart::drawPanel(QPainter &p,const QRectF &box) const {
    using namespace live;
    const auto &samples=samples_;
    const double peak=panelPeak_;
    const bool ratio=panel_>=3 && panel_<=5;
    const bool hist=panel_==1 || panel_==6;
    const auto mid = box.center().y();
    p.setPen(QColor("#687f95"));
    p.drawLine(QPointF(box.left(),mid),QPointF(box.right(),mid));
    p.setPen(QColor("#b0c1d4"));
    p.drawText(int(box.right()+8),int(mid)+4,QString("±%1").arg(peak,0,'g',3));
    const QString units = ratio ? "ratio" : unit_;
    if (box.height()>=48) p.drawText(int(box.right()+8),int(box.top()+12),units);
    if (samples.empty()) {
        p.drawText(box,Qt::AlignCenter,"No comparable observations");
        return;
    }
    const auto step = view_.slot(box.width());
    QPointF last;
    const Sample *prior = nullptr;
    for (const auto &s : samples) {
        const QPointF pos(view_.center(s.minute,box),
                          mid-(peak ? s.value/peak : 0)*box.height()*.45);
        const auto color = market::color(s.value > 0 ? AggressorSide::Buy :
                                         s.value < 0 ? AggressorSide::Sell : AggressorSide::Unknown);
        p.setPen(QPen(color,2,s.partial ? Qt::DashLine : Qt::SolidLine));
        if (hist) {
            double w = std::clamp(step*.7,1.,35.);
            auto ink = color;
            if (s.partial) ink.setAlpha(145);
            p.fillRect(QRectF(pos.x()-w/2,std::min(mid,pos.y()),w,std::max(1.,std::abs(mid-pos.y()))),ink);
        } else {
            if (prior && prior->minute+view_.duration==s.minute && prior->segment==s.segment)
                p.drawLine(last,pos);
            p.drawEllipse(pos,2,2);
        }
        last = pos;
        prior = &s;
    }
}

void LiveMarketChart::drawHeader(QPainter &p,const Layout &l,Time t) const {
    const auto *bar=find(t);
    const QString status=pending_ && t>=*pending_ && bar ? "   FORMING" : "";
    const auto title=symbol_+"   "+QString::number(view_.duration.count())+"m   "+
        stamp(t,"MMM dd HH:mm 'UTC'")+status+(synthetic_ ? "   SYNTHETIC" : "");
    QFont f=p.font();
    f.setBold(true);
    p.setFont(f);
    p.setPen(QColor("#deebfa"));
    p.drawText(10,17,title);
    if (!bar) {
        p.setPen(muted);
        p.drawText(10,36,"no data");
        return;
    }
    f.setBold(false);
    p.setFont(f);
    p.setPen(chart::color(*bar).lighter(130));
    QRectF bounds;
    p.drawText(QRectF(10,21,width()-20,45),Qt::TextWordWrap,header_,&bounds);
    f.setPixelSize(11);
    p.setFont(f);
    p.setPen(muted);
    const auto top=bounds.bottom()+2;
    p.drawText(QRectF(10,top,width()-20,l.plot.top()-top),Qt::TextWordWrap,detail_);
}

void LiveMarketChart::drawAxes(QPainter &p,const Layout &l) const {
    const auto &a=l.price;
    const auto right=a.right()+7;
    const auto tick=scale_.tick(a.height());
    bool empty=scale_.high==1 && scale_.low==-1;
    const bool marker=last_ && last_->price.units>0 && double(last_->price.units)>=scale_.low &&
        double(last_->price.units)<=scale_.high;
    const auto mark=marker ? scale_.y(double(last_->price.units),a) : -100.;
    for (double v=std::ceil(scale_.low/tick)*tick; !empty && v<=scale_.high; v+=tick) {
        const double y=scale_.y(v,a);
        p.setPen(grid);
        p.drawLine(QPointF(a.left(),y),QPointF(a.right(),y));
        if (std::abs(y-mark)<19 || y<a.top()+6 || y>a.bottom()-6) continue;
        p.setPen(muted);
        p.drawText(QPointF(right,y+4),chart::price(v,decimals_));
    }
    const auto step=view_.slot(a.width());
    const int stride=std::max(1,int(std::ceil(64/step)));
    const int spacing=stride<=1 ? 1 : stride<=2 ? 2 : 5*((stride+4)/5);
    const auto index=view_.begin().time_since_epoch()/view_.duration;
    for (int i=int((spacing-index%spacing)%spacing); i<view_.count; i+=spacing) {
        const auto t=view_.begin()+i*view_.duration;
        const double x=view_.center(t,a);
        if (x<25) continue;
        p.setPen(grid);
        p.drawLine(QPointF(x,a.top()),QPointF(x,l.plot.bottom()));
        p.setPen(muted);
        p.drawText(QRectF(x-25,l.plot.bottom()+5,50,18),Qt::AlignCenter,stamp(t));
    }
    p.drawText(QPointF(right,l.plot.bottom()+18),"UTC");
    for (double y:{a.bottom(),l.volume.bottom(),l.plot.bottom()}) {
        p.setPen(QColor("#405164"));
        p.drawLine(QPointF(a.left(),y),QPointF(a.right(),y));
    }
    p.drawLine(a.topRight(),l.plot.bottomRight());
    p.setPen(muted);
    const auto top=l.volume.bottom()-l.volume.height()/1.1;
    p.drawText(QPointF(right,top+6),chart::volumeLabel(peak_,btc_)+" "+unit_);
    if (l.volume.height()>85 && peak_>1)
        p.drawText(QPointF(right,(top+l.volume.bottom())*.5+4),chart::volumeLabel(peak_/2,btc_));
    if (classified_ && width()>650) {
        int x=width()-200;
        for (auto side:{live::AggressorSide::Buy,live::AggressorSide::Sell,live::AggressorSide::Unknown}) {
            p.setPen(market::color(side));
            p.drawText(x,17,side==live::AggressorSide::Buy ? "■ Buy" : side==live::AggressorSide::Sell ? "■ Sell" : "■ Unknown");
            x+=55;
        }
        p.setPen(muted);
    }
    p.drawText(QPointF(right,l.volume.bottom()-4),"0");
    if (marker) {
        const auto *b=find(Time{view_.duration*(last_->time.time_since_epoch()/view_.duration)});
        const QColor ink=stale_ || !b ? muted : chart::color(*b);
        p.setPen(QPen(ink,1,Qt::DashLine));
        p.drawLine(QPointF(a.left(),mark),QPointF(a.right(),mark));
        const QRectF label(a.right(),mark-9,width()-a.right(),18);
        p.fillRect(label,ink);
        p.setPen(QColor("#101922"));
        p.drawText(label,Qt::AlignCenter,(stale_ ? "STALE " : "")+chart::price(double(last_->price.units),decimals_));
    }
}

void LiveMarketChart::drawMarket(QPainter &p,const Layout &l) const {
    using namespace live;
    const auto &a=l.price;
    for (const auto &b:bars_) {
        if (b.start<view_.begin() || b.start>=view_.end() || !chart::valid(b)) continue;
        auto candle=chart::geometry(b,view_.center(b.start,a),view_.slot(a.width()),scale_,a);
        candle.draw(p);
        if (!peak_ || b.volume_atoms<=0) continue;
        auto band=[&](std::int64_t amount,QColor ink) {
            p.fillRect(candle.volume(l.volume,double(amount)/double(peak_)),ink);
        };
        if (classified_ && b.classified) {
            // Opaque cumulative rectangles share the same baseline and total.
            band(b.volume_atoms,market::color(AggressorSide::Unknown));
            band(b.volume_atoms-b.classified->unknown_atoms,market::color(AggressorSide::Sell));
            band(b.classified->buy_atoms,market::color(AggressorSide::Buy));
        } else {
            auto ink=classified_ ? QColor("#2d7e8c") : candle.ink;
            if (!classified_) ink.setAlpha(185);
            band(b.volume_atoms,ink);
        }
    }
    const QColor inks[]={Qt::transparent,QColor("#ffd166"),QColor("#b794f6"),QColor("#55aeff"),
                         QColor("#ff96d0"),QColor("#88bcff"),QColor("#ffb067")};
    p.setPen(QPen(inks[overlay_],1.4,overlay_==2 ? Qt::DashLine : Qt::SolidLine));
    QPointF previous;
    Time prior{};
    for (auto [time,value]:overlayPoints_) {
        QPointF point(view_.x(time,a),scale_.y(value,a));
        if (overlay_<=2 && !previous.isNull() && time-prior==view_.duration) p.drawLine(previous,point);
        const double radius=overlay_<=2 ? 1.4 : 3.;
        p.drawEllipse(point,radius,radius);
        previous=point;
        prior=time;
    }
}
void LiveMarketChart::paintEvent(QPaintEvent *) try {
    QPainter p(this);
    p.fillRect(rect(),QColor("#101922"));
    QFont f=font();
    f.setPixelSize(12);
    p.setFont(f);
    p.setPen(muted);
    if (bars_.empty() && quotes_.empty()) {
        p.drawText(rect(),Qt::AlignCenter,"Waiting for observed trades\nFirst partial minute is excluded");
        return;
    }
    const auto l=layoutForChart();
    const bool hover=l.plot.contains(hover_);
    const auto selected=hover ? view_.at(hover_.x(),l.plot) : view_.latest;
    drawAxes(p,l);
    p.setRenderHint(QPainter::Antialiasing);
    if (panel_) drawPanel(p,l.flow);
    drawMarket(p,l);
    if (hover) {
        const double x=view_.center(selected,l.plot),step=view_.slot(l.plot.width());
        p.fillRect(QRectF(x-step/2,l.plot.top(),step,l.plot.height()),QColor(175,206,242,22));
        p.setPen(QPen(QColor("#90a5ba"),1,Qt::DashLine));
        p.drawLine(QPointF(x,l.plot.top()),QPointF(x,l.plot.bottom()));
        p.drawLine(QPointF(l.plot.left(),hover_.y()),QPointF(l.plot.right(),hover_.y()));
    }
    drawHeader(p,l,selected);
} catch (...) {
    reportGuiFailure(__func__);
}
} // namespace trading_app_desktop
