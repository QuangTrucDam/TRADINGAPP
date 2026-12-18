#include "DepthAnalytics.hpp"
#include <algorithm>
namespace trading_app_cli::live {
DepthView project(const DepthBook &book,const DepthStatus &s,std::size_t n,std::int64_t now) {
    if (!n || n>100) throw std::invalid_argument("Depth projection outside 1..100");
    DepthView v;
    v.status=s;
    v.bid=book.coverage(true);
    v.ask=book.coverage(false);
    if (!s.fresh(now) || !v.bid.reliable || !v.ask.reliable) return v;
    for (bool bid:{true,false}) {
        auto &side=bid ? v.bids : v.asks;
        const auto count=std::min(n,book.coverage(bid).reliable);
        side.reserve(count);
        WeightedPrice total;
        for (auto [p,q]:book.levels(bid)) {
            total.insert({product(p,q),q});
            side.push_back({{{p},q},total.quantity,total.numerator});
            if (side.size()==count) break;
        }
    }
    return v;
}
DepthMetrics metrics(const DepthView &v,std::size_t n,std::int64_t now) {
    DepthMetrics m;
    if (!v.valid(now) || !n) return m;
    auto &b=v.bids[std::min(n,v.bids.size())-1], &a=v.asks[std::min(n,v.asks.size())-1];
    m.bids=b.cumulative;
    m.asks=a.cumulative;
    if (std::min(v.bids.size(),v.asks.size())<n) return m;
    m.complete=true;
    m.bid={b.notional,m.bids};
    m.ask={a.notional,m.asks};
    m.obi=static_cast<long double>(m.bids-m.asks)/addWide(m.bids,m.asks);
    m.bid_share=static_cast<long double>(v.bids.front().level.atoms)/m.bids;
    m.ask_share=static_cast<long double>(v.asks.front().level.atoms)/m.asks;
    return m;
}
std::optional<DepthBand> band(const DepthBook &book,const DepthStatus &s,int bps,std::int64_t now) {
    if (!s.fresh(now) || bps<0 || bps>10000 ||
        !book.coverage(true).reliable || !book.coverage(false).reliable) return {};
    DepthBand r;
    Wide twice=Wide(book.levels(true).begin()->first)+book.levels(false).begin()->first;
    for (bool bid:{true,false}) {
        Wide bound=twice*(bid?10000-bps:10000+bps);
        auto inside=[&](Wide p){ return bid ? p*20000>=bound : p*20000<=bound; };
        auto c=book.coverage(bid);
        (bid?r.bid_complete:r.ask_complete)=!inside(c.boundary) || Wide(c.boundary)*20000==bound;
        auto &sum=bid?r.bids:r.asks;
        for (auto [p,q]:book.levels(bid)) {
            if (!c.reliable || !inside(p)) break;
            --c.reliable;
            sum=addWide(sum,q);
        }
    }
    return r;
}
namespace {
template<class Range>
DepthEstimate walk(const Range &rows,std::size_t n,const DepthStatus &s,bool valid,
                   bool buy,std::int64_t atoms) {
    DepthEstimate x;
    x.epoch=s.epoch;
    x.generation=s.generation;
    x.update=s.local;
    x.requested=x.remaining=atoms;
    x.valid=valid;
    if (atoms<=0) { x.status=EstimateStatus::InvalidQuantity; return x; }
    if (!valid) return x;
    for (const auto &row:rows) {
        if (x.levels==n || !x.remaining) break;
        auto [p,q]=[](const auto &r)->DepthLevel {
            if constexpr (requires { r.level; }) return r.level;
            else return {{r.first},r.second};
        }(row);
        if (!x.levels++) x.reference=p;
        x.worst=p;
        auto take=std::min(q,x.remaining);
        x.notional=addWide(x.notional,product(p.units,take));
        x.remaining-=take;
    }
    x.filled=atoms-x.remaining;
    x.ratio=static_cast<long double>(x.filled)/atoms;
    x.covered=!x.remaining;
    x.status=x.covered ? EstimateStatus::Full : x.filled ? EstimateStatus::Partial : EstimateStatus::Incomplete;
    if (x.filled) {
        auto base=product(x.reference.units,x.filled);
        x.cost=buy ? x.notional-base : base-x.notional;
        x.vwap=static_cast<long double>(x.notional)/x.filled;
        x.slippage=static_cast<long double>(x.cost)/x.filled;
        x.bps=*x.slippage*10000/x.reference.units;
    }
    return x;
}
}
DepthEstimate estimate(const DepthView &v,bool buy,std::int64_t atoms,std::size_t n,std::int64_t now) {
    return walk(buy?v.asks:v.bids,n,v.status,v.valid(now),buy,atoms);
}
DepthEstimate estimate(const DepthBook &book,const DepthStatus &s,bool buy,std::int64_t atoms,std::int64_t now) {
    return walk(book.levels(!buy),book.coverage(!buy).reliable,s,s.fresh(now) &&
                book.coverage(true).reliable && book.coverage(false).reliable,buy,atoms);
}
}
