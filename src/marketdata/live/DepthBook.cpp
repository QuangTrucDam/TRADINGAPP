#include "DepthBook.hpp"
namespace trading_app_cli::live {
namespace {
// Order-independent diagnostic, backed by periodic ordered replay checkpoints.
std::uint64_t tag(std::uint64_t price,std::uint64_t quantity) {
    auto mix=[](std::uint64_t x) {
        x=(x^(x>>30))*0xbf58476d1ce4e5b9ULL;
        x=(x^(x>>27))*0x94d049bb133111ebULL;
        return x^(x>>31);
    };
    return mix(mix(price)+quantity);
}
}
DepthFault DepthBook::Plan::prepare(const Side &side,const std::vector<DepthLevel> &rows,bool snapshot) {
    auto before=changes.key_comp();
    for (auto [p,q]:rows) {
        if (p.units<=0 || q<0 || (snapshot && !q)) return DepthFault::Malformed;
        if (!changes.insert_or_assign(p.units,q).second && snapshot) return DepthFault::Malformed;
    }
    if (snapshot) {
        if (changes.empty()) return DepthFault::Boundary;
        next.initial=changes.size();
        next.boundary=changes.rbegin()->first;
    } else next=side.coverage;

    // Evaluate the merged best and counts while all original nodes are intact.
    for (auto [p,q]:changes) {
        if (q && !best) best=p;
        bool reliable=!before(next.boundary,p);
        if (!snapshot) {
            auto it=side.levels.find(p);
            if (it!=side.levels.end()) {
                --next.known;
                next.reliable-=reliable;
                next.fingerprint^=tag(p,it->second);
            }
        }
        if (q) {
            ++next.known;
            next.reliable+=reliable;
            next.fingerprint^=tag(p,q);
        }
    }
    if (!snapshot) {
        for (auto [p,q]:side.levels) {
            if (best && !before(p,best)) break;
            if (!changes.contains(p)) { best=p; break; }
        }
    }
    if (next.known>maxStored) return DepthFault::Capacity;
    if (!next.reliable) return DepthFault::Boundary;
    return DepthFault::None;
}
void DepthBook::Plan::commit(Side &side,bool snapshot) {
    if (snapshot) side.levels.swap(changes);
    else {
        // Equal standard allocators and noexcept comparison. Transfer prepared
        // nodes without allocation, including when both sides move together.
        while (!changes.empty()) {
            auto node=changes.extract(changes.begin());
            if (!node.mapped()) side.levels.erase(node.key());
            else {
                auto result=side.levels.insert(std::move(node));
                if (!result.inserted) result.position->second=result.node.mapped();
            }
        }
    }
    side.coverage=next;
}
DepthFault DepthBook::apply(const DepthEvent &e) {
    const bool snapshot=e.kind==DepthKind::Snapshot;
    if (!snapshot && e.kind!=DepthKind::Delta) return DepthFault::Malformed;
    Plan bid{Levels(PriceOrder{true})},ask{Levels(PriceOrder{false})};
    auto error=bid.prepare(bids_,e.bids,snapshot);
    if (error!=DepthFault::None) return error;
    error=ask.prepare(asks_,e.asks,snapshot);
    if (error!=DepthFault::None) return error;
    if (bid.best>=ask.best) return bid.best==ask.best ? DepthFault::Locked : DepthFault::Crossed;
    bid.commit(bids_,snapshot);
    ask.commit(asks_,snapshot);
    return DepthFault::None;
}
}
