#include "DepthSync.hpp"
#include <algorithm>
#include <array>
namespace trading_app_cli::live {
const char *name(DepthPhase p) {
    constexpr std::array names{"Disconnected","Buffering","Snapshot pending","Awaiting bridge",
                               "Synchronized","Recovering","Failed"};
    return names.at(static_cast<unsigned>(p));
}
const char *name(DepthFault f) {
    constexpr std::array names{"None","Malformed","Sequence gap","Conflicting range","Old snapshot",
        "REST failure","Timeout","Buffer limit","Crossed","Locked","Boundary depleted","Book limit",
        "Resource failure","Subscription denied"};
    return names.at(static_cast<unsigned>(f));
}
namespace {
std::int64_t after(std::int64_t now, std::int64_t delay) {
    return std::min(now, INT64_MAX-delay)+delay;
}
constexpr std::int64_t second=1000000000;
}
void DepthSync::clear() {
    buffer_.clear();
    s_.events=s_.levels=s_.bytes=0;
}
void DepthSync::disconnect() {
    clear();
    previous_.reset();
    s_.phase=DepthPhase::Disconnected;
    s_.deadline=0;
}
void DepthSync::connect(std::uint64_t epoch, std::int64_t now) {
    if (!epoch || epoch<=s_.epoch) return;
    disconnect();
    s_.epoch=epoch;
    s_.retries=0;
    s_.local=s_.snapshot=s_.receipt=0;
    ++s_.generation;
    s_.phase=DepthPhase::Buffering;
    s_.deadline=after(std::max(now,s_.retry_at),10*second);
}
DepthRequest DepthSync::pending() const {
    return s_.phase==DepthPhase::Pending ? DepthRequest{s_.epoch,s_.generation,s_.request_id,limit_}
                                        : DepthRequest{};
}
void DepthSync::request(std::int64_t now) {
    s_.phase=DepthPhase::Pending;
    ++s_.request_id;
    s_.deadline=after(now,6*second);
}
void DepthSync::recover(DepthFault reason, std::int64_t now, const DepthEvent *e) {
    s_.fault=reason;
    s_.failed_first=e ? e->first : 0;
    s_.failed_last=e ? e->last : 0;
    s_.expected=s_.local==UINT64_MAX ? 0 : s_.local+1;
    ++s_.recoveries;
    ++s_.generation;
    previous_.reset();
    s_.local=s_.snapshot=0;
    // The failed observation may itself be owned by buffer_. Read it before clearing.
    s_.deadline=0;
    auto delay=second << std::min(s_.retries,4);
    if (e && e->retry_seconds>0) delay=std::max(delay,e->retry_seconds*second);
    else if (e && (e->http==429 || e->http==418)) delay=std::max(delay,60*second);
    s_.retry_at=std::max(s_.retry_at,after(now,delay));
    s_.phase=++s_.retries>5 || reason==DepthFault::Subscription ? DepthPhase::Failed : DepthPhase::Recovering;
    if (reason!=DepthFault::OldSnapshot || s_.phase==DepthPhase::Failed) clear();
}
void DepthSync::tick(std::int64_t now) {
    if (s_.deadline && now>=s_.deadline) recover(DepthFault::Timeout,now);
    if (s_.phase==DepthPhase::Recovering && now>=s_.retry_at) {
        s_.phase=DepthPhase::Buffering;
        s_.deadline=after(now,10*second);
    }
    if (s_.phase==DepthPhase::Buffering && !buffer_.empty() && now>=s_.retry_at) request(now);
}
bool DepthSync::advance(const Buffered &b, std::int64_t now, const Consumer &consume) {
    const auto &e=*b.event;
    if (e.last<=s_.local) {
        if (previous_ && previous_->first==e.first && previous_->last==e.last &&
            (previous_->bids!=e.bids || previous_->asks!=e.asks || previous_->event_ms!=e.event_ms)) {
            recover(DepthFault::Conflict,now,&e);
            return false;
        }
        ++s_.duplicates;
        return true;
    }
    // e.last > local proves local+1 is representable.
    auto fault=e.first>s_.local+1 ? DepthFault::Gap : consume(e);
    if (fault!=DepthFault::None) {
        recover(fault,now,&e);
        return false;
    }
    previous_=b.event;
    s_.local=e.last;
    s_.receipt=b.receipt;
    s_.phase=DepthPhase::Live;
    s_.deadline=0;
    return true;
}
void DepthSync::receive(DepthMessage msg, std::int64_t receipt, std::int64_t now,
                        const Consumer &consume) {
    const auto &e=*msg;
    if (e.request.epoch!=s_.epoch || e.request.generation!=s_.generation ||
        s_.phase==DepthPhase::Disconnected || s_.phase==DepthPhase::Failed) return;
    const bool rest=e.kind==DepthKind::Snapshot || e.kind==DepthKind::RestError;
    if (rest && (!e.request.id || e.request!=pending())) return;
    if (e.kind==DepthKind::Ack) return;
    if (e.kind==DepthKind::Denied) return recover(DepthFault::Subscription,now,&e);
    if (e.kind==DepthKind::RestError) return recover(DepthFault::Http,now,&e);
    if (receipt<0 || receipt>now || !e.last || e.kind==DepthKind::Malformed ||
        (!rest && (!e.first || e.first>e.last || !e.event_ms || e.event_ms>9000000000000ULL ||
                   e.bids.size()+e.asks.size()>maxDelta || e.bytes>maxPayload)) ||
        (rest && (e.bytes>maxSnapshot || std::max(e.bids.size(),e.asks.size())>std::size_t(limit_))))
        return recover(DepthFault::Malformed,now,&e);
    for (auto side : {&e.bids,&e.asks})
        for (auto l:*side)
            if (l.price.units<=0 || l.atoms<0 || (rest && !l.atoms))
                return recover(DepthFault::Malformed,now,&e);
    try {
        if (rest) {
            if (e.last<buffer_.front().event->first) return recover(DepthFault::OldSnapshot,now,&e);
            if (auto f=consume(e); f!=DepthFault::None) return recover(f,now,&e);
            s_.snapshot=s_.local=e.last;
            s_.phase=DepthPhase::Aligning;
            s_.deadline=after(now,10*second);
            for (const auto &row:buffer_) if (!advance(row,now,consume)) return;
            if (s_.phase==DepthPhase::Live) s_.retries=0;
            clear();
        } else if (s_.phase==DepthPhase::Live || s_.phase==DepthPhase::Aligning) {
            if (advance({msg,receipt},now,consume) && s_.phase==DepthPhase::Live) s_.retries=0;
        } else {
            const auto count=e.bids.size()+e.asks.size();
            // Frozen E3-1 accounting, independent of vector capacity and ABI.
            const auto bytes=256+std::max(e.bytes,16*count);
            if (s_.events>=maxEvents || bytes>maxBytes-s_.bytes || count>maxLevels-s_.levels)
                return recover(DepthFault::Buffer,now,&e);
            buffer_.push_back({msg,receipt});
            ++s_.events;
            s_.levels+=count;
            s_.bytes+=bytes;
            tick(now);
        }
    } catch (const std::bad_alloc &) {
        recover(DepthFault::Resource,now,&e);
    }
}
}
