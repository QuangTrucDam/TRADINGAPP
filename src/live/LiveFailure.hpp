#pragma once
#include <atomic>
#include <cstdint>

namespace trading_app_cli::live {
enum class FailureCause {
    None, InputOverflow, Transport, Normalization, Processing, Accounting, Recording, RecorderFull,
    RecorderLimit, RecorderIO, Resource, Publication, Cleanup, Internal
};

inline const char *description(FailureCause cause) noexcept {
    switch (cause) {
    case FailureCause::None: return "";
    case FailureCause::InputOverflow: return "Input queue overflow";
    case FailureCause::Transport: return "Transport failed";
    case FailureCause::Normalization: return "Input normalization failed";
    case FailureCause::Processing: return "Processing failed";
    case FailureCause::Accounting: return "Accounting commit failed";
    case FailureCause::Recording: return "Recording failed";
    case FailureCause::RecorderFull: return "Recording queue full";
    case FailureCause::RecorderLimit: return "Recording size limit";
    case FailureCause::RecorderIO: return "Recording I/O failed";
    case FailureCause::Resource: return "Resource exhausted";
    case FailureCause::Publication: return "Snapshot publication failed";
    case FailureCause::Cleanup: return "Settlement failed";
    default: return "Internal failure";
    }
}

struct RecordingProgress {
    std::uint64_t produced{}, admitted{}, written{}, flushed{};
};

struct FailureState {
    std::atomic<bool> stop{false};
    std::atomic<FailureCause> first{FailureCause::None};
    std::atomic<std::uint32_t> secondary{0};

    void report(FailureCause cause) noexcept {
        FailureCause expected = FailureCause::None;
        if (!first.compare_exchange_strong(expected, cause) && expected != cause)
            secondary.fetch_or(1u << static_cast<unsigned>(cause));
        stop = true;
    }
    bool failed() const noexcept { return first.load() != FailureCause::None; }
};
}
