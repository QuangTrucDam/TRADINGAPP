#pragma once
#include "LiveTypes.hpp"
#include <map>
#include <tuple>

namespace trading_app_cli::live {
class LiveBarBuilder {
public:
    explicit LiveBarBuilder(std::chrono::milliseconds grace = std::chrono::milliseconds(2000),
                            bool classifyTrades = true, bool analytics = true);
    bool add(const Trade& trade, std::uint64_t ingest);
    std::vector<Bar> advance(EventTime now, TradeAnalytics *analytics = nullptr);
    void invalidate(EventTime now); // discard partial bars and skip current minute
    struct Evidence {
        EventTime start{};
        Wide notional{};
        ClassifiedVolume classified{};
    };
    using PendingEvidence = std::array<Evidence,4>;
    void inspect(PendingEvidence &out) const noexcept;
    std::optional<Bar> forming() const;
    // Publication only. Keep the newest minute in Snapshot::forming.
    void projectEarlier(std::vector<Bar> &out) const {
        out.clear();
        for (auto it = pending_.begin(); it != pending_.end() && std::next(it) != pending_.end(); ++it)
            out.push_back(it->second.bar);
    }
    bool sealed(EventTime time) const { return time < sealed_through_; }
    EventTime sealedThrough() const { return sealed_through_; }
    EventTime watermark() const { return watermark_; }
    std::uint64_t late() const { return late_; }
private:
    struct Pending {
        Bar bar;
        std::tuple<EventTime,std::uint64_t> first, last;
    };
    std::map<EventTime,Pending> pending_;
    std::chrono::milliseconds grace_;
    bool classify_, analytics_;
    EventTime watermark_{}, skip_until_{}, sealed_through_{};
    std::uint64_t sequence_{}, late_{};
};
}
