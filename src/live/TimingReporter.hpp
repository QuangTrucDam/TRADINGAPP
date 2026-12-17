#pragma once

#include "Performance.hpp"
#include <atomic>
#include <chrono>
#include <thread>

namespace trading_app_cli::live {

// A single producer owns samples and calls publish(). The consumer has no
// references to the pipeline, GUI or live sample vectors.
class TimingReporter {
    struct Window {
        TimingSeries queue_wait, core, receipt_commit, decision_submit;
    };
    enum class State { Idle, Ready, Stop };
    std::atomic<State> state_{State::Idle};
    Window job_;
    TimingReport result_;
    void (*before_sort_)() noexcept;
    std::thread consumer_;

    void signal(State next) noexcept {
        state_.store(next, std::memory_order_release);
        state_.notify_one();
    }
    void consume() noexcept {
        for (;;) {
            state_.wait(State::Idle, std::memory_order_acquire);
            if (state_.load(std::memory_order_acquire) == State::Stop)
                return;
            if (before_sort_) before_sort_();
            result_.queue_wait = job_.queue_wait.summarizeInPlace();
            result_.core_processing = job_.core.summarizeInPlace();
            result_.receipt_to_commit = job_.receipt_commit.summarizeInPlace();
            result_.decision_to_submit = job_.decision_submit.summarizeInPlace();
            signal(State::Idle);
        }
    }

  public:
    Window samples;
    explicit TimingReporter(void (*before_sort)() noexcept = nullptr)
        : before_sort_(before_sort), consumer_(&TimingReporter::consume, this) {}
    ~TimingReporter() {
        state_.wait(State::Ready, std::memory_order_acquire);
        signal(State::Stop);
        consumer_.join();
    }

    // Only the post-settlement terminal call waits. While a report is in
    // flight, retain the previous coherent report and continue collecting.
    void publish(TimingReport &out, bool terminal = false) {
        if (terminal)
            state_.wait(State::Ready, std::memory_order_acquire);
        else if (state_.load(std::memory_order_acquire) != State::Idle)
            return;
        out = result_;
        job_ = samples;
        result_.sampled_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        signal(State::Ready);
        if (terminal) {
            state_.wait(State::Ready, std::memory_order_acquire);
            out = result_;
        }
    }
};
}
