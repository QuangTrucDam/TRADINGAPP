#include "LiveProcessor.hpp"
#include <algorithm>
#include <stdexcept>
namespace trading_app_cli::live {
LiveProcessor::LiveProcessor(std::string symbol)
    : LiveProcessor(symbol, symbol == "BTCUSDT" ? Provider::Binance : Provider::Finnhub) {}
LiveProcessor::LiveProcessor(std::string symbol, Provider provider, PaperPolicy policy, MarketPolicy market, DepthConfig depth)
    : symbol_(std::move(symbol)), provider_(provider), policy_(policy), market_(market),
      builder_(std::chrono::seconds(2), market != MarketPolicy::R3D, market == MarketPolicy::E2) {
    depth.validate();
    if (depth.enabled) {
        if (market!=MarketPolicy::E2 || provider!=Provider::Binance || symbol_!="BTCUSDT")
            throw std::invalid_argument("Depth requires Binance BTCUSDT and E2");
        sync_.emplace(depth.limit);
        state_.depth=std::make_shared<DepthView>();
    }
    if (market == MarketPolicy::E2) {
        state_.analytics.emplace();
        state_.analytics->intervals.reserve(120);
    }
}

namespace {
// Equality of IDs alone suppresses repeats. Three dedicated bits preserve
// buyer evidence exactly, the remaining bits diagnose other payload changes.
std::uint64_t signature(const Trade &t) noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t x) {
        h = (h ^ x) * 1099511628211ULL;
        h ^= h >> 32;
    };
    mix(t.time.time_since_epoch().count());
    mix(t.price.units);
    mix(t.quantity_atoms);
    mix(t.event_time.value_or(EventTime{}).time_since_epoch().count());
    return (h << 3) | static_cast<std::uint8_t>(t.buyer);
}
}

bool LiveProcessor::admit(const Trade &t, std::uint64_t sequence) {
    if (!t.id) return builder_.add(t, sequence);
    if (id_order_.size() >= 4000000 && !builder_.sealed(id_order_.front().second))
        throw std::runtime_error("Trade identity window exceeded");
    const auto it = ids_.emplace(*t.id, signature(t)).first;
    try {
        id_order_.emplace_back(*t.id, t.time);
        const bool admitted = builder_.add(t, sequence);
        // Only retire identities after a successful update, never from an open minute.
        while (id_order_.size() > 65536 && builder_.sealed(id_order_.front().second)) {
            ids_.erase(id_order_.front().first);
            id_order_.pop_front();
        }
        return admitted;
    } catch (...) {
        if (!id_order_.empty() && id_order_.back().first == *t.id)
            id_order_.pop_back();
        ids_.erase(it);
        throw;
    }
}
void LiveProcessor::abortSession() {
    state_.depth.reset();
    state_.checkpoint.reset();
    if (sync_) sync_->disconnect();
    state_.failed = true;
    if (state_.analytics) state_.analytics->book.interrupt(BookStatus::Disconnected);
    state_.connected = state_.subscribed = false;
    if (session_) {
        session_->stop("processing failure", true);
        state_.paper = session_->snapshot();
    }
}
void LiveProcessor::invalidate(EventTime now) {
    builder_.invalidate(now);
    if (auto &a = state_.analytics) {
        trades_.reset();
        a->trades = trades_.totals();
        a->last_signed.reset();
        a->book.interrupt(state_.connected ? BookStatus::Waiting : BookStatus::Disconnected);
        state_.pending = {};
    }
    state_.bars.clear();
    state_.tape.clear();
    ++state_.indicator_resets;
    indicators_ = IndicatorSeries(state_.indicator_period);
    state_.forming.reset();
    state_.sma.reset();
    state_.ema.reset();
    state_.rsi.reset();
    state_.warmup = 0;
    state_.quote.reset();
    if (session_)
        session_->setHealth(false, now, state_.clock_ns, state_.processed);
}
void LiveProcessor::collect(ProcessingResult &out) {
    if (session_) {
        auto events = session_->takeTransitions();
        out.transitions.insert(out.transitions.end(), events.begin(), events.end());
        state_.paper = session_->snapshot();
    }
    state_.watermark = builder_.watermark();
    state_.sealed_through = builder_.sealedThrough();
    state_.forming = builder_.forming();
    if (state_.analytics) {
        builder_.inspect(state_.pending);
        state_.analytics->trades = trades_.totals();
    }
    state_.late = builder_.late();
    state_.sma = indicators_.sma;
    state_.ema = indicators_.ema;
    state_.rsi = indicators_.rsi;
    state_.warmup = indicators_.count();
}
// A time jump freezes this feed until the operator starts a new pipeline.
// Legacy and scripted inputs without provenance retain their recorded clock.
bool LiveProcessor::checkClocks(const Input &in) {
    using namespace std::chrono;
    auto consistent = [](std::optional<EventTime> &origin, std::optional<EventTime> utc, std::int64_t ns) {
        if (!utc)
            return true;
        if (ns < 0 || *utc < EventTime{})
            return false;
        const auto candidate = *utc - nanoseconds(ns);
        if (!origin)
            origin = candidate;
        // Bound both sides without adding tolerance to a near-limit time point.
        const auto lo = std::min(*origin, candidate).time_since_epoch().count();
        const auto hi = std::max(*origin, candidate).time_since_epoch().count();
        return static_cast<std::uint64_t>(hi) - static_cast<std::uint64_t>(lo) <= 2000000000ULL;
    };
    return consistent(receipt_origin_, in.receipt_utc, in.receipt_ns) &&
           consistent(dispatch_origin_, in.dispatch_utc, in.clock_ns);
}
EventTime LiveProcessor::eventFrontier(const Input &in) const {
    if (!in.receipt_utc || !receipt_origin_)
        return in.time;
    return *receipt_origin_ + std::chrono::nanoseconds(in.receipt_ns);
}
void LiveProcessor::updateBook(const Input &in, ProcessingResult &out) {
    using namespace std::chrono;
    auto &a = *state_.analytics;
    auto &book = a.book;
    // Dispatch time gates eligibility. Only ordered producer observations
    // can advance the receipt timeline (commands can overtake queued data).
    bool expire = false;
    if (book.point.prices && state_.quote) {
        const auto &q = *state_.quote;
        if (nanoseconds(in.clock_ns - q.receipt_ns) > defaultQuoteAge ||
            (q.source_time && in.time - *q.source_time > defaultQuoteAge)) {
            expire = true;
            // Do not retroactively mark a completed minute partial when
            // the prior quote was still fresh through its right boundary.
            const auto minuteEnd = book.point.interval.start + minutes(1);
            if (minuteEnd - book.point.observed > defaultQuoteAge ||
                (q.source_time && minuteEnd - *q.source_time > defaultQuoteAge)) {
                book.interrupt(BookStatus::Stale);
                expire = false;
            }
        }
    }
    if (!in.command_id && state_.connected && !state_.channels.clock_fault && book.started) {
        if (auto closed = book.advance(eventFrontier(in))) {
            if (a.intervals.size() == 120) a.intervals.erase(a.intervals.begin());
            a.intervals.push_back(*closed);
            out.closed_interval = closed;
        }
    }
    if (expire) book.interrupt(BookStatus::Stale);
}

