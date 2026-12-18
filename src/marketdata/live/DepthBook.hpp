#pragma once
#include "DepthSync.hpp"
#include <map>

namespace trading_app_cli::live {
struct DepthCoverage {
    std::int64_t boundary{};
    std::size_t initial{}, known{}, reliable{};
    std::uint64_t fingerprint{};
};
struct PriceOrder {
    bool bid{};
    bool operator()(std::int64_t a,std::int64_t b) const noexcept { return bid ? a>b : a<b; }
};
class DepthBook {
  public:
    using Levels=std::map<std::int64_t,std::int64_t,PriceOrder>;
    static constexpr std::size_t maxStored=10000;
    DepthFault apply(const DepthEvent &);
    const Levels &levels(bool bid) const { return bid ? bids_.levels : asks_.levels; }
    const DepthCoverage &coverage(bool bid) const { return bid ? bids_.coverage : asks_.coverage; }
  private:
    struct Side {
        Levels levels;
        DepthCoverage coverage{};
    };
    struct Plan {
        Levels changes;
        DepthCoverage next{};
        std::int64_t best{};
        DepthFault prepare(const Side &,const std::vector<DepthLevel> &,bool);
        void commit(Side &,bool);
    };
    Side bids_{Levels(PriceOrder{true})},asks_{Levels(PriceOrder{false})};
};
}
