#pragma once
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdint>

namespace trading_app_cli::live::segment {
inline constexpr std::size_t maxLine = 1024 * 1024;
inline constexpr std::size_t maxBytes = 64 * 1024 * 1024;
inline QString path(const QString &root, std::uint64_t part) {
    return part == 1 ? root : root + ".part-" + QString::number(part);
}
inline QByteArray encode(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
struct Frame {
    QByteArray bytes, hash;
};
inline Frame frame(const QByteArray &body, std::uint64_t index, const QByteArray &previous) {
    auto raw = "{\"body\":" + body + ",\"index\":\"" + QByteArray::number(index) +
               "\",\"previous\":\"" + previous + "\"}";
    auto hash = QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toHex();
    raw.chop(1);
    raw += ",\"sha256\":\"" + hash + "\"}\n";
    return {std::move(raw), std::move(hash)};
}
// Index includes headers and seals. Dispatch counts only processor steps.
struct Cursor {
    std::uint64_t part{1}, index{}, steps{}, count{}, first{1};
    QByteArray previous = QByteArray(64,'0');
    QJsonObject header(const QJsonObject &metadata) const {
        return {{"kind","header"}, {"segment",QString::number(part)}, {"first",QString::number(first)},
                {"metadata",metadata}};
    }
    QJsonObject seal(const QString &outcome) const {
        return {{"kind","seal"}, {"segment",QString::number(part)}, {"records",QString::number(count)},
                {"first",QString::number(first)}, {"last",QString::number(steps)}, {"outcome",outcome}};
    }
    QJsonObject manifest(const QString &session, const QString &outcome) const {
        return {{"schema",4}, {"kind","manifest"}, {"segments",QString::number(part)},
                {"session",session}, {"steps",QString::number(steps)}, {"outcome",outcome}};
    }
    void advance(const Frame &f) {
        previous = f.hash;
        ++index;
    }
    void rotate() {
        ++part;
        first = steps + 1;
        count = 0;
    }
};
}
