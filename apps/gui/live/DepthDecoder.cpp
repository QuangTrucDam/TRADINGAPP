#include "ProviderNormalizer.hpp"
#include <charconv>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
namespace trading_app_cli::live {
namespace {
// Spot depth has a flat object with numeric IDs and arrays of ASCII decimals.
// Validate integer tokens before conversion (Qt also accepts rounded JSON reals).
std::uint64_t token(const std::string &raw,const char *field) {
    auto key='"'+std::string(field)+'"';
    auto pos=raw.find(key);
    if (pos==raw.npos || raw.find(key,pos+1)!=raw.npos) throw std::invalid_argument("depth key");
    auto i=raw.find(':',pos+key.size());
    if (i==raw.npos) throw std::invalid_argument("depth field");
    i=raw.find_first_not_of(" \t\r\n",i+1);
    if (i==raw.npos) throw std::invalid_argument("depth token");
    std::uint64_t n{};
    auto [end,ec]=std::from_chars(raw.data()+i,raw.data()+raw.size(),n);
    if (ec!=std::errc{} || !n || end==raw.data()+raw.size() ||
        std::string_view(",} \t\r\n").find(*end)==raw.npos) throw std::invalid_argument("depth id");
    return n;
}
void rows(std::vector<DepthLevel> &out,QJsonValue field,bool snapshot,std::size_t limit) {
    if (!field.isArray() || std::size_t(field.toArray().size())>limit)
        throw std::invalid_argument("depth levels");
    auto array=field.toArray();
    out.reserve(array.size());
    for (const auto &v:array) {
        const auto row=v.toArray();
        if (row.size()!=2) throw std::invalid_argument("depth row");
        DepthLevel l{{decimalAtoms(row[0].toString(),4)},decimalAtoms(row[1].toString(),8)};
        if (!l.price.units || (!l.atoms && snapshot)) throw std::invalid_argument("depth zero");
        out.push_back(l);
    }
}
}
DepthEvent decodeDepth(const std::string &raw,DepthRequest request,int http,int retry) {
    DepthEvent e;
    e.request=request;
    e.bytes=raw.size();
    e.http=http;
    e.retry_seconds=retry;
    const bool rest=request.id!=0;
    e.kind=rest ? DepthKind::RestError : DepthKind::Malformed;
    if ((rest && (http!=200 || request.limit<1 || request.limit>7500)) ||
        raw.size()>(rest ? DepthSync::maxSnapshot : DepthSync::maxPayload) ||
        raw.find('\\')!=raw.npos) return e;
    try {
        // A duplicate array key could otherwise silently hide a malformed level.
        for (auto key : {rest ? "\"bids\"" : "\"b\"",rest ? "\"asks\"" : "\"a\"",
                         "\"e\"","\"s\""}) {
            auto pos=raw.find(key);
            if (pos!=raw.npos && raw.find(key,pos+1)!=raw.npos) return e;
        }
        const auto o=QJsonDocument::fromJson(QByteArray::fromStdString(raw)).object();
        auto get=[&](const char *k) {
            if (!o[k].isDouble()) throw std::invalid_argument("depth number");
            return token(raw,k);
        };
        if (rest) {
            e.last=get("lastUpdateId");
        } else {
            if (o["e"]!="depthUpdate" || o["s"]!="BTCUSDT") return e;
            e.first=get("U");
            e.last=get("u");
            e.event_ms=get("E");
            if (e.first>e.last || e.event_ms>9000000000000ULL) return e;
        }
        rows(e.bids,o[rest?"bids":"b"],rest,rest?request.limit:DepthSync::maxDelta);
        rows(e.asks,o[rest?"asks":"a"],rest,rest?request.limit:DepthSync::maxDelta-e.bids.size());
        e.kind=rest ? DepthKind::Snapshot : DepthKind::Delta;
    } catch (const std::bad_alloc &) { throw; }
      catch (const std::exception &) { e.bids.clear(); e.asks.clear(); }
    return e;
}
}
