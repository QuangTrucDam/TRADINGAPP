#include "ProviderStreamClient.hpp"
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSslSocket>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>
#include <QWebSocket>
#include <algorithm>
#include <exception>
#include <stdexcept>
namespace trading_app_cli::live {
namespace {
const char *socketFailure(QAbstractSocket::SocketError error) {
    switch (error) {
    case QAbstractSocket::HostNotFoundError:
        return "DNS lookup failed";
    case QAbstractSocket::ConnectionRefusedError:
        return "connection refused";
    case QAbstractSocket::RemoteHostClosedError:
        return "server closed the connection";
    case QAbstractSocket::SocketTimeoutError:
        return "socket timed out";
    case QAbstractSocket::NetworkError:
        return "network error";
    case QAbstractSocket::SslHandshakeFailedError:
        return "TLS handshake failed";
    case QAbstractSocket::ProxyAuthenticationRequiredError:
        return "proxy authentication required";
    default:
        return "WebSocket error";
    }
}
} // namespace

void runProviderStream(const Configuration &config, LiveEventQueue<Envelope> &queue, std::atomic<bool> &stop,
                       std::atomic<bool> &overflow, std::chrono::steady_clock::time_point origin,
                       const std::string &loopback_test_endpoint, const ProviderFixture *fixture,
                       FailureState *failure,
                       const std::atomic<std::uint64_t> *verified_epoch, DepthMailbox *depth) {
    QUrl test_url(QString::fromStdString(loopback_test_endpoint));
    if (!loopback_test_endpoint.empty() &&
        (test_url.scheme() != "ws" || test_url.host() != "127.0.0.1" || !test_url.userInfo().isEmpty()))
        throw std::invalid_argument("Test transport override must use loopback ws");
    const bool local = !loopback_test_endpoint.empty();
    if ((fixture && !local) ||
        (local && config.provider == Provider::Finnhub &&
         (!fixture || fixture->http_port <= 0 || fixture->http_port > 65535 || !config.api_key.empty())))
        throw std::invalid_argument("Finnhub fixtures require loopback HTTP and empty credentials");

    config.depth.validate();
    if (config.depth.enabled && (!depth || config.provider!=Provider::Binance || config.symbol!="BTCUSDT" ||
        (local && (!fixture || fixture->http_port<=0 || fixture->http_port>65535))))
        throw std::invalid_argument("Invalid depth transport");

    using Clock = std::chrono::steady_clock;
    const auto stream_symbol = QString::fromStdString(config.symbol).toLower();
    std::uint64_t sequence = 0, epoch = 0;
    RetryBudget budget;
    bool rest_requested = false;
    auto last_ping = Clock::now();
    QEventLoop loop;
    struct Receipt {
        Clock::time_point steady{Clock::now()};
        EventTime utc{utcNow()};
    };
    auto send = [&](Envelope::Kind kind, std::string text = {}, Receipt receipt = {},
                    DepthRequest identity = {}, int status = 0, int retry_after = 0) {
        Envelope e{
            ++sequence,
            std::chrono::duration_cast<std::chrono::nanoseconds>(receipt.steady - origin).count(),
            receipt.utc, kind, std::move(text)};
        e.epoch = epoch;
        e.request = identity;
        e.http = status;
        e.retry_seconds = retry_after;
        e.enqueued_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - origin)
                .count();
        if (!queue.push(std::move(e))) {
            overflow = true;
            stop = true;
            loop.quit();
        }
    };
    if (!stop && !local && !QSslSocket::supportsSsl()) {
        send(Envelope::Kind::Rejected, "Qt has no usable TLS backend for secure WebSocket connections");
        queue.close();
        return;
    }

