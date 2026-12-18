#pragma once
#include <atomic>
#include <cstdint>
#include <blockingconcurrentqueue.h>
#include <chrono>
#include <optional>
#include <functional>
#include <stdexcept>

namespace trading_app_cli::live {
template <class T> class LiveEventQueue {
  public:
    explicit LiveEventQueue(std::size_t capacity, std::function<void(bool)> onReject = {})
        : queue_(capacity + 64), capacity_(capacity), onReject_(std::move(onReject)) {
        if (!capacity)
            throw std::invalid_argument("queue capacity must be positive");
    }
    bool push(T item) {
        if (closed_.load())
            return reject(false);
        auto count = count_.load();
        do {
            if (count >= capacity_)
                return reject(true);
        } while (!count_.compare_exchange_weak(count, count + 1));
        auto bytes=weight(item);
        if (bytes>byteLimit) {
            --count_;
            return reject(true);
        }
        if (bytes && bytes_.fetch_add(bytes)>byteLimit-bytes) {
            bytes_-=bytes;
            --count_;
            return reject(true);
        }
        auto high = high_.load();
        while (high < count + 1 && !high_.compare_exchange_weak(high, count + 1)) {
        }
        try {
            if (queue_.enqueue(std::optional<T>{std::move(item)})) {
                ++admitted_;
                return true;
            }
        } catch (...) {
            if (bytes) bytes_-=bytes;
            --count_;
            reject(false);
            throw;
        }
        if (bytes) bytes_-=bytes;
        --count_;
        return reject(false);
    }
    bool pop(T &item, std::chrono::milliseconds timeout = std::chrono::milliseconds(50)) {
        std::optional<T> value;
        if (!queue_.wait_dequeue_timed(value, timeout))
            return false;
        if (!value) {
            wake_pending_ = false;
            return false;
        }
        --count_;
        if (auto bytes=weight(*value)) bytes_-=bytes;
        item = std::move(*value);
        return true;
    }
    void wake() noexcept {
        if (!closed_ && !wake_pending_.exchange(true) && !notify())
            wake_pending_ = false;
    }
    void close() noexcept {
        if (!closed_.exchange(true))
            notify();
    }
    std::uint64_t admitted() const { return admitted_.load(); }
    std::uint64_t rejected() const { return rejected_.load(); }
    bool closed() const noexcept { return closed_.load(); }
    bool drained() const { return closed_.load() && count_.load() == 0; }
    std::size_t highWater() const { return high_.load(); }
    std::size_t depth() const { return count_.load(); }

  private:
    // Aggregate bound supplements slot count for variable-size envelopes and records.
    static constexpr std::size_t byteLimit=64*1024*1024;
    std::atomic<std::size_t> bytes_{};
    static std::size_t weight(const T &item) {
        if constexpr (requires { item.queueBytes(); }) return item.queueBytes();
        else return 0;
    }
    moodycamel::BlockingConcurrentQueue<std::optional<T>> queue_;
    std::size_t capacity_;
    std::function<void(bool)> onReject_;
    std::atomic<std::uint64_t> admitted_{0}, rejected_{0};
    bool reject(bool full) {
        ++rejected_;
        if (onReject_)
            onReject_(full);
        return false;
    }
    bool notify() noexcept {
        try {
            return queue_.enqueue(std::nullopt);
        } catch (...) {
            return false;
        }
    }
    std::atomic<std::size_t> count_{0}, high_{0};
    std::atomic<bool> closed_{false}, wake_pending_{false};
};
}