void LiveProcessor::updateDepth(const Input &in) {
    using K=Input::Kind;
    auto &sync=*sync_;
    const auto prior=sync.status();
    const auto now=in.clock_ns;
    state_.checkpoint.reset();
    const bool stop=in.discarded_batch || in.kind==K::End || in.kind==K::Gap || in.kind==K::Failure || state_.channels.clock_fault;
    if (stop) sync.disconnect();
    else if (in.kind==K::Connected) sync.connect(state_.quote_quality.epoch,now);
    else {
        sync.tick(now);
        if (in.kind==K::Depth)
            sync.receive(in.depth,in.receipt_ns,now,[&](const DepthEvent &e){return depth_.apply(e);});
    }
    const auto &s=sync.status();
    const bool changed=s.local!=prior.local || s.generation!=prior.generation;
    const bool checkpoint=(stop && prior.local) ||
        (changed && s.phase==DepthPhase::Live && ++revisions_%256==0 &&
         in.depth && in.depth->kind==DepthKind::Delta);
    if (checkpoint) {
        auto proof=std::make_shared<DepthCheckpoint>();
        for (bool bid:{true,false}) {
            auto &rows=bid ? proof->bids : proof->asks;
            rows.reserve(depth_.levels(bid).size());
            for (auto [p,q]:depth_.levels(bid)) rows.push_back({{p},q});
        }
        state_.checkpoint=std::move(proof);
    }
    if (stop || s.phase==DepthPhase::Recovering || s.phase==DepthPhase::Failed ||
        in.kind==K::Connected) depth_=DepthBook{};
    if (in.kind==K::Depth || changed || prior.phase!=s.phase || stop ||
        (state_.depth && !state_.depth->bids.empty() && !s.fresh(now)))
        state_.depth=std::make_shared<DepthView>(project(depth_,s,100,now));
}

