#include "Metrics.hpp"
#include "live/SyntheticSession.hpp"
#include "Tape.hpp"
#include "ProviderNormalizer.hpp"
#include "engine/TradingEngine.hpp"
#include "execution/NextBarOpenFillModel.hpp"
#include "marketdata/HistoricalFeed.hpp"
#include "recording/SegmentFormat.hpp"
#include "strategy/StrategyFactory.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QTemporaryDir>
#include <fstream>
#include <random>

namespace r6 {
namespace {
std::uint64_t checksum{};
template<class F> QJsonObject measure(unsigned n,F f) {
    Histogram h;
    const auto cpu=threadCpu();
    const auto initial=alloc;
    const auto start=now();
    for (unsigned i=0;i<n;++i) {
        const auto begin=now();
        checksum+=f(i);
        h.add(now()-begin);
    }
    const auto elapsed=now()-start;
    const auto after=alloc;
    const auto cost=threadCpu()-cpu;
    auto j=h.json();
    j["per_second"]=n*1e9/elapsed;
    j["cpu_ns"]=double(cost);
    j["new_calls"]=double(after.calls-initial.calls);
    j["new_bytes"]=double(after.bytes-initial.bytes);
    return j;
}
BarEvent bar(unsigned index, std::int64_t units) {
    const auto time=base+std::chrono::minutes(index);
    return {{1,"AAPL"},time,time+60s,{units},{units},{units},{units},1,index+1};
}
QJsonObject components(unsigned seed,unsigned count) {
    QJsonObject j;
    j["clock"]=measure(count,[](auto){return 1u;});
    j["A_generate"]=measure(count,[&](auto i){return event(i+1,count,seed).text.size();});
    std::vector<Envelope> tape;
    for (unsigned i=1;i<=count;++i) {
        auto e=event(i,count,seed);
        if (e.kind==Kind::Raw) tape.push_back(std::move(e));
    }
    j["B_equity"]=measure(tape.size(),[&](auto i){
        const auto &e=tape[i];
        const auto d=decode(Provider::Finnhub,"AAPL",e.text,e.receipt_utc);
        check(d.trades.size()+d.quotes.size()==1 && d.reasons.empty(),"equity decode");
        return d.trades.size();
    });
    const auto t=base+1min;
    const auto ms=std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(t.time_since_epoch()).count());
    const auto row=R"({"s":"AAPL","p":200,"v":1,"t":)"+ms+"}";
    const auto batch=R"({"type":"trade","data":[)"+row+","+row+","+row+","+row+"]}";
    j["B_batch4"]=measure(count,[&](auto){
        auto d=decode(Provider::Finnhub,"AAPL",batch,t);
        check(d.trades.size()==4 && d.reasons.empty(),"batch decode");
        return d.trades.size();
    });
    std::vector<std::string> raw;
    for (unsigned i=0;i<count;++i) {
        auto id=std::to_string(i+1);
        raw.push_back(i%2 ? R"({"s":"BTCUSDT","b":"100","a":"102","u":)"+id+"}" :
            R"({"e":"trade","s":"BTCUSDT","p":"101","q":"0.001","T":)"+ms+R"(,"t":)"+id+"}");
    }
    j["B_binance"]=measure(count,[&](auto i){
        const auto d=decode(Provider::Binance,"BTCUSDT",raw[i],t);
        check(d.trades.size()+d.quotes.size()==1 && d.reasons.empty(),"Binance decode");
        return d.trades.size();
    });
    // Corrections and reconnects are deliberately outside the positive-path timing.
    LiveProcessor crypto("BTCUSDT");
    Input in;
    auto apply=[&](Input::Kind kind) {
        in.kind=kind;
        ++in.sequence;
        return crypto.apply(in);
    };
    in.epoch=1;
    in.time=base;
    apply(Input::Kind::Connected);
    in.time=t;
    in.clock_ns=in.receipt_ns=60000000000LL;
    in.trade=decode(Provider::Binance,"BTCUSDT",raw[0],t).trades.at(0);
    apply(Input::Kind::Trade);
    apply(Input::Kind::Trade);
    in.quote=decode(Provider::Binance,"BTCUSDT",raw[1],t).quotes.at(0);
    in.quote->receipt_ns=in.receipt_ns;
    apply(Input::Kind::Quote);
    apply(Input::Kind::Quote);
    apply(Input::Kind::Reject);
    apply(Input::Kind::Gap);
    ++in.epoch;
    apply(Input::Kind::Connected);
    check(crypto.state().duplicates==1 && crypto.state().quote_quality.duplicates==1 &&
          crypto.state().rejected==1 && crypto.state().reconnects==1,"negative cases");
    j["negative_dispatches"]=int(in.sequence);
    LiveEventQueue<Envelope> queue(8192);
    unsigned consumed=0;
    const auto begin=now();
    std::thread consumer([&]{
        Envelope e;
        while (!queue.drained()) if (queue.pop(e)) ++consumed;
    });
    for (auto &e:tape) {
        while (queue.depth()==8192) std::this_thread::yield();
        check(queue.push(std::move(e)),"queue transfer");
    }
    queue.close();
    consumer.join();
    const auto elapsed=now()-begin;
    check(consumed==tape.size(),"queue conservation");
    j["C_eps"]=consumed*1e9/elapsed;
    j["C_count"]=int(consumed);
    j["C_high"]=int(queue.highWater());
    for (int with=0;with<2;++with) {
        LiveBarBuilder builder;
        IndicatorSeries indicator;
        j[with?"E_bar_indicator":"D_bar"]=measure(count,[&](auto i){
            const auto time=base+std::chrono::minutes(i);
            check(builder.add(Trade{time,{2000000},quantity_scale,{}},i+1),"bar add");
            auto bars=builder.advance(time+62s);
            if (with) indicator.add(bars.at(0).close.units/10000.);
            return bars.at(0).sequence;
        });
        if (with) check(indicator.sma==200 && indicator.ema==200 && indicator.rsi==50,"indicator");
    }
    IndicatorSeries series;
    j["indicator"]=measure(count,[&](auto i){series.add(200+(i%2)); return series.count();});
    auto strategy=createStrategy({StrategyKind::VNMomentum,"default",{},20,1,0.1,1e-8},{1,"AAPL"});
    PortfolioSnapshot portfolio;
    PendingOrderView pending;
    j["F_vn20"]=measure(count,[&](auto i){
        return strategy->onBar(bar(i,2000000+i),portfolio,pending).size();
    });
    const QByteArray payload(2500,'x');
    j["sha256_2500"]=measure(count,[&](auto){
        return QCryptographicHash::hash(payload,QCryptographicHash::Sha256).size();
    });
    TimingSeries telemetry;
    std::mt19937 rng(seed);
    j["timing_add"]=measure(100000,[&](auto){telemetry.add(rng()%1000000);return 1u;});
    j["timing_summary"]=measure(20,[&](auto){return telemetry.summary().p95_us>0;});
    return j;
}

// Grow legitimate paper records through a real momentum strategy. No private
// state injection. One live order is sampled before its fill, rejection or expiry.
QJsonObject history(std::string type, unsigned limit) {
    SessionConfiguration c;
    c.realtime_confirmed=true;
    c.strategy={StrategyKind::Momentum,"default",{},1,1};
    if (type=="rejected") c.initial_cash={0};
    c.maximum_records=std::max<std::size_t>(10000,limit);
    LiveSession session(c,"synthetic-paper");
    session.setHealth(true,base,0,1);
    QJsonObject rows;
    unsigned seq=1;
    Histogram submit, fills, expiry, quotes;
    auto quote=[&](EventTime time, Tick ns) {
        session.onQuote({{2000000},{2000000},time,ns,{}},time,ns,++seq);
    };
    for (unsigned i=0;i<=limit;++i) {
        const auto b=bar(i,2000000+(type=="filled" ? i%2 : i));
        const auto time=b.end+2s;
        const Tick ns=(time-base).count();
        session.onTrade(b.close,b.end-1s);
        auto begin=now();
        quote(time-1ms,ns-1000000);
        quotes.add(now()-begin);
        session.onBar(b,time,ns,++seq);
        const auto transitions=session.takeTransitions();
        for (auto &x:transitions) if (x.decision_to_submit_ns) submit.add(*x.decision_to_submit_ns);
        const bool point=i==0 || i==10 || i==100 || i==1000 || i==10000 || i==20000;
        QJsonObject row;
        if (i && type!="rejected") {
            if (point) {
                check(session.snapshot().pending==1,"missing active order");
                row["active_snapshot"]=measure(100,[&](auto){return session.snapshot().pending;});
            }
            if (type=="filled") {
                const auto before=now();
                quote(time+1ms,ns+1000000);
                fills.add(now()-before);
            } else {
                const auto before=now();
                session.onTimer(time+10s,ns+10000000000LL,++seq);
                expiry.add(now()-before);
            }
            session.takeTransitions();
        }
        if (!point) continue;
        auto paper=session.snapshot();
        check(paper.orders==i && !paper.pending && !paper.reserved_cash.units && !paper.reserved_shares &&
              (type=="filled" ? paper.fills : type=="rejected" ? paper.rejected : paper.expired)==i,
              "history outcome");
        row["quote_band"]=quotes.json();
        quotes={};
        if (i) {
            if (expiry.count) row["expiry_band"]=expiry.json();
            expiry={};
            row["submit_band"]=submit.json();
            if (fills.count) row["fill_quote_band"]=fills.json();
            submit={}; fills={};
        }
        const auto at=type=="expired" && i ? time+10s : time+2ms;
        const Tick clock=(at-base).count();
        row["timeout"]=measure(300,[&](auto){session.onTimer(at,clock,++seq);return seq;});
        row["snapshot"]=measure(300,[&](auto){return session.snapshot().orders;});
        row["timer_snapshot"]=measure(300,[&](auto){
            session.onTimer(at,clock,++seq);
            return session.snapshot().orders;
        });
        row["view_copy"]=measure(300,[&](auto){auto copy=paper;return copy.recent_orders.size();});
        ProcessorState projection;
        projection.paper=paper;
        row["state_json"]=measure(50,[&](auto){return segment::encode(stateJson(projection)).size();});
        rows[QString::number(i)]=row;
    }
    return rows;
}
QJsonObject copying(unsigned limit) {
    QJsonObject rows;
    PortfolioAccounting account({100000000});
    account.updateMark(1,{2000000});
    for (unsigned i=0;i<=limit;++i) {
        ExecutionReport x{i+1,i+1,{1,"AAPL"},base+std::chrono::seconds(i),
            i%2 ? Side::Sell : Side::Buy,1,{2000000},{},OrderStatus::Filled,{}};
        if (i==0 || i==10 || i==100 || i==1000 || i==10000) {
            QJsonObject row;
            row["account_copy"]=measure(30,[&](auto){auto next=account;return next.cash().units;});
            row["mark_view"]=measure(300,[&](auto){return account.snapshotAtMark(1,{2000000}).cash.units;});
            row["update_mark"]=measure(300,[&](auto){account.updateMark(1,{2000000});return account.quantity(1);});
            Histogram fill;
            std::uint64_t calls=0,bytes=0;
            for (int k=0;k<30;++k) {
                auto copy=account;
                const auto initial=alloc;
                auto start=now();
                const auto result=copy.applyFill(x);
                fill.add(now()-start);
                calls+=alloc.calls-initial.calls;
                bytes+=alloc.bytes-initial.bytes;
                check(result.status==FillApplyStatus::Applied && copy.equity()==Money{100000000},"fill");
            }
            row["apply_fill"]=fill.json();
            row["calls_per_fill"]=calls/30.;
            row["bytes_per_fill"]=bytes/30.;
            rows[QString::number(i)]=row;
        }
        check(account.applyFill(x).status==FillApplyStatus::Applied,"grow account");
    }
    return rows;
}
QJsonObject syntheticLookup() {
    QJsonObject rows;
    for (unsigned n:{0,10,100,1000,10000,100000}) {
        // Layout stress only. No account, execution or invented live history.
        std::vector<Order> data(n);
        for (auto &order:data) order.status=OrderStatus::Filled;
        QJsonObject row;
        for (unsigned active:{0,1,10,64}) {
            if (n<active) continue;
            for (unsigned i=0;i<active;++i) data[n-1-i].status=OrderStatus::Accepted;
            row[QString::number(active)]=measure(200,[&](auto){
                return PendingOrderView(data).orders().size();
            });
        }
        rows[QString::number(n)]=row;
    }
    return rows;
}
QJsonObject historical(unsigned count) {
    QTemporaryDir dir;
    check(dir.isValid(),"CSV directory");
    const auto path=dir.filePath("AAPL_1min.csv").toStdString();
    std::ofstream csv(path);
    auto date=QDateTime::fromMSecsSinceEpoch(1793613600000,Qt::UTC);
    for (unsigned i=0;i<count;++i)
        csv<<date.addSecs(i*60).toString("yyyy-MM-dd hh:mm:ss").toStdString()<<",200,200,200,200,1\n";
    csv.close();
    check(bool(csv),"CSV write");
    RunConfiguration config;
    config.simulation.instrument={1,"AAPL"};
    config.simulation.initial_cash={100000000};
    config.strategy=script().strategy;
    auto model=std::make_unique<NextBarOpenFillModel>(ExecutionConfiguration{});
    TradingEngine engine(config,std::move(model));
    const auto start=now();
    HistoricalFeed feed(path,{{1,"AAPL"},"UTC"});
    auto result=engine.run(feed);
    auto elapsed=now()-start;
    check(result.statistics.completed_bars==count && result.statistics.executions_filled==2 &&
          result.portfolio.cash.units==100000000 && result.status==RunStatus::Completed,"backtest");
    return {{"bars",int(count)},{"elapsed_ns",double(elapsed)},{"eps",count*1e9/elapsed}};
}
}
QJsonObject micro(unsigned seed, const std::string &suite) {
    static_assert(!std::is_move_constructible_v<CsvReader> && !std::is_move_assignable_v<CsvReader>);
    Histogram test;
    for (int i=1;i<=1000;++i) test.add(i);
    check(test.percentile(.5)==500 && test.percentile(.999)==992 && test.mean==500.5,"histogram");
    QJsonObject j;
#ifdef NDEBUG
    constexpr unsigned size=10000;
#else
    constexpr unsigned size=100;
#endif
    if (suite=="archive") {
        LiveProcessor processor("AAPL");
        const auto tape=syntheticSession(20);
        for (const auto &in:tape) {
            const auto result=processor.apply(in);
            if (in.kind!=Input::Kind::Trade || !processor.state().ema) continue;
            const auto &state=processor.state();
            auto reference=[&] {
                return QJsonObject{{"kind","step"},{"input",inputJson(in)},{"output",resultJson(result)},
                    {"command","none"},{"commit",stateJson(state)},{"processing_ns","12345"}};
            };
            auto body=reference();
            const auto bytes=segment::encode(body);
            constexpr auto count=1000;
            j["input"]=measure(count,[&](auto){return inputJson(in).size();});
            j["result"]=measure(count,[&](auto){return resultJson(result).size();});
            j["state"]=measure(count,[&](auto){return stateJson(state).size();});
            j["compact"]=measure(count,[&](auto){return segment::encode(body).size();});
            const QByteArray previous(64,'0');
            j["frame"]=measure(count,[&](auto i){return segment::frame(bytes,i,previous).bytes.size();});
            check(encodeStep(in,result,state,12345)==bytes,"step differential");
            j["step"]=measure(count,[&](auto){return encodeStep(in,result,state,12345).size();});
            j["bytes"]=int(bytes.size());
            return j;
        }
        throw std::logic_error("missing mature archive fixture");
    }
    if (suite=="orders") {
        for (auto type:{"filled","expired","rejected"}) j[type]=history(type,size*2);
        j["session_bytes"]=int(sizeof(LiveSession));
        return j;
    }
    if (suite=="fills") return copying(size);
    j["components"]=components(seed,size*2);
    for (auto type:{"filled","expired","rejected"}) j[type]=history(type,size);
    j["lookup_layout"]=syntheticLookup();
    j["account"]=copying(size);
    j["L"]=historical(size*5);
    QJsonObject layout;
#define OBJECT(T) layout[#T]=QJsonObject{{"size",int(sizeof(T))},{"alignment",int(alignof(T))}}
    OBJECT(Envelope); OBJECT(Input); OBJECT(Snapshot); OBJECT(PaperOrder); OBJECT(Order);
    OBJECT(PortfolioAccounting); OBJECT(ExecutionReport); OBJECT(Bar); OBJECT(ProcessorState);
#undef OBJECT
    j["layout"]=layout;
    j["checksum"]=double(checksum);
    return j;
}
}
