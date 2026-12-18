#pragma once
#include "Metrics.hpp"
#include <charconv>
#include <string_view>

namespace bench {
inline unsigned number(std::string_view text) {
    unsigned value{};
    auto end = text.data() + text.size();
    auto result = std::from_chars(text.data(), end, value);
    check(result.ec == std::errc{} && result.ptr == end, "invalid unsigned integer");
    return value;
}

inline bool quickMode(std::string_view mode) {
    check(mode == "quick" || mode == "full", "expected quick or full");
    return mode == "quick";
}
}