ProcessingResult LiveProcessor::apply(const Input &in) {
    if (in.sequence != state_.processed + 1 || in.clock_ns < state_.clock_ns || in.time < state_.now)
        throw std::invalid_argument("Non-monotonic processing position/clock");
    if ((in.kind==Input::Kind::Depth)!=bool(in.depth) ||
        (in.depth && (!sync_ || in.depth->request.epoch!=in.epoch)))
        throw std::invalid_argument("Invalid depth input");
    state_.processed = in.sequence;
    state_.clock_ns = in.clock_ns;
    state_.now = in.time;
    if (in.command_id)
        state_.command_ack = std::max(state_.command_ack, in.command_id);
    ProcessingResult out;
    if (state_.failed && in.kind != Input::Kind::End)
        throw std::logic_error("Input after terminal failure");
    auto &quality = state_.quote_quality;
    auto &channels = state_.channels;
    // Control commands are local. Only the producer can advance a stream generation.
    if (in.kind == Input::Kind::Connected &&
        ((in.epoch && in.epoch <= quality.epoch) || (!in.epoch && (tagged_epoch_ || state_.connected)))) {
        out.quality = "obsolete_connection";
        return out;
    }
    if (in.kind == Input::Kind::Quote && (!state_.connected ||
        in.epoch != (tagged_epoch_ ? quality.epoch : 0) || (in.quote && in.quote->receipt_ns < connected_ns_))) {
        ++state_.quotes;
        ++quality.obsolete;
        ++state_.rejected;
        out.quality = "obsolete_quote";
        return out;
    }
    if (in.kind != Input::Kind::Connected && in.epoch && in.epoch != quality.epoch) {
        ++state_.rejected;
        out.quality = "obsolete_epoch";
        return out;
    }
    if (in.depth && (in.depth->request.generation!=sync_->status().generation ||
        (in.depth->request.id && in.depth->request!=pendingDepth()))) {
        out.quality="obsolete_depth";
        state_.checkpoint.reset();
        return out;
    }
    if (!channels.clock_fault && !checkClocks(in)) {
        channels.clock_fault = true;
        if (sync_) updateDepth(in);
        state_.error = "UTC clock discontinuity; restart feed";
        state_.feed_state = "Clock fault";
        state_.subscribed = false;
        invalidate(builder_.watermark());
        if (session_)
            session_->stop(state_.error, true);
    }
    if (channels.clock_fault && in.kind != Input::Kind::End && in.kind != Input::Kind::Failure &&
        in.kind != Input::Kind::Stop && in.kind != Input::Kind::Start && in.kind != Input::Kind::Indicator &&
        in.kind != Input::Kind::Rolling) {
        out.quality = "clock_discontinuity";
        ++state_.rejected;
        collect(out);
        return out;
    }
    if (session_)
        session_->setTradeActive(channels.tradeActive(in.time, in.clock_ns));
    if (state_.analytics) updateBook(in,out);
    switch (in.kind) {
    case Input::Kind::Depth:
        break;
    case Input::Kind::Connected:
        if (quality.epoch)
            ++state_.reconnects;
        tagged_epoch_ = in.epoch != 0;
        quality.epoch = tagged_epoch_ ? in.epoch : quality.epoch + 1;
        connected_ns_ = in.receipt_ns;
        channels = {};
        channels.connected_ns = in.receipt_ns;
        channels.require_trade = true;
        state_.heartbeat.reset();
        state_.last.reset();
        ids_.clear();
        id_order_.clear();
        baseline_.reset();
        quality.blocked = false;
        state_.connected = true;
        state_.subscribed = false;
        state_.feed_state = "Awaiting subscription";
        invalidate(eventFrontier(in));
        break;
    case Input::Kind::Subscribed:
        if (state_.connected) {
            channels.ack_ns = in.receipt_ns;
            // Only the offline scripted source issues an explicit Finnhub subscription.
            if (!tagged_epoch_ && provider_ == Provider::Finnhub)
                channels.require_trade = false;
            state_.subscribed = true;
            state_.feed_state = "Ready / warming up";
            if (session_)
                session_->setHealth(true, in.time, in.clock_ns, in.sequence);
        }
        break;
    case Input::Kind::Heartbeat:
        if (state_.connected) {
            channels.heartbeat_ns = in.receipt_ns;
            state_.heartbeat = in.time;
        }
        break;
    case Input::Kind::Trade: {
        if (!in.trade)
            throw std::invalid_argument("Trade payload missing");
        ++state_.trades;
        const auto &t = *in.trade;
        if (!state_.connected) {
            out.quality = "disconnected";
            break;
        }
        if (t.price.units <= 0 || t.quantity_atoms <= 0 || t.time < EventTime{}) {
            ++state_.rejected;
            out.quality = "invalid_trade";
            break;
        }
        if (t.id) {
            if (const auto prior = ids_.find(*t.id); prior != ids_.end()) {
                ++state_.duplicates;
                const bool conflict = market_ != MarketPolicy::R3D && prior->second != signature(t);
                if (conflict) ++state_.trade_conflicts;
                out.quality = conflict ? "conflicting_trade" : "duplicate";
                break;
            }
        }
        const bool admitted = admit(t, in.sequence);
        if (admitted && state_.analytics) state_.analytics->last_signed = signedVolume(t);
        out.quality = admitted ? "accepted" : "late_or_partial_start";
        // A startup print can evidence the feed, but a sealed late print cannot mark.
        if (!admitted && builder_.sealed(t.time))
            break;
        state_.tape.push(t);
        if (!channels.trade_time || t.time >= *channels.trade_time) {
            if (!channels.first_trade_ns)
                channels.first_trade_ns = in.receipt_ns;
            channels.trade_ns = in.receipt_ns;
            channels.trade_time = t.time;
            if (session_)
                session_->setTradeActive(channels.tradeActive(in.time, in.clock_ns));
        }
        if (!state_.subscribed) {
            state_.subscribed = true;
            state_.feed_state = "Ready / subscription evidenced by trade";
            if (session_)
                session_->setHealth(true, in.time, in.clock_ns, in.sequence);
        }
        if (!state_.last || t.time >= state_.last->time) {
            state_.last = t;
            if (session_)
                session_->onTrade(t.price, t.time);
        }
        break;
    }
    case Input::Kind::Quote: {
        if (!in.quote)
            throw std::invalid_argument("Quote payload missing");
        ++state_.quotes;
        const auto &q = *in.quote;
        const auto decision = classifyQuote(q, baseline_, provider_, in.time, in.clock_ns);
        if (decision == QuoteDecision::Duplicate) {
            ++quality.duplicates;
            out.quality = "duplicate_quote";
            break;
        }
        if (decision == QuoteDecision::Outdated) {
            ++quality.outdated;
            ++state_.rejected;
            out.quality = "out_of_order_quote";
            break;
        }
        if (state_.analytics) {
            auto &book = state_.analytics->book;
            const auto receipt = eventFrontier(in);
            if (!book.started) book.advance(receipt);
            if (decision != QuoteDecision::Accept)
                book.interrupt(BookStatus::Invalid);
            else if (std::chrono::nanoseconds(in.clock_ns - q.receipt_ns) > defaultQuoteAge ||
                     (q.source_time && in.time - *q.source_time > defaultQuoteAge))
                book.interrupt(BookStatus::Stale);
            else
                book.observe(q, receipt);
        }
        if (decision != QuoteDecision::Accept) {
            ++state_.rejected;
            if (decision == QuoteDecision::Conflict) {
                ++quality.conflicts;
                out.quality = "conflicting_quote";
            } else if (decision == QuoteDecision::InvalidTime) {
                ++quality.invalid_time;
                out.quality = "invalid_quote_timestamp";
            } else {
                ++quality.invalid;
                out.quality = "crossed_or_invalid_quote";
            }
            channels.quote_status = in.reason == "bid/ask permission denied" ? ChannelStatus::Denied
                                  : in.reason == "bid/ask rate limited" ? ChannelStatus::Limited
                                  : ChannelStatus::Unavailable;
            quality.blocked = true;
            state_.error = in.reason.empty() ? out.quality : in.reason;
            if (session_)
                session_->blockQuote();
            break;
        }
        channels.quote_ns = q.receipt_ns;
        channels.quote_status = ChannelStatus::Active;
        ++quality.accepted;
        quality.blocked = false;
        baseline_ = q;
        state_.quote = q;
        if (state_.connected && state_.subscribed && session_) {
            session_->setHealth(true, in.time, in.clock_ns, in.sequence);
            session_->onQuote(q, in.time, in.clock_ns, in.sequence);
        }
        break;
    }
    case Input::Kind::Timer:
        if (session_)
            session_->onTimer(in.time, in.clock_ns, in.sequence);
        if (state_.connected) {
            // Reserve history before sealing. Transfer the complete batch without copying it.
            if (state_.forming && state_.bars.capacity() < state_.bars.size() + 4)
                state_.bars.reserve(std::max(state_.bars.size() + 4, state_.bars.size() * 2));
            out.bars = builder_.advance(eventFrontier(in), state_.analytics ? &trades_ : nullptr);
            for (const auto &bar : out.bars) {
                state_.bars.push_back(bar);
                if (state_.bars.size() > 2000)
                    state_.bars.erase(state_.bars.begin());
                indicators_.add(static_cast<double>(bar.close.units) / usd_scale);
                if (session_ && session_->running()) {
                    const auto converted = asStrategyBar(bar, session_->configuration().instrument);
                    if (policy_ == PaperPolicy::R5 || !converted.volume_remainder)
                        session_->onBar(converted, in.time, in.clock_ns, in.sequence);
                    else {
                        ++state_.gaps;
                        session_->setHealth(false, in.time, in.clock_ns, in.sequence);
                        out.quality = "fractional share bar unsupported for whole-share strategy";
                    }
                }
            }
        }
        break;
    case Input::Kind::Reject:
        ++state_.rejected;
        state_.error = in.reason;
        out.quality = "invalid_observation";
        if (in.discarded_batch) {
            ++state_.discarded_batches;
            // Known loss on a live socket. Retain the epoch and book ordering key.
            ++state_.gaps;
            state_.subscribed = false;
            channels.trade_ns.reset();
            channels.first_trade_ns.reset();
            channels.trade_time.reset();
            channels.quote_ns.reset();
            channels.quote_status = ChannelStatus::Awaiting;
            state_.last.reset();
            state_.feed_state = "Batch discarded / awaiting fresh data";
            invalidate(eventFrontier(in));
            out.quality = "discarded_batch";
        }
        break;
    case Input::Kind::Gap:
        ++state_.gaps;
        state_.error = in.reason;
        state_.feed_state = "Recovering / warm-up reset";
        state_.connected = state_.subscribed = false;
        invalidate(eventFrontier(in));
        break;
    case Input::Kind::Start:
        try {
            if (session_ && session_->running())
                throw std::invalid_argument("Session already running");
            if (!in.configuration || in.session_id.empty())
                throw std::invalid_argument("Start configuration missing");
            if (in.configuration->instrument.symbol != symbol_)
                throw std::invalid_argument("Start instrument differs from subscription");
            validateSession(*in.configuration);
            if (!state_.connected || !state_.subscribed || !channels.tradeActive(in.time, in.clock_ns) ||
                quality.blocked || !state_.quote ||
                !freshQuote(*state_.quote, in.time, in.clock_ns, in.configuration->quote_max_age))
                throw std::invalid_argument(
                    "Start needs recent trades and fresh timestamped bid/ask");
            session_ = std::make_unique<LiveSession>(*in.configuration, in.session_id, policy_);
            session_->setHealth(true, in.time, in.clock_ns, in.sequence);
            if (state_.last)
                session_->onTrade(state_.last->price, state_.last->time);
            session_->onQuote(*state_.quote, in.time, in.clock_ns, in.sequence);
        } catch (const std::invalid_argument &e) {
            out.transitions.push_back({"start_rejected", e.what(), {}, {}});
            state_.error = e.what();
        }
        break;
    case Input::Kind::Stop:
        if (session_)
            session_->stop(in.reason.empty() ? "user stop" : in.reason);
        break;
    case Input::Kind::Rolling:
        if (!state_.analytics) throw std::invalid_argument("Rolling command requires E2");
        trades_.configure(in.period);
        break;
    case Input::Kind::Indicator:
        // The chart is a truncated view. Recursive seeds cannot be recovered from it.
        if (state_.indicator_period != in.period) {
            ++state_.indicator_resets;
            indicators_ = IndicatorSeries(in.period);
            state_.indicator_period = in.period;
        }
        break;
    case Input::Kind::Failure:
        state_.failed = true;
        state_.error = in.reason;
        state_.feed_state = "Failed";
        invalidate(in.time);
        if (session_)
            session_->stop(in.reason, true);
        state_.connected = false;
        state_.subscribed = false;
        break;
    case Input::Kind::End:
        if (state_.analytics) state_.analytics->book.interrupt(BookStatus::Disconnected);
        if (session_)
            session_->stop(in.reason.empty() ? "feed disconnected" : in.reason);
        state_.connected = false;
        state_.subscribed = false;
        if (!state_.failed)
            state_.feed_state = "Disconnected";
        break;
    }
    if (sync_) {
        try {
            updateDepth(in);
        } catch (...) {
            state_.depth.reset();
            sync_->disconnect();
            throw;
        }
    }
    collect(out);
    if (in.kind == Input::Kind::End || in.kind == Input::Kind::Failure)
        state_.forming.reset();
    return out;
}
}