    while (!stop) {
        // An attempt owns its senders. Even queued work cannot cross into the next attempt.
        QNetworkAccessManager rest;
        QWebSocket socket;
        auto maximum=config.depth.enabled ? DepthSync::maxPayload : 64*1024;
        socket.setMaxAllowedIncomingMessageSize(maximum);
        socket.setMaxAllowedIncomingFrameSize(maximum);
        QTimer clock, retry, bidask;
        retry.setSingleShot(true);
        QPointer<QNetworkReply> reference, quote, snapshot;
        DepthRequest sent;
        const auto opened = Clock::now();
        bool waiting_pong = false, recovering = false, reopen = false;
        std::exception_ptr error;
        auto fail = [&](FailureCause cause) noexcept {
            if (!error)
                error = std::current_exception();
            if (failure)
                failure->report(cause);
            stop = true;
            loop.quit();
        };
        auto dispatch = [&](auto &&operation) noexcept {
            if (stop) {
                loop.quit();
                return;
            }
            if (recovering)
                return;
            try {
                operation();
            } catch (const std::bad_alloc &) {
                fail(FailureCause::Resource);
            } catch (...) {
                fail(FailureCause::Transport);
            }
        };
        auto guarded = [&dispatch](auto operation) {
            return [&dispatch, operation]() noexcept { dispatch(operation); };
        };
        auto request = [&](const QString &path) {
            QUrl url("https://finnhub.io");
            if (local) {
                url.setScheme("http");
                url.setHost("127.0.0.1");
                url.setPort(fixture->http_port);
            }
            url.setPath(path);
            QUrlQuery query;
            query.addQueryItem("symbol", QString::fromStdString(config.symbol));
            url.setQuery(query);
            QNetworkRequest req(url);
            req.setTransferTimeout(10000);
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
            req.setRawHeader("X-Finnhub-Token", QByteArray::fromStdString(config.api_key));
            auto *reply = rest.get(req);
            reply->setReadBufferSize(65536);
            return reply;
        };
        QUrl url(config.provider == Provider::Binance
                     ? (!budget.alternate() ? "wss://data-stream.binance.vision:443/ws"
                                          : "wss://stream.binance.com:443/ws")
                     : "wss://ws.finnhub.io");
        if (!loopback_test_endpoint.empty())
            url = test_url;
        if (config.provider == Provider::Binance) {
            url.setPath(QStringLiteral("/ws/") + stream_symbol + QStringLiteral("@trade"));
        } else {
            url.setPath(QStringLiteral("/"));
            const auto token = QUrl::toPercentEncoding(QString::fromStdString(config.api_key));
            url.setQuery(QStringLiteral("token=") + QString::fromLatin1(token), QUrl::StrictMode);
        }
        auto cancel = [&] {
            bidask.stop();
            for (auto *pending : {&reference, &quote, &snapshot}) {
                if (*pending) {
                    auto *reply = pending->data();
                    pending->clear();
                    if (reply->isRunning())
                        reply->abort();
                    reply->deleteLater();
                }
            }
        };
        auto recover = [&](const std::string &cause) {
            if (recovering || stop)
                return;
            recovering = true;
            const auto &reason = cause;
            send(Envelope::Kind::Gap, reason);
            loop.quit();
            if (stop)
                return;
            if (!budget.retry(epoch, verified_epoch ? verified_epoch->load() : 0)) {
                send(Envelope::Kind::Rejected, "Reconnect attempts exhausted. Last failure: " + reason);
                stop = true;
                loop.quit();
                return;
            }
            reopen = true;
        };
        auto onSocketError = [&](QAbstractSocket::SocketError error) {
            recover(socketFailure(error));
        };
        {
            // Destroy the context before aborting senders, including on stack unwinding.
            QObject callbacks;
            Q_ASSERT(callbacks.thread() == QThread::currentThread() && socket.thread() == callbacks.thread());
            QObject::connect(&socket, &QWebSocket::connected, &callbacks, guarded([&] {
                QJsonObject subscription;
                if (config.provider == Provider::Binance) {
                    subscription = {{"method", "SUBSCRIBE"},
                                    {"params", QJsonArray{stream_symbol + QStringLiteral("@bookTicker")}},
                                    {"id", 1}};
                } else
                    subscription = {{"type", "subscribe"}, {"symbol", QString::fromStdString(config.symbol)}};
                socket.sendTextMessage(
                    QString::fromUtf8(QJsonDocument(subscription).toJson(QJsonDocument::Compact)));
                if (config.depth.enabled)
                    socket.sendTextMessage(QStringLiteral(R"({"method":"SUBSCRIBE","params":["btcusdt@depth@100ms"],"id":2})"));
                if (fixture && fixture->subscribed)
                    fixture->subscribed();
                if (stop || recovering)
                    return;
                ++epoch;
                send(Envelope::Kind::Connected, "transport connected; awaiting subscription evidence");
                if (stop)
                    return;
                if (config.provider == Provider::Finnhub && config.bidask_enabled)
                    bidask.start(config.bidask_poll_ms);
                if (config.provider == Provider::Finnhub && !rest_requested) {
                    rest_requested = true;
                    reference = request("/api/v1/quote");
                    QObject::connect(
                        reference, &QNetworkReply::finished, &callbacks, guarded([&] {
                            auto *reply = reference.data();
                            reference.clear();
                            reply->deleteLater();
                            if (socket.state() != QAbstractSocket::ConnectedState)
                                return;
                            auto doc = QJsonDocument::fromJson(reply->read(65536));
                            if (reply->error() == QNetworkReply::NoError && doc.isObject()) {
                                auto o = doc.object();
                                QJsonObject safe{{"c", o.value("c")}, {"t", o.value("t")}};
                                send(Envelope::Kind::Reference,
                                     QJsonDocument(safe).toJson(QJsonDocument::Compact).toStdString());
                            } else
                                send(Envelope::Kind::Reference, "{}");
                        }));
                }
            }));
            QObject::connect(&bidask, &QTimer::timeout, &callbacks, guarded([&] {
                if (quote || socket.state() != QAbstractSocket::ConnectedState)
                    return;
                quote = request("/api/v1/stock/bidask");
                QObject::connect(
                    quote, &QNetworkReply::finished, &callbacks, guarded([&] {
                        const Receipt receipt;
                        auto *reply = quote.data();
                        quote.clear();
                        reply->deleteLater();
                        if (socket.state() != QAbstractSocket::ConnectedState)
                            return;
                        auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                        auto doc = QJsonDocument::fromJson(reply->read(65536));
                        if (reply->error() == QNetworkReply::NoError && status == 200 && doc.isObject()) {
                            const auto o = doc.object();
                            QJsonObject safe{{"type", "bidask"},
                                             {"s", QString::fromStdString(config.symbol)},
                                             {"b", o.value("b")},
                                             {"a", o.value("a")},
                                             {"t", o.value("t")}};
                            send(Envelope::Kind::Raw,
                                 QJsonDocument(safe).toJson(QJsonDocument::Compact).toStdString(), receipt);
                        } else {
                            send(Envelope::Kind::Raw,
                                 QJsonDocument(QJsonObject{{"type", "quote_unavailable"}, {"status", status}})
                                     .toJson(QJsonDocument::Compact).toStdString(), receipt);
                            if (status == 401 || status == 403)
                                bidask.stop();
                            else if (status == 429)
                                bidask.setInterval(60000);
                        }
                    }));
            }));
            QObject::connect(&socket, &QWebSocket::textMessageReceived, &callbacks,
                             [&](const QString &message) noexcept {
                                 dispatch([&] {
                                     const Receipt receipt;
                                     send(Envelope::Kind::Raw, message.toStdString(), receipt);
                                 });
                             });
            QObject::connect(&socket, &QWebSocket::pong, &callbacks, guarded([&] {
                waiting_pong = false;
                send(Envelope::Kind::Heartbeat);
            }));
            QObject::connect(&socket, &QWebSocket::disconnected, &callbacks, guarded([&] {
                QTimer::singleShot(0, &callbacks, guarded([&] { recover("WebSocket disconnected"); }));
            }));
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
            QObject::connect(
                &socket, &QWebSocket::errorOccurred, &callbacks,
#else
            QObject::connect(
                &socket, qOverload<QAbstractSocket::SocketError>(&QWebSocket::error), &callbacks,
#endif
                [&](QAbstractSocket::SocketError code) noexcept { dispatch([&] { onSocketError(code); }); });
            auto pollDepth = [&] {
                const auto wanted=depth->get();
                if (wanted==sent) return;
                if (auto *old=snapshot.data()) {
                    snapshot.clear();
                    old->abort();
                    old->deleteLater();
                }
                sent=wanted;
                if (!sent.id || sent.epoch!=epoch) return;
                QUrl target(local ? QString("http://127.0.0.1:%1").arg(fixture->http_port)
                                  : QStringLiteral("https://api.binance.com"));
                target.setPath("/api/v3/depth");
                target.setQuery(QString("symbol=BTCUSDT&limit=%1").arg(sent.limit));
                QNetworkRequest req(target);
                req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
                req.setTransferTimeout(5000);
                auto *reply=rest.get(req);
                snapshot=reply;
                reply->setReadBufferSize(DepthSync::maxSnapshot+1);
                QObject::connect(reply,&QNetworkReply::readyRead,&callbacks,guarded([&,reply] {
                    if (snapshot==reply && reply->bytesAvailable()>qint64(DepthSync::maxSnapshot))
                        reply->abort();
                }));
                QObject::connect(reply,&QNetworkReply::finished,&callbacks,guarded([&,reply,key=sent] {
                    if (snapshot!=reply) return;
                    snapshot.clear();
                    reply->deleteLater();
                    if (key!=depth->get() || socket.state()!=QAbstractSocket::ConnectedState) return;
                    const Receipt receipt;
                    int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    if (reply->error()!=QNetworkReply::NoError && status==200) status=0;
                    auto seconds=reply->rawHeader("Retry-After").toULongLong();
                    send(Envelope::Kind::DepthReply,status==200 ? reply->readAll().toStdString() : "",
                         receipt,key,status,int(std::min<qulonglong>(seconds,INT_MAX)));
                }));
            };
            QObject::connect(&clock, &QTimer::timeout, &callbacks, guarded([&] {
                auto now = std::chrono::steady_clock::now();
                if (socket.state() != QAbstractSocket::ConnectedState &&
                    now - opened > std::chrono::seconds(15)) {
                    recover("WebSocket connection timed out");
                    return;
                }
                if (waiting_pong && now - last_ping > std::chrono::seconds(30)) {
                    recover("heartbeat timed out");
                    return;
                }
                if (socket.state() == QAbstractSocket::ConnectedState && !waiting_pong &&
                    now - last_ping > std::chrono::seconds(10)) {
                    waiting_pong = true;
                    last_ping = now;
                    socket.ping("health");
                }
                if (config.depth.enabled && socket.state()==QAbstractSocket::ConnectedState)
                    pollDepth();
                if (!recovering && !stop)
                    send(Envelope::Kind::Timer);
            }));
            clock.start(100);
            if (!stop)
                socket.open(url);
            if (!stop && !recovering)
                loop.exec();
        }
        clock.stop();
        cancel();
        socket.abort();
        if (error)
            std::rethrow_exception(error);
        if (!reopen || stop)
            break;

        // Only cancellation and backoff remain live. Never abort from inside a socket signal.
        bool elapsed = false;
        QObject delay;
        QObject::connect(&retry, &QTimer::timeout, &delay, [&loop, &elapsed] {
            elapsed = true;
            loop.quit();
        });
        QObject::connect(&clock, &QTimer::timeout, &delay, [&stop, &loop] {
            if (stop)
                loop.quit();
        });
        retry.start(budget.delayMs());
        clock.start(100);
        if (!stop)
            loop.exec();
        retry.stop();
        clock.stop();
        if (!elapsed)
            break;
    }
    if (!overflow)
        send(Envelope::Kind::End, "user disconnect or transport failure");
    queue.close();
}
} // namespace trading_app_cli::live
