#pragma once
#include "core/Types.hpp"
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace trading_app_cli::live {
struct DepthConfig {
    bool enabled{};
    int limit{1000};
    void validate() const {
        if (limit < 1 || limit > 7500) throw std::invalid_argument("Depth limit outside 1..7500");
    }
};
struct DepthLevel {
    Price price;
    std::int64_t atoms{};
    bool operator==(const DepthLevel &) const = default;
};
struct DepthRequest {
    std::uint64_t epoch{}, generation{}, id{};
    int limit{};
    bool operator==(const DepthRequest &) const = default;
};
// The owner replaces or cancels one intent. The Qt thread never touches the book.
class DepthMailbox {
    std::mutex mutex_;
    DepthRequest request_;
  public:
    void set(DepthRequest r) { std::lock_guard lock(mutex_); request_ = r; }
    DepthRequest get() { std::lock_guard lock(mutex_); return request_; }
};
enum class DepthKind { Delta, Snapshot, RestError, Malformed, Ack, Denied };
struct DepthEvent {
    DepthKind kind{};
    DepthRequest request{}; // stream observations carry epoch and generation only
    std::uint64_t first{}, last{}, event_ms{};
    int http{}, retry_seconds{};
    std::size_t bytes{};
    std::vector<DepthLevel> bids, asks;
};
using DepthMessage = std::shared_ptr<const DepthEvent>;
enum class DepthPhase { Disconnected, Buffering, Pending, Aligning, Live, Recovering, Failed };
enum class DepthFault { None, Malformed, Gap, Conflict, OldSnapshot, Http, Timeout, Buffer,
                        Crossed, Locked, Boundary, Capacity, Resource, Subscription };
const char *name(DepthPhase);
const char *name(DepthFault);
struct DepthStatus {
    DepthPhase phase{};
    DepthFault fault{};
    std::uint64_t epoch{}, generation{}, request_id{}, local{}, snapshot{}, recoveries{}, duplicates{};
    std::uint64_t failed_first{}, failed_last{}, expected{};
    std::size_t events{}, levels{}, bytes{};
    int retries{};
    std::int64_t receipt{}, deadline{}, retry_at{};
    bool fresh(std::int64_t now) const {
        return phase == DepthPhase::Live && receipt >= 0 && now >= receipt && now - receipt <= 2000000000;
    }
};
class DepthSync {
  public:
    using Consumer = std::function<DepthFault(const DepthEvent &)>;
    explicit DepthSync(int limit) : limit_(limit) { DepthConfig{true,limit}.validate(); }
    void connect(std::uint64_t epoch, std::int64_t now);
    void disconnect();
    void tick(std::int64_t now);
    void receive(DepthMessage, std::int64_t receipt, std::int64_t now, const Consumer &);
    const DepthStatus &status() const { return s_; }
    DepthRequest pending() const;
    static constexpr std::size_t maxEvents=256, maxLevels=32768, maxBytes=1024*1024,
                                 maxDelta=2048, maxPayload=256*1024, maxSnapshot=1024*1024;
  private:
    struct Buffered { DepthMessage event; std::int64_t receipt; };
    int limit_;
    DepthStatus s_;
    DepthMessage previous_;
    std::vector<Buffered> buffer_;
    void clear();
    void request(std::int64_t);
    void recover(DepthFault, std::int64_t, const DepthEvent * = nullptr);
    bool advance(const Buffered &, std::int64_t, const Consumer &);
};
}
