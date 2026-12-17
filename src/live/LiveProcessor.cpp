#include "LiveProcessor.hpp"
#include <algorithm>
#include <stdexcept>
namespace trading_app_cli::live {
LiveProcessor::LiveProcessor(std::string symbol)
    : LiveProcessor(symbol, symbol == "BTCUSDT" ? Provider::Binance : Provider::Finnhub) {}
LiveProcessor::LiveProcessor(std::string symbol, Provider provider, PaperPolicy policy)
    : symbol_(std::move(symbol)), provider_(provider), policy_(policy) {}
void LiveProcessor::abortSession() {
    state_.failed = true;
    state_.connected = state_.subscribed = false;
    if (session_) {
        session_->stop("processing failure", true);
        state_.paper = session_->snapshot();
    }
}
void LiveProcessor::invalidate(EventTime now) {
    builder_.invalidate(now);
    state_.bars.clear();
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
ProcessingResult LiveProcessor::apply(const Input &in) {
    if (in.sequence != state_.processed + 1 || in.clock_ns < state_.clock_ns || in.time < state_.now)
        throw std::invalid_argument("Non-monotonic processing position/clock");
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
    if (!channels.clock_fault && !checkClocks(in)) {
        channels.clock_fault = true;
        state_.error = "UTC clock discontinuity; restart feed";
        state_.feed_state = "Clock fault";
        state_.subscribed = false;
        invalidate(builder_.watermark());
        if (session_)
            session_->stop(state_.error, true);
    }
    if (channels.clock_fault && in.kind != Input::Kind::End && in.kind != Input::Kind::Failure &&
        in.kind != Input::Kind::Stop && in.kind != Input::Kind::Start && in.kind != Input::Kind::Indicator) {
        out.quality = "clock_discontinuity";
        ++state_.rejected;
        collect(out);
        return out;
    }
    if (session_)
        session_->setTradeActive(channels.tradeActive(in.time, in.clock_ns));
    switch (in.kind) {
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
        if (t.id && ids_.contains(*t.id)) {
            ++state_.duplicates;
            out.quality = "duplicate";
            break;
        }
        if (t.id) {
            ids_.insert(*t.id);
            id_order_.emplace_back(*t.id, t.time);
            // Do not evict an ID that can still contribute to an open bar.
            while (id_order_.size() > 65536 && builder_.sealed(id_order_.front().second)) {
                ids_.erase(id_order_.front().first);
                id_order_.pop_front();
            }
            if (id_order_.size() > 4000000)
                throw std::runtime_error("Trade identity window exceeded");
        }
        const bool admitted = builder_.add(t, in.sequence);
        out.quality = admitted ? "accepted" : "late_or_partial_start";
        // A startup print can evidence the feed, but a sealed late print cannot mark.
        if (!admitted && builder_.sealed(t.time))
            break;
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
        if (state_.connected)
            for (auto bar : builder_.advance(eventFrontier(in))) {
                out.bars.push_back(bar);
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
        if (session_)
            session_->stop(in.reason.empty() ? "feed disconnected" : in.reason);
        state_.connected = false;
        state_.subscribed = false;
        if (!state_.failed)
            state_.feed_state = "Disconnected";
        break;
    }
    collect(out);
    if (in.kind == Input::Kind::End || in.kind == Input::Kind::Failure)
        state_.forming.reset();
    return out;
}
}
