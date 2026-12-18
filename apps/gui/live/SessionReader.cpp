#include "SessionArchive.hpp"
#include "recording/SegmentFormat.hpp"
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QRegularExpression>
#include <limits>

namespace trading_app_cli::live {
namespace {
using namespace segment;
struct Interrupted { const char *why; };
struct Cancelled {};
void check(bool valid, const char *why) {
    if (!valid)
        throw std::invalid_argument(why);
}
std::uint64_t count(QJsonValue v) {
    bool ok = false;
    auto n = v.toString().toULongLong(&ok);
    check(ok && v == QString::number(n),"Missing or invalid exact counter");
    return n;
}
void validateTerminal(const QJsonObject &body, Archive &a, bool ended, std::uint64_t command) {
    check(body["complete"].isBool() && count(body["steps"]) == a.steps && body["final"].isObject(),
          "Invalid terminal count or marker");
    const auto complete = body["complete"].toBool();
    const auto state = body["final"].toObject();
    if (complete) {
        check(ended && state["failed"] == false && state["connected"] == false &&
              state["feed_state"] == "Disconnected" && count(state["processed"]) == a.steps &&
              count(state["command_ack"]) == command && body["failure"] == "",
              "Terminal does not match final dispatch");
        const auto paper = state["paper"].toObject();
        check(!count(paper["pending"]) && !count(paper["reserved_cash"]) &&
              !count(paper["reserved_shares"]) && paper["state"] != "Running","Unsettled terminal");
    } else {
        check(!body["failure"].toString().isEmpty(),"Missing failure evidence");
        a.recording_loss = count(state["processed"]) != a.steps;
    }
    check(body.contains("envelopes") || a.metadata["source_mode"] == "injected_fixture",
          "Missing envelope evidence");
    if (body.contains("envelopes")) {
        const auto c = body["envelopes"].toObject();
        auto offered = count(c["offered"]), admitted = count(c["admitted"]), processed = count(c["processed"]);
        auto failed = count(c["failed"]), discarded = count(c["discarded"]), rejected = count(c["rejected"]);
        check(offered >= admitted && offered - admitted == rejected && processed <= admitted &&
              failed <= 1 && failed <= admitted - processed && admitted - processed - failed == discarded,
              "Envelope conservation mismatch");
        a.recording_loss |= failed || rejected || discarded || count(body["recorder_rejected"]);
        check(body["settlement"] == "settled" || (!complete && body["settlement"] == "unreconciled"),
              "Settlement evidence missing");
        check(!complete || !a.recording_loss, "False success after loss");
        if (!complete) {
            const auto last = count(body["last_command"]);
            check(last >= command && last - command <= 33 && body["outstanding_receipts"].isArray(),
                  "Invalid failure receipt range");
            for (auto v : body["outstanding_receipts"].toArray()) {
                auto o = v.toObject();
                auto id = count(o["id"]);
                if (id > command)
                    check(id == ++command && (o["status"] == "failed" || o["status"] == "cancelled" ||
                          o["status"] == "applied" || o["status"] == "rejected"), "Invalid failure receipt");
            }
            check(last == command,"Missing failure receipt");
            return;
        }
        check(body["undispatched"].isArray(),"Missing command settlement");
        for (auto v : body["undispatched"].toArray()) {
            auto o = v.toObject();
            check(count(o["id"]) == ++command && (o["status"] == "cancelled" ||
                  (!complete && o["status"] == "failed")),"Invalid command settlement");
        }
        check(command == count(body["last_command"]), "Missing command outcome");
    }
}
class Reader {
    Archive &a;
    const std::atomic<bool> *stop;
    const StepVisitor &visit;
    const QString root;
    Cursor cursor;
    bool legacy{}, ended{}, terminal{};
    std::uint64_t command{};
    void poll() const {
        if (stop && stop->load())
            throw Cancelled{};
    }
    QJsonObject next(QFile &file) {
        poll();
        ++a.record;
        const auto line = file.readLine(maxLine + 2);
        check(file.error() == QFile::NoError,"Read failed");
        check(std::size_t(line.size()) <= maxLine, "Oversized record");
        if (!line.endsWith('\n'))
            throw Interrupted{"Truncated record"};
        const auto object = QJsonDocument::fromJson(line).object();
        check(object["body"].isObject(),"Malformed frame");
        const auto body = object["body"].toObject();
        const auto expected = frame(encode(body),cursor.index,cursor.previous);
        if (!cursor.index)
            legacy = body["kind"] == "metadata";
        check((legacy ? encode(object) + '\n' : line) == expected.bytes,
              "Frame integrity, previous digest or index mismatch");
        cursor.advance(expected);
        return body;
    }
    void header(QFile &file) {
        auto body = next(file);
        if (legacy) {
            if (body["schema"] != 3 || (body.contains("market_data_policy") && body["market_data_policy"] != "R3"))
                throw UnsupportedArchive("Unsupported legacy schema or policy");
            check(body["symbol"].isString(),"Missing legacy symbol");
            a.metadata = body;
            return;
        }
        check(body["kind"] == "header","Missing segment header");
        if (cursor.part == 1) {
            a.metadata = body["metadata"].toObject();
            validateMetadata(a.metadata);
        }
        check(body == cursor.header(a.metadata),"Wrong segment, header, session or first dispatch");
    }
    void step(const QJsonObject &body) {
        const auto wire = body["input"].toObject();
        const bool enriched = !legacy && a.metadata["policies"].toObject()["market_data"] == "E1";
        if (!enriched) {
            const auto t = wire["trade"].toObject(), q = wire["quote"].toObject();
            check(!t.contains("buyer") && !t.contains("event_ns") && !q.contains("bid_atoms") &&
                  !q.contains("ask_atoms"), "Unexpected E1 fields");
        }
        const auto i = inputFromJson(wire);
        if (i.depth)
            check(!legacy && a.metadata.contains("depth_limit") && !i.quote && !i.trade &&
                  !i.configuration && (!i.depth->request.id ||
                  i.depth->request.limit==a.metadata["depth_limit"].toInt()),"Invalid depth evidence");
        if (i.kind == Input::Kind::Rolling)
            check(!legacy && a.metadata["policies"].toObject()["analytics"] == "E2-1" &&
                  i.period >= 1 && i.period <= 10000, "Invalid rolling VWAP command");
        check(i.sequence == cursor.steps + 1 && body["output"].isObject() && body["commit"].isObject(),
              "Missing dispatch, output or state");
        // Guard historical inputs before chrono operations that round up to a minute.
        constexpr auto latest = INT64_MAX - 120'000'000'000LL;
        check(i.time.time_since_epoch().count() <= latest && i.clock_ns >= 0 && i.receipt_ns >= 0 &&
              (!i.quote || i.quote->receipt_ns >= 0) &&
              (!i.trade || i.trade->time.time_since_epoch().count() <= latest) &&
              (!i.receipt_utc || i.receipt_utc->time_since_epoch().count() <= latest),
              "Unsupported clock range");
        if (!legacy) {
            check(!ended && inputJson(i, enriched ? MarketPolicy::E1 : MarketPolicy::R3D) == wire && (!body.contains("processing_ns") ||
                  count(body["processing_ns"]) <= INT64_MAX), "Invalid or incomplete input evidence");
            if (i.command_id) {
                check(i.command_id == ++command && (i.kind == Input::Kind::Start || i.kind == Input::Kind::Stop ||
                      i.kind == Input::Kind::Indicator || i.kind == Input::Kind::Rolling), "Command sequence mismatch");
            }
            ended = i.kind == Input::Kind::End;
        }
        if (i.kind == Input::Kind::Gap)
            ++a.gaps;
        if (i.discarded_batch)
            ++a.discarded_batches;
        a.market_loss = a.gaps || a.discarded_batches;
        if (visit)
            visit(body,a);
        a.steps = ++cursor.steps;
        a.last_segment = cursor.part;
        ++cursor.count;
    }
    void manifest(const QString &outcome) {
        QFile file(root + ".manifest");
        if (!file.open(QIODevice::ReadOnly))
            throw Interrupted{"Final manifest missing or unreadable"};
        const auto expected = cursor.manifest(a.metadata["session"].toString(),outcome);
        check(next(file) == expected && file.atEnd(),"Invalid manifest or trailing content");
        // Only the root's reserved part namespace belongs to this session.
        const QFileInfo info(root);
        QDirIterator entries(info.absolutePath(), QDir::Files | QDir::Hidden | QDir::System);
        const auto prefix = info.fileName() + ".part-";
        while (entries.hasNext()) {
            poll();
            entries.next();
            if (entries.fileName().startsWith(prefix)) {
                const auto n = count(entries.fileName().mid(prefix.size()));
                check(n >= 2 && n <= cursor.part,"Unexpected duplicate or trailing segment");
            }
        }
    }
  public:
    Reader(Archive &out, const std::atomic<bool> *cancel, const StepVisitor &visitor)
        : a(out), stop(cancel), visit(visitor), root(QString::fromStdString(a.path)) {}
    void run() {
        for (;;) {
            poll();
            a.segment = cursor.part;
            a.record = 0;
            QFile file(path(root,cursor.part));
            if (!file.open(QIODevice::ReadOnly))
                throw Interrupted{"Missing or unreadable segment"};
            check(file.size() <= qint64(maxBytes),"Oversized segment");
            header(file);
            bool sealed = false;
            while (!file.atEnd()) {
                auto body = next(file);
                if (body.contains("required"))
                    throw UnsupportedArchive("Unsupported required extension");
                if (!terminal && body["kind"] == "step") {
                    step(body);
                } else if (!terminal && body["kind"] == "terminal") {
                    if (legacy)
                        check(body["complete"] == true && count(body["steps"]) == a.steps,"Invalid legacy terminal");
                    else
                        validateTerminal(body,a,ended,command);
                    a.terminal = body;
                    terminal = true;
                    ++cursor.count;
                } else if (!legacy && body["kind"] == "seal") {
                    const QString outcome = !terminal ? "continue" :
                        a.terminal["complete"].toBool() ? "complete" : "failed";
                    check(cursor.count && body == cursor.seal(outcome) && file.atEnd(),
                          "Invalid seal, range, count or trailing bytes");
                    sealed = true;
                    a.segments = cursor.part;
                    if (terminal)
                        manifest(outcome);
                    break;
                } else {
                    throw std::invalid_argument("Invalid record order or terminal");
                }
            }
            check(file.error() == QFile::NoError, "Segment read failed");
            if ((!legacy && !sealed) || (legacy && !terminal))
                throw Interrupted{"Missing seal or terminal"};
            if (terminal)
                break;
            cursor.rotate();
        }
        a.digest = cursor.previous;
        a.segments = cursor.part;
        a.integrity = a.recording_loss ? Integrity::KnownLoss :
            a.terminal["complete"].toBool() ? Integrity::Complete : Integrity::Failed;
        a.reason = a.recording_loss ? "Known loss in failed session" :
            a.complete() ? "Structure verified" : "Recorded processing failure";
    }
};
}
Archive recoverArchive(const std::string &path, const std::atomic<bool> *stop, const StepVisitor &verified) {
    Archive out;
    out.path = path;
    try {
        Reader(out,stop,verified).run();
    } catch (const Cancelled &) {
        out.integrity = Integrity::Cancelled;
        out.reason = "Review cancelled";
    } catch (const UnsupportedArchive &e) {
        out.integrity = Integrity::Unsupported;
        out.reason = e.what();
    } catch (const Interrupted &e) {
        out.integrity = QFile::exists(QString::fromStdString(path)+".manifest") ?
            Integrity::Corrupt : Integrity::Prefix;
        out.reason = e.why;
    } catch (const std::invalid_argument &e) {
        out.integrity = Integrity::Corrupt;
        out.reason = e.what();
    }
    return out;
}
Archive loadArchive(const std::string &path, const std::atomic<bool> *stop) {
    auto a = recoverArchive(path,stop);
    if (a.integrity == Integrity::Unsupported)
        throw UnsupportedArchive(a.reason);
    if (!a.complete())
        throw std::invalid_argument(a.reason);
    return a;
}
void visitSteps(const Archive &archive, const StepVisitor &visitor, const std::atomic<bool> *stop) {
    check(archive.complete(),"Incomplete session");
    auto actual = recoverArchive(archive.path,stop,visitor);
    check(actual.complete() && actual.digest == archive.digest && actual.metadata == archive.metadata &&
          actual.terminal == archive.terminal && actual.steps == archive.steps,"Recording changed during review");
}

bool exportRecordingFiles(const QString &source, const QString &destination) {
    // QFile::copy refuses existing files. Publish the completion evidence last.
    try {
        const auto a = loadArchive(source.toStdString());
        if (QFile::exists(destination + ".manifest"))
            return false;
        for (std::uint64_t n = 1; n <= a.segments; ++n)
            if (!QFile::copy(segment::path(source,n),segment::path(destination,n)))
                return false;
        if (a.metadata["schema"] == 4 && !QFile::copy(source+".manifest",destination+".manifest"))
            return false;
        return loadArchive(destination.toStdString()).digest == a.digest;
    } catch (...) {
        return false;
    }
}
}
