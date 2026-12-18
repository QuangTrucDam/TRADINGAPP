#pragma once
#include "live/LiveProcessor.hpp"
#include "live/Performance.hpp"
#include "recording/SessionRecorder.hpp"
#include <QJsonObject>
#include <atomic>
#include <functional>
#include <memory>
namespace trading_app_cli::live {
QJsonObject configurationJson(const SessionConfiguration &);
SessionConfiguration configurationFromJson(const QJsonObject &);
QJsonObject inputJson(const Input &, MarketPolicy market = MarketPolicy::E1);
Input inputFromJson(const QJsonObject &);
struct UnsupportedArchive : std::invalid_argument { using std::invalid_argument::invalid_argument; };
QJsonObject recordingMetadata(const QJsonObject &source);
void validateMetadata(const QJsonObject &);
QJsonObject resultJson(const ProcessingResult &, bool legacy = false);
QJsonObject stateJson(const ProcessorState &, bool legacy = false);
QByteArray encodeStep(const Input &, const ProcessingResult &, const ProcessorState &,
                      std::optional<std::int64_t> processing_ns);
enum class Integrity { Complete, Prefix, KnownLoss, Failed, Corrupt, Unsupported, Cancelled };
struct Archive {
    std::string path, reason;
    Integrity integrity{Integrity::Prefix};
    QByteArray digest;
    std::uint64_t steps{}, segments{}, last_segment{}, segment{}, record{}, gaps{}, discarded_batches{};
    bool market_loss{}, recording_loss{};
    bool complete() const { return integrity == Integrity::Complete; }
    QJsonObject metadata, terminal;

};
class ArchiveWriter {
  public:
    ArchiveWriter(const std::string &path, QJsonObject metadata, RecorderOptions options = {},
                  FailureState *failure = nullptr);
    void step(const Input &, const ProcessingResult &, const ProcessorState &,
              std::optional<std::int64_t> processing_ns = {});
    void finish(const ProcessorState &, const Snapshot *snapshot = nullptr);
    void join() { recorder_.join(); }
    RecordingProgress progress() const { return recorder_.progress(); }
    bool failed() const { return recorder_.failed(); }
    bool done() const { return recorder_.done(); }
    std::size_t highWater() const;
    std::size_t depth() const { return recorder_.depth(); }
    std::uint64_t overflows() const { return recorder_.overflows(); }

  private:
    void write(QJsonObject, RecordType);
    SessionRecorder recorder_;
    bool ended_{}, closed_{};
};
using StepVisitor = std::function<void(const QJsonObject &, const Archive &)>;
Archive recoverArchive(const std::string &, const std::atomic<bool> *stop = nullptr,
                       const StepVisitor &verified = {});
void visitSteps(const Archive &, const StepVisitor &, const std::atomic<bool> *stop = nullptr);
Archive loadArchive(const std::string &path, const std::atomic<bool> *stop = nullptr);
struct ReviewResult {
    bool passed{}, cancelled{}, authoritative{};
    std::string message, report;
    ProcessorState state;
    std::uint64_t steps{}, executions{};
    TimingSummary processing;
    double elapsed_seconds{};
};
ReviewResult decisionReplay(const Archive &, double speed = 0, std::atomic<bool> *stop = nullptr,
                            const std::function<void(const ProcessorState &)> &progress = {});
ReviewResult ledgerAudit(const Archive &, std::atomic<bool> *stop = nullptr);
ReviewResult reviewRecording(const std::string &, double speed, std::atomic<bool> *stop, bool ledgerFirst = false);
bool exportRecordingFiles(const QString &source, const QString &destination);
QString replayPerformanceMarkdown(const Archive &, const ReviewResult &);
}
