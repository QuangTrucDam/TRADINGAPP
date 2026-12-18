#include "LivePipeline.hpp"
#include "RecordingPrivacy.hpp"
#include "ProviderNormalizer.hpp"
#include "ProviderStreamClient.hpp"
#include "SessionArchive.hpp"
#include "live/SyntheticSession.hpp"
#include "live/TimingReporter.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace trading_app_cli::live {
namespace {
std::int64_t elapsed(std::chrono::steady_clock::time_point origin) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - origin)
        .count();
}
}
LivePipeline::LivePipeline(Configuration c, StreamRunner stream)
    : LivePipeline(std::move(c), std::move(stream), {}) {}
LivePipeline::LivePipeline(Configuration c, StreamRunner stream, DispatchHook hook, Hooks hooks)
    : config_(std::move(c)), stream_(std::move(stream)), beforeDispatch_(std::move(hook)),
      hooks_(std::move(hooks)), input_(config_.queue_capacity, [this](bool full) noexcept {
          failure_.report(full ? FailureCause::InputOverflow : FailureCause::Resource);
          if (full)
              overflow_ = true;
      }),
      session_(QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()),
      origin_(std::chrono::steady_clock::now()) {
    config_.depth.validate();
    if (config_.depth.enabled && (config_.provider!=Provider::Binance || config_.synthetic))
        throw std::invalid_argument("Depth requires Binance Spot");
    if (config_.provider == Provider::Binance && config_.symbol != "BTCUSDT")
        throw std::invalid_argument("Binance supports BTCUSDT in M3");
    if (config_.provider == Provider::Finnhub && config_.api_key.empty() && !config_.synthetic && !stream_)
        throw std::invalid_argument("Set FINNHUB_API_KEY locally in .env or environment");
    if (config_.symbol.empty() || config_.symbol.size() > 64 ||
        config_.symbol.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:._-/") != std::string::npos)
        throw std::invalid_argument("Unsupported subscription symbol");
    if (config_.bidask_poll_ms < 2000 || config_.bidask_poll_ms > 60000)
        throw std::invalid_argument("Bid/ask polling interval outside 2000..60000 ms");
    work_.outcomes.reserve(capacity + 1);
    fallback_.session = session_;
    fallback_.state = "Failed";
    fallback_.error = "Terminal state unavailable";
    fallback_.settlement = Settlement::Unreconciled;
    processor_ = std::thread(&LivePipeline::process, this);
    try {
        checkpoint(Stage::NetworkStart);
        network_ = std::thread(&LivePipeline::network, this);
    } catch (...) {
        failure_.report(FailureCause::Internal);
        input_.close();
        network_done_ = true;
        network_done_.notify_all();
        processor_.join();
        throw;
    }
}
LivePipeline::~LivePipeline() {
    requestStop();
    if (network_.joinable())
        network_.join();
    if (processor_.joinable())
        processor_.join();
}
Snapshot LivePipeline::snapshot(std::chrono::milliseconds age) const {
    auto copy = [&] {
        std::lock_guard lock(mutex_);
        return snapshot_;
    }();
    const auto steady = std::chrono::steady_clock::now();
    const auto utc = std::max(copy.logical_time, utcNow());
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(steady - origin_).count();
    if (failure_.failed() || failure_.stop) copy.depth.reset();
    copy.paper_ready = copy.paperReadyAt(age, utc, steady);
    copy.trade_status = !copy.channels.trade_ns ? ChannelStatus::Awaiting
        : copy.channels.tradeActive(utc, now)
            ? ChannelStatus::Active : ChannelStatus::Quiet;
    if (copy.channels.quote_status == ChannelStatus::Active && copy.quote &&
        (copy.equity_feed ? !freshQuote(*copy.quote, utc, now, age)
                          : now - copy.quote->receipt_ns > 30000000000LL))
        copy.channels.quote_status = ChannelStatus::Quiet;
    return copy;
}
void LivePipeline::publish(Snapshot s) {
    std::lock_guard lock(mutex_);
    s.version = snapshot_.version + 1;
    snapshot_ = std::move(s);
}
void LivePipeline::closeAdmission() {
    std::lock_guard lock(admission_);
    closed_ = true;
}
void LivePipeline::requestStop() {
    closeAdmission();
    failure_.stop = true;
}
void LivePipeline::acknowledge(std::uint64_t through) {
    std::lock_guard lock(mutex_);
    if (through > consumed_ && through <= snapshot_.command_ack)
        consumed_ = through;
}
std::uint64_t LivePipeline::command(Input i) {
    std::lock_guard lock(admission_);
    if (closed_ || failure_.stop || failure_.failed() || overflow_)
        throw std::logic_error("Feed is disconnected/stopping");
    const bool stop = i.kind == Input::Kind::Stop;
    const auto outstanding = next_command_ - consumed_.load();
    if (outstanding >= capacity + 1 && stop)
        return next_command_;
    if ((!stop && outstanding >= capacity) || next_command_ == UINT64_MAX)
        throw std::runtime_error("GUI command capacity exhausted");
    i.command_id = next_command_ + 1;
    if (!commands_.push(std::move(i)))
        throw std::runtime_error("GUI command queue full");
    ++next_command_;
    input_.wake();
    return next_command_;
}
std::uint64_t LivePipeline::setIndicatorPeriod(std::size_t p) {
    if (p < 2 || p > 10000)
        throw std::invalid_argument("Indicator period outside 2..10000");
    Input i;
    i.kind = Input::Kind::Indicator;
    i.period = p;
    return command(std::move(i));
}
std::uint64_t LivePipeline::setRollingPeriod(std::size_t n) {
    if (!n || n > 10000) throw std::invalid_argument("VWAP period outside 1..10000");
    Input i;
    i.kind = Input::Kind::Rolling;
    i.period = n;
    return command(std::move(i));
}
std::uint64_t LivePipeline::startPaper(SessionConfiguration c) {
    validateSession(c);
    Input i;
    i.kind = Input::Kind::Start;
    i.configuration = std::move(c);
    i.session_id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    return command(std::move(i));
}
std::uint64_t LivePipeline::stopPaper() {
    Input i;
    i.kind = Input::Kind::Stop;
    i.reason = "user stop";
    return command(std::move(i));
}

LivePipeline::ProducerExit::~ProducerExit() noexcept {
    if (owner.overflow_ && !owner.failure_.failed())
        owner.failure_.report(FailureCause::InputOverflow);
    owner.input_.close();
    owner.network_done_ = true;
    owner.network_done_.notify_all();
}

void LivePipeline::network() noexcept {
    ProducerExit completion{*this};
    try {
        if (stream_)
            stream_(config_, input_, failure_.stop, overflow_, origin_);
        else if (config_.synthetic) {
            auto inputs = syntheticSession(60);
            std::uint64_t seq = 0;
            for (const auto &i : inputs) {
                if (failure_.stop)
                    break;
                auto bytes = QJsonDocument(inputJson(i)).toJson(QJsonDocument::Compact).toStdString();
                Envelope e{
                    ++seq,           i.receipt_ns, i.time, Envelope::Kind::Normalized, std::move(bytes),
                    elapsed(origin_)};
                if (!input_.push(std::move(e))) {
                    overflow_ = true;
                    failure_.stop = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            input_.close();
        } else
            runProviderStream(config_, input_, failure_.stop, overflow_, origin_, {}, nullptr, &failure_, &verified_epoch_, &depth_);
    } catch (const std::bad_alloc &) {
        failure_.report(FailureCause::Resource);
    } catch (...) {
        failure_.report(FailureCause::Transport);
    }
}

void LivePipeline::waitProducer() {
    closeAdmission();
    failure_.stop = true;
    network_done_.wait(false);
}

void LivePipeline::settleRemaining() {
    auto &receipts = work_.outcomes;
    const auto consumed = consumed_.load();
    std::erase_if(receipts, [consumed](const auto &o) { return o.id <= consumed; });
    while (work_.command_ack < next_command_) {
        const auto id = ++work_.command_ack;
        receipts.push_back({id, id == command_in_flight_ ? CommandStatus::Failed : CommandStatus::Cancelled});
    }
}

void LivePipeline::complete(Snapshot &s) {
    waitProducer();
    auto &counts = s.envelopes;
    counts.admitted = input_.admitted();
    counts.rejected = input_.rejected();
    counts.offered = counts.admitted + counts.rejected;
    counts.discarded = counts.admitted - counts.processed - counts.failed;
    s.performance.queue_depth = input_.depth();
    s.queue_high = s.performance.queue_high = input_.highWater();
    s.performance.input_overflows = overflow_ ? counts.rejected : 0;
    s.failure = failure_.first.load();
    s.secondary_failures = failure_.secondary.load();
    s.replay_eligible = s.recording_ok && !failure_.failed();
    settleRemaining();
    auto &receipts = work_.outcomes;
    if (&s != &work_) {
        s.outcomes.swap(receipts);
        s.command_ack = work_.command_ack;
    }
    std::lock_guard lock(mutex_);
    if (&s == &fallback_)
        s.paper = std::move(snapshot_.paper);
    s.version = snapshot_.version + 1;
    snapshot_ = std::move(s);
}

void LivePipeline::process() noexcept {
    try {
        runProcessor();
        complete(work_);
    } catch (...) {
        try {
            throw;
        } catch (const std::bad_alloc &) {
            failure_.report(FailureCause::Resource);
        } catch (...) {
            failure_.report(FailureCause::Internal);
        }
        fallback_.envelopes = work_.envelopes;
        fallback_.recording_ok = work_.recording_ok;
        fallback_.recording_progress = work_.recording_progress;
        complete(fallback_);
    }
    processing_done_ = true;
}

void LivePipeline::runProcessor() {
    checkpoint(Stage::Initialize);
    auto &s = work_;
    s.session = session_;
    s.symbol = config_.symbol;
    s.unit = config_.provider == Provider::Binance ? "USDT / BTC" : "USD / shares";
    s.entitlement = config_.synthetic ? "Synthetic demo" :
        config_.provider == Provider::Binance ? "Public spot" : "Entitlement and delay unverified";
    s.synthetic = config_.synthetic;
    s.state = "Connecting";
    s.recording = (std::filesystem::path(config_.recording_directory) / (session_ + ".jsonl")).string();
    LiveProcessor processor(config_.symbol, config_.provider, PaperPolicy::R5, MarketPolicy::E2, config_.depth);
    TimingReporter reporter;
    auto &[queue_wait, core, receipt_commit, decision_submit] = reporter.samples;
    bool ended = false;
    auto &in_flight = command_in_flight_;
    auto stage = FailureCause::Recording;
    struct Interrupted {};
    auto check = [&] {
        if (overflow_ && !failure_.failed())
            failure_.report(FailureCause::InputOverflow);
        if (failure_.failed())
            throw Interrupted{};
    };
    auto prune = [&] {
        const auto released = consumed_.load();
        std::erase_if(s.outcomes, [released](const auto &o) { return o.id <= released; });
    };
    auto settle = [&](std::uint64_t id, CommandStatus status) {
        prune();
        s.outcomes.push_back({id, status});
        s.command_ack = id;
    };
    auto update = [&](bool terminal = false) {
        stage = FailureCause::Publication;
        prune();
        const auto &p = processor.state();
        s.state = p.feed_state;
        s.error = p.error;
        s.processed = p.processed;
        s.rejected = p.rejected;
        s.duplicates = p.duplicates;
        s.late = p.late;
        s.gaps = p.gaps;
        s.reconnects = p.reconnects;
        s.last = p.last;
        s.tape = p.tape;
        s.trade_conflicts = p.trade_conflicts;
        s.forming = p.forming;
        processor.projectEarlier(s.earlier_pending);
        s.bars = p.bars;
        s.analytics = p.analytics;
        s.depth = p.depth;
        s.sma = p.sma;
        s.ema = p.ema;
        s.rsi = p.rsi;
        s.warmup = p.warmup;
        s.indicator_period = p.indicator_period;
        s.transport_healthy = p.connected;
        const auto reference = s.channels.reference_status;
        const auto reference_ns = s.channels.reference_ns;
        s.channels = p.channels;
        s.channels.reference_status = reference;
        s.channels.reference_ns = reference_ns;
        if (config_.provider == Provider::Finnhub && !config_.bidask_enabled && !config_.synthetic &&
            !s.channels.quote_ns && !p.quote_quality.blocked)
            s.channels.quote_status = ChannelStatus::Disabled;
        s.quote = p.quote;
        s.heartbeat = p.heartbeat;
        s.paper = p.paper;
        s.logical_time = p.now;
        s.origin = origin_;
        s.equity_feed = config_.provider == Provider::Finnhub && !p.failed && config_.symbol != "BTCUSDT";
        s.quote_quality = p.quote_quality;
        s.queue_high = input_.highWater();
        reporter.publish(s.performance, terminal);
        s.performance.queue_high = input_.highWater();
        s.performance.queue_depth = input_.depth();
        s.performance.input_overflows = overflow_ ? input_.rejected() : 0;
        s.performance.duration_seconds = elapsed(origin_) / 1e9;
        s.performance.events_per_second =
            s.performance.duration_seconds > 0 ? p.processed / s.performance.duration_seconds : 0;
        s.published_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
        if (!terminal)
            publish(s);
        stage = FailureCause::Processing;
    };
    std::optional<ArchiveWriter> writer;
    auto finalize = [&] {
        waitProducer();
        settleRemaining();
        auto &c = s.envelopes;
        c.admitted = input_.admitted();
        c.rejected = input_.rejected();
        c.offered = c.admitted + c.rejected;
        c.discarded = c.admitted - c.processed - c.failed;
        s.failure = failure_.first.load();
        writer->finish(processor.state(), &s);
    };
    try {
        auto &archive = writer.emplace(s.recording, QJsonObject{
                               {"session", QString::fromStdString(session_)},
                               {"symbol", QString::fromStdString(config_.symbol)},
                               {"provider", config_.provider == Provider::Binance ? "binance" : "finnhub"},
                               {"bidask_enabled", config_.bidask_enabled},
                               {"depth_limit", config_.depth.enabled ? config_.depth.limit : 0},
                               {"source_mode", config_.synthetic ? "synthetic_demo"
                                               : stream_         ? "injected_fixture"
                                                                 : "provider_stream"},
                               {"input_queue_capacity", QString::number(config_.queue_capacity)},
                               {"bidask_poll_ms", config_.bidask_poll_ms}}, hooks_.recorder, &failure_);
        stage = FailureCause::Processing;
        auto apply = [&](Input i) {
            check();
            stage = FailureCause::Processing;
            i.reason = safeReason(i.reason);
            const auto &prior = processor.state();
            i.sequence = prior.processed + 1;
            i.clock_ns = std::max(i.clock_ns, prior.clock_ns);
            i.time = std::max(i.time, prior.now);
            if (i.kind == Input::Kind::End || i.kind == Input::Kind::Failure)
                closeAdmission();
            if (beforeDispatch_)
                beforeDispatch_(i, prior);
            check();
            if (i.kind == Input::Kind::Failure) {
                failure_.report(FailureCause::Transport);
                i.reason = description(FailureCause::Transport);
            }
            const auto before = std::chrono::steady_clock::now();
            const auto result = processor.apply(i);
            const auto &state = processor.state();
            if (config_.depth.enabled) {
                depth_.set(processor.pendingDepth());
                // Withdraw a published projection immediately on loss of eligibility.
                if (!state.depth->valid(i.clock_ns)) {
                    std::lock_guard lock(mutex_);
                    if (snapshot_.depth && !snapshot_.depth->bids.empty()) snapshot_.depth.reset();
                }
            }
            if (state.connected && state.channels.stable(config_.provider, i.time, i.clock_ns) &&
                verified_epoch_.load() != state.quote_quality.epoch)
                verified_epoch_.store(state.quote_quality.epoch);
            if (in_flight) {
                const bool rejected = std::any_of(result.transitions.begin(), result.transitions.end(),
                    [](const auto &t) { return t.kind == "start_rejected"; });
                settle(in_flight, rejected ? CommandStatus::Rejected : CommandStatus::Applied);
                in_flight = 0;
            }
            checkpoint(Stage::AfterApply, &processor.state());
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now() - before)
                                .count();
            core.add(ns);
            for (const auto &t : result.transitions)
                if (t.decision_to_submit_ns)
                    decision_submit.add(*t.decision_to_submit_ns);
            try {
                stage = FailureCause::Recording;
                checkpoint(Stage::Record, &processor.state());
                archive.step(i, result, processor.state(), ns);
                stage = FailureCause::Normalization;
            } catch (...) {
                s.performance.recorder_overflows = archive.overflows();
                throw;
            }
        };
        auto normalized = [&](Input::Kind kind, const Envelope &e) {
            Input i;
            i.kind = kind;
            i.epoch = e.epoch;
            i.receipt_utc = e.receipt_utc;
            i.envelope_sequence = e.sequence;
            i.receipt_ns = e.receipt_ns;
            const bool obsolete = e.epoch && kind != Input::Kind::Connected &&
                                  e.epoch != processor.state().quote_quality.epoch;
            const auto [steady, utc] = hooks_.dispatchClock ? hooks_.dispatchClock(e)
                : std::pair{elapsed(origin_), utcNow()};
            i.clock_ns = std::max(obsolete ? std::int64_t{} : e.receipt_ns, steady);
            i.dispatch_utc = utc;
            i.time = obsolete ? *i.dispatch_utc : std::max(e.receipt_utc, *i.dispatch_utc);
            return i;
        };
        auto last_publish = std::chrono::steady_clock::now();
        Envelope e;
        Input cmd;
        while (!ended && !processor.state().failed && !input_.drained()) {
            check();
            const auto prior_ack = s.command_ack;
            while (commands_.pop(cmd, std::chrono::milliseconds(0))) {
                in_flight = cmd.command_id;
                if (config_.synthetic) {
                    cmd.clock_ns = processor.state().clock_ns;
                    cmd.time = processor.state().now;
                } else {
                    cmd.clock_ns = elapsed(origin_);
                    cmd.time = utcNow();
                    cmd.dispatch_utc = cmd.time;
                }
                cmd.receipt_ns = cmd.clock_ns;
                apply(cmd);
            }
            if (prior_ack != s.command_ack)
                update();
            s.recording_progress = archive.progress();
            s.performance.recorder_depth = archive.depth();
            s.performance.recorder_high = archive.highWater();
            s.performance.recorder_overflows = archive.overflows();
            check();
            if (!input_.pop(e))
                continue;
            ++s.envelopes.failed;
            check();
            stage = FailureCause::Normalization;
            auto before = elapsed(origin_);
            if (e.enqueued_ns > 0)
                queue_wait.add(before - e.enqueued_ns);
            if (e.epoch && e.kind != Envelope::Kind::Connected &&
                e.epoch != processor.state().quote_quality.epoch && e.kind != Envelope::Kind::Raw) {
                apply(normalized(Input::Kind::Reject, e));
            } else if (e.kind == Envelope::Kind::Normalized) {
                auto i = inputFromJson(QJsonDocument::fromJson(QByteArray::fromStdString(e.text)).object());
                if (i.kind == Input::Kind::End)
                    ended = true;
                apply(i);
            } else if (e.kind==Envelope::Kind::DepthReply) {
                auto i=normalized(Input::Kind::Depth,e);
                i.depth=std::make_shared<DepthEvent>(decodeDepth(e.text,e.request,e.http,e.retry_seconds));
                apply(std::move(i));
            } else if (e.kind == Envelope::Kind::Raw) {
                ++s.received;
                auto decoded = decode(config_.provider, config_.symbol, e.text, e.receipt_utc);
                if (config_.depth.enabled && (decoded.depth || (!decoded.reasons.empty() &&
                    (decoded.reasons.front()=="malformed JSON" || decoded.reasons.front()=="unexpected Binance event")))) {
                    auto i=normalized(Input::Kind::Depth,e);
                    if (!decoded.depth) decoded.depth.emplace().kind=DepthKind::Malformed;
                    auto &event=*decoded.depth;
                    event.bytes=e.text.size();
                    event.request={e.epoch,processor.state().depth->status.generation};
                    i.depth=std::make_shared<DepthEvent>(std::move(event));
                    apply(std::move(i));
                }
                if (decoded.acknowledgement)
                    apply(normalized(Input::Kind::Subscribed, e));
                if (decoded.heartbeat)
                    apply(normalized(Input::Kind::Heartbeat, e));
                if (decoded.quote_unavailable) {
                    auto i = normalized(Input::Kind::Quote, e);
                    i.quote = LiveQuote{};
                    i.quote->receipt_ns = e.receipt_ns;
                    i.reason = decoded.http_status == 401 || decoded.http_status == 403
                                   ? "bid/ask permission denied"
                                   : decoded.http_status == 429 ? "bid/ask rate limited" : "bid/ask unavailable";
                    apply(i);
                }
                // A reply contains either a trade array or a single observation/control.
                std::size_t trade = 0, reject = 0;
                const auto rows = decoded.trades.size() + decoded.reasons.size();
                for (std::size_t row = 0; row < rows; ++row) {
                    const bool invalid = decoded.trades.empty() ||
                        (reject < decoded.rejected_rows.size() && decoded.rejected_rows[reject] == row);
                    auto i = normalized(!invalid ? Input::Kind::Trade :
                        decoded.invalid_quote ? Input::Kind::Quote : Input::Kind::Reject, e);
                    i.observation_index = row;
                    if (invalid) {
                        i.reason = decoded.reasons.at(reject++);
                        i.discarded_batch = decoded.discarded_batch;
                        if (decoded.invalid_quote) {
                            i.quote = decoded.invalid_quote;
                            i.quote->receipt_ns = e.receipt_ns;
                        }
                    } else {
                        i.trade = decoded.trades.at(trade++);
                    }
                    apply(i);
                }
                for (auto quote : decoded.quotes) {
                    quote.receipt_ns = e.receipt_ns;
                    auto i = normalized(Input::Kind::Quote, e);
                    i.quote = quote;
                    apply(i);
                }
                if (decoded.fatal && e.epoch == processor.state().quote_quality.epoch) {
                    auto i = normalized(Input::Kind::Failure, e);
                    i.reason = "provider rejected subscription";
                    apply(i);
                }
            } else if (e.kind == Envelope::Kind::Reference) {
                auto o = QJsonDocument::fromJson(QByteArray::fromStdString(e.text)).object();
                s.channels.reference_status = ChannelStatus::Unavailable;
                s.channels.reference_ns = e.receipt_ns;
                auto price = o.value("c").toDouble();
                auto seconds = o.value("t").toInteger();
                if (std::isfinite(price) && price > 0 && price < 1e10 && seconds > 0 &&
                    seconds < 9000000000LL) {
                    auto units = price * usd_scale;
                    if (std::abs(units - std::round(units)) < 1e-5) {
                        s.channels.reference_status = ChannelStatus::Active;
                        s.reference_price = Price{static_cast<std::int64_t>(std::round(units))};
                        s.reference_time = EventTime{std::chrono::seconds(seconds)};
                    }
                }
            } else {
                Input::Kind kind = Input::Kind::Timer;
                switch (e.kind) {
                case Envelope::Kind::Connected:
                    kind = Input::Kind::Connected;
                    break;
                case Envelope::Kind::Gap:
                    kind = Input::Kind::Gap;
                    break;
                case Envelope::Kind::Heartbeat:
                    kind = Input::Kind::Heartbeat;
                    break;
                case Envelope::Kind::Rejected:
                    kind = Input::Kind::Failure;
                    break;
                case Envelope::Kind::End:
                    kind = Input::Kind::End;
                    ended = true;
                    break;
                default:
                    break;
                }
                auto i = normalized(kind, e);
                i.reason = e.text;
                apply(i);
            }
            --s.envelopes.failed;
            ++s.envelopes.processed;
            stage = FailureCause::Processing;
            if (e.enqueued_ns > 0)
                receipt_commit.add(elapsed(origin_) - e.enqueued_ns);
            if (std::chrono::steady_clock::now() - last_publish > std::chrono::milliseconds(100)) {
                s.performance.recorder_high = archive.highWater();
                update();
                last_publish = std::chrono::steady_clock::now();
            }
        }
        waitProducer();
        check();
        if (input_.depth()) {
            failure_.report(FailureCause::Transport);
            throw Interrupted{};
        }
        if (!ended) {
            Input end;
            end.kind = Input::Kind::End;
            end.time = config_.synthetic ? processor.state().now : utcNow();
            end.clock_ns = config_.synthetic ? processor.state().clock_ns : elapsed(origin_);
            end.reason = "feed ended or disconnected";
            apply(end);
        }
        stage = FailureCause::Recording;
        checkpoint(Stage::Finish);
        finalize();
        archive.join();
        check();
        s.recording_ok = !archive.failed();
    } catch (const Interrupted &) {
    } catch (const AccountingFailure &) {
        failure_.report(FailureCause::Accounting);
    } catch (const std::bad_alloc &) {
        failure_.report(FailureCause::Resource);
    } catch (...) {
        failure_.report(stage);
    }
    closeAdmission();
    s.settlement = Settlement::Settled;
    if (failure_.failed()) {
        s.settlement = Settlement::Unreconciled;
        for (int attempt = 0; attempt < 2; ++attempt) {
            try {
                checkpoint(Stage::Cleanup);
                processor.abortSession();
                s.settlement = Settlement::Settled;
                break;
            } catch (...) {
                failure_.report(FailureCause::Cleanup);
            }
        }
    }
    if (writer) {
        if (failure_.failed() && !writer->done()) {
            try {
                finalize();
            } catch (...) {
                failure_.report(FailureCause::Recording);
            }
        }
        writer->join();
        s.recording_progress = writer->progress();
        s.performance.recorder_depth = writer->depth();
        s.performance.recorder_high = writer->highWater();
        s.performance.recorder_overflows = writer->overflows();
        writer.reset();
    }
    const auto &paper = processor.state().paper;
    if (paper.pending || paper.reserved_cash.units || paper.reserved_shares || paper.state == "Running") {
        failure_.report(FailureCause::Cleanup);
        s.settlement = Settlement::Unreconciled;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        try {
            checkpoint(Stage::Publish);
            update(true);
            if (failure_.failed()) {
                s.state = "Failed";
                s.error = description(failure_.first.load());
                s.paper_ready = s.transport_healthy = false;
            }
            return;
        } catch (...) {
            failure_.report(FailureCause::Publication);
            if (attempt)
                throw;
        }
    }
}
}
