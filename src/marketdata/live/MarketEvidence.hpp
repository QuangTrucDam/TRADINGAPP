#pragma once
#include <cstdint>
#include <optional>
#include <stdexcept>

namespace trading_app_cli::live {
enum class AggressorSide : std::uint8_t { Unknown, Buy, Sell };
enum class BuyerEvidence : std::uint8_t { Unavailable, Missing, Invalid, Maker, Taker };

constexpr AggressorSide classify(BuyerEvidence evidence) noexcept {
    switch (evidence) {
    case BuyerEvidence::Maker: return AggressorSide::Sell;
    case BuyerEvidence::Taker: return AggressorSide::Buy;
    default: return AggressorSide::Unknown;
    }
}

// Positive values are exact market atoms. The other states carry no quantity.
class DisplaySize {
  public:
    enum class Status { Unavailable, Missing, Invalid, Available };
    constexpr DisplaySize() = default;
    static constexpr DisplaySize missing() { return DisplaySize(-1); }
    static constexpr DisplaySize invalid() { return DisplaySize(-2); }
    static constexpr DisplaySize fromAtoms(std::int64_t n) {
        if (n <= 0) throw std::invalid_argument("non-positive display size");
        return DisplaySize(n);
    }
    constexpr Status status() const noexcept {
        if (value_ > 0) return Status::Available;
        if (value_ == -1) return Status::Missing;
        if (value_ == -2) return Status::Invalid;
        return Status::Unavailable;
    }
    constexpr std::optional<std::int64_t> atoms() const noexcept {
        return value_ > 0 ? std::optional{value_} : std::nullopt;
    }
    bool operator==(const DisplaySize &) const = default;
  private:
    explicit constexpr DisplaySize(std::int64_t value) : value_(value) {}
    std::int64_t value_{};
};
}
