#include "SessionRecorder.hpp"
#include "SegmentFormat.hpp"
#include <QSaveFile>
#include <QFile>
#include <cstdio>
#include <memory>

namespace trading_app_cli::live {
namespace {
struct Limit {};
struct IO {};
using namespace segment;

// Only the consumer thread touches files, digest state and the manifest.
class SegmentWriter {
    const QString root_;
    const RecorderOptions &options_;
    std::atomic<std::uint64_t> &written_, &flushed_;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file_{nullptr, &std::fclose};
    Cursor cursor_;
    QJsonObject metadata_;
    std::size_t bytes_{};
    QString outcome_;

    void point(DiskStage stage) const {
        if (options_.fault)
            options_.fault(stage);
    }
    void put(const Frame &f, bool step = false) {
        const auto size = std::size_t(f.bytes.size());
        if (size > maxLine || size > options_.limit - bytes_)
            throw Limit{};
        point(DiskStage::Write);
        if (std::fwrite(f.bytes.constData(),1,size,file_.get()) != size || std::ferror(file_.get()))
            throw IO{};
        if (step)
            ++written_;
        point(DiskStage::Flush);
        if (std::fflush(file_.get()))
            throw IO{};
        if (step)
            ++flushed_;
        bytes_ += size;
        cursor_.advance(f);
    }
    void open() {
        point(DiskStage::Open);
        file_.reset(std::fopen(path(root_,cursor_.part).toStdString().c_str(),"wbx"));
        if (!file_)
            throw IO{};
        bytes_ = 0;
        put(frame(encode(cursor_.header(metadata_)),cursor_.index,cursor_.previous));
    }
    void seal(const QString &outcome) {
        put(frame(encode(cursor_.seal(outcome)),cursor_.index,cursor_.previous));
        point(DiskStage::Close);
        if (std::fclose(file_.release()))
            throw IO{};
    }
    bool tryRecord(const Record &r, const QString &outcome) {
        const bool step = r.type == RecordType::Step;
        const auto f = frame(r.body,cursor_.index,cursor_.previous);
        if (std::size_t(f.bytes.size()) > maxLine)
            throw Limit{};
        auto next = cursor_;
        next.advance(f);
        ++next.count;
        if (step)
            ++next.steps;
        const auto trailer = frame(encode(next.seal(outcome)),next.index,next.previous);
        if (std::size_t(f.bytes.size() + trailer.bytes.size()) > options_.limit - bytes_)
            return false;
        put(f,step);
        cursor_ = next;
        return true;
    }
  public:
    SegmentWriter(const std::filesystem::path &root, const RecorderOptions &options,
                  std::atomic<std::uint64_t> &written, std::atomic<std::uint64_t> &flushed)
        : root_(QString::fromStdString(root.string())), options_(options), written_(written), flushed_(flushed) {
        if (options.limit > maxBytes || !options.limit)
            throw Limit{};
        if (!root.parent_path().empty())
            std::filesystem::create_directories(root.parent_path());
        if (QFile::exists(root_ + ".manifest"))
            throw IO{};
    }
    void consume(const Record &r) {
        if (options_.beforeWrite)
            options_.beforeWrite();
        if (r.type == RecordType::Metadata && !cursor_.index) {
            metadata_ = QJsonDocument::fromJson(r.body).object();
            open();
            return;
        }
        if (!file_ || r.type == RecordType::Metadata || !outcome_.isEmpty())
            throw IO{};
        const QString outcome = r.type == RecordType::Step ? "continue" :
                                r.type == RecordType::Complete ? "complete" : "failed";
        if (!tryRecord(r,outcome)) {
            if (!cursor_.count)
                throw Limit{};
            seal("continue");
            point(DiskStage::Rotate);
            cursor_.rotate();
            open();
            if (!tryRecord(r,outcome))
                throw Limit{};
        }
        if (r.type != RecordType::Step)
            outcome_ = outcome;
    }
    void finish() {
        if (!file_)
            return;
        // A producer that vanished without a terminal can leave only an open prefix.
        if (outcome_.isEmpty()) {
            if (std::fclose(file_.release()))
                throw IO{};
            return;
        }
        seal(outcome_);
        auto m = cursor_.manifest(metadata_["session"].toString(),outcome_);
        auto bytes = frame(encode(m),cursor_.index,cursor_.previous).bytes;
        point(DiskStage::ManifestOpen);
        QSaveFile manifest(root_ + ".manifest");
        if (!manifest.open(QIODevice::WriteOnly) || manifest.write(bytes) != bytes.size() || !manifest.flush())
            throw IO{};
        point(DiskStage::ManifestCommit);
        if (!manifest.commit())
            throw IO{};
    }
};
}

void SessionRecorder::fail(FailureCause cause) noexcept {
    if (failure_)
        failure_->report(cause);
    failed_ = true;
}

SessionRecorder::SessionRecorder(const std::filesystem::path &path, RecorderOptions options,
                                 FailureState *failure)
    : failure_(failure), queue_(options.capacity) {
    writer_ = std::thread([this, path, options = std::move(options)]() noexcept {
        try {
            SegmentWriter writer(path,options,written_,flushed_);
            Record record;
            while (!queue_.drained())
                if (queue_.pop(record))
                    writer.consume(record);
            if (failure_record_)
                writer.consume(*failure_record_);
            writer.finish();
        } catch (Limit) {
            fail(FailureCause::RecorderLimit);
        } catch (const std::bad_alloc &) {
            fail(FailureCause::Resource);
        } catch (...) {
            fail(FailureCause::RecorderIO);
        }
        done_ = true;
    });
}
SessionRecorder::~SessionRecorder() { join(); }
void SessionRecorder::join() {
    close();
    if (writer_.joinable())
        writer_.join();
}
RecordingProgress SessionRecorder::progress() const {
    return {produced_,admitted_,written_,flushed_};
}
bool SessionRecorder::append(Record record) {
    const bool step = record.type == RecordType::Step;
    if (step)
        ++produced_;
    if (std::size_t(record.body.size()) > segment::maxLine) {
        fail(FailureCause::RecorderLimit);
        return false;
    }
    if (record.type == RecordType::Failed) {
        if (queue_.closed() || failure_record_)
            return false;
        failure_record_ = std::move(record);
        return true;
    }
    if (failed_)
        return false;
    if (queue_.push(std::move(record))) {
        if (step)
            ++admitted_;
        return true;
    }
    fail(FailureCause::RecorderFull);
    return false;
}
}
