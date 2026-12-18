#pragma once
#include "live/LiveFailure.hpp"
#include "marketdata/live/LiveEventQueue.hpp"
#include <QByteArray>
#include <filesystem>
#include <thread>

namespace trading_app_cli::live {
enum class DiskStage { Open, Write, Flush, Close, Rotate, ManifestOpen, ManifestCommit };
struct RecorderOptions {
    std::size_t capacity{4096}, limit{64 * 1024 * 1024};
    std::function<void()> beforeWrite;
    std::function<void(DiskStage)> fault;
};
enum class RecordType { Metadata, Step, Complete, Failed };
struct Record {
    QByteArray body;
    RecordType type{};
    std::size_t queueBytes() const { return std::size_t(body.size()); }
};
class SessionRecorder {
  public:
    explicit SessionRecorder(const std::filesystem::path &path, RecorderOptions options = {},
                             FailureState *failure = nullptr);
    ~SessionRecorder();
    bool append(Record);
    void close() noexcept { queue_.close(); }
    void join();
    bool failed() const { return failed_.load(); }
    bool done() const { return done_.load(); }
    std::size_t highWater() const { return queue_.highWater(); }
    std::size_t depth() const { return queue_.depth(); }
    std::uint64_t overflows() const { return queue_.rejected(); }
    RecordingProgress progress() const;

  private:
    void fail(FailureCause cause) noexcept;
    FailureState *failure_;
    LiveEventQueue<Record> queue_;
    std::atomic<std::uint64_t> produced_{}, admitted_{}, written_{}, flushed_{};
    // Published by the sole producer before close(), consumed after drained().
    std::optional<Record> failure_record_;
    std::atomic<bool> failed_{false}, done_{false};
    std::thread writer_;
};
}
