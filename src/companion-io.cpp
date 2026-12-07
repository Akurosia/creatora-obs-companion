#include "companion-io.hpp"
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QTimer>
#include <QWebSocket>

CompanionIo::CompanionIo()
{
    worker_ = new QObject;
    worker_->moveToThread(&thread_);
    thread_.setObjectName("Creatora network");
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    QMetaObject::invokeMethod(worker_, [this] {
        network_ = new QNetworkAccessManager(worker_);
        socket_ = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, worker_);
        socket_->setMaxAllowedIncomingMessageSize(32768);
        connect(socket_, &QWebSocket::stateChanged, this, [this](QAbstractSocket::SocketState state) {
            if (stopped_) return;
            const auto previous = state_;
            // A close can be queued while the connection notification is in flight.
            if (previous == QAbstractSocket::ClosingState && state != QAbstractSocket::UnconnectedState) return;
            state_ = state;
            if (state == QAbstractSocket::ConnectedState) emit connected();
            if (state == QAbstractSocket::UnconnectedState && previous != state) emit disconnected();
        }, Qt::QueuedConnection);
        connect(socket_, &QWebSocket::textMessageReceived, worker_, [this](const QString &message) {
            const auto bytes = message.toUtf8();
            const auto doc = QJsonDocument::fromJson(bytes);
            if (!doc.isObject()) return;
            const auto payload = doc.object();
            if (payload.value("type").toString() == "command" && bytes.size() > 8192) {
                socket_->abort();
                return;
            }
            QMetaObject::invokeMethod(this, [this, payload] {
                if (!stopped_ && state_ == QAbstractSocket::ConnectedState) emit messageReceived(payload);
            }, Qt::QueuedConnection);
        });
    }, Qt::QueuedConnection);
    thread_.start();
}

CompanionIo::~CompanionIo() { stop(); }

void CompanionIo::stop()
{
    if (stopped_) return;
    stopped_ = true;
    thread_.quit();
    thread_.wait();
}

void CompanionIo::open(const QNetworkRequest &request)
{
    if (stopped_ || state_ != QAbstractSocket::UnconnectedState) return;
    state_ = QAbstractSocket::ConnectingState;
    QMetaObject::invokeMethod(worker_, [this, request] {
        const auto attempt = ++connectAttempt_;
        socket_->open(request);
        QTimer::singleShot(12000, socket_, [this, attempt] {
            const auto state = socket_->state();
            if (attempt == connectAttempt_ && state != QAbstractSocket::ConnectedState &&
                state != QAbstractSocket::UnconnectedState) socket_->abort();
        });
    }, Qt::QueuedConnection);
}

void CompanionIo::close()
{
    if (stopped_ || state_ == QAbstractSocket::UnconnectedState || state_ == QAbstractSocket::ClosingState) return;
    state_ = QAbstractSocket::ClosingState;
    QMetaObject::invokeMethod(worker_, [this] { socket_->abort(); }, Qt::QueuedConnection);
}

void CompanionIo::sendTextMessage(const QString &message)
{
    if (stopped_ || state_ != QAbstractSocket::ConnectedState) return;
    QMetaObject::invokeMethod(worker_, [this, message] {
        if (socket_->state() == QAbstractSocket::ConnectedState) socket_->sendTextMessage(message);
    }, Qt::QueuedConnection);
}

quint64 CompanionIo::request(const QNetworkRequest &request, const QByteArray &body, int timeout, qint64 limit,
                             std::function<void(CompanionResponse)> done)
{
    if (stopped_) return 0;
    const auto id = ++nextRequest_;
    QMetaObject::invokeMethod(worker_, [this, request, body, timeout, limit, id, done = std::move(done)] {
        auto *reply = body.isNull() ? network_->get(request) : network_->post(request, body);
        replies_.insert(id, reply);
        reply->setReadBufferSize(limit + 1);
        connect(reply, &QNetworkReply::readyRead, reply, [reply, limit] {
            if (reply->bytesAvailable() > limit) {
                reply->setProperty("creatora_too_large", true);
                reply->abort();
            }
        });
        QTimer::singleShot(timeout, reply, [reply] {
            if (!reply->isRunning()) return;
            reply->setProperty("creatora_timeout", true);
            reply->abort();
        });
        connect(reply, &QNetworkReply::finished, reply, [this, reply, limit, id, done] {
            replies_.remove(id);
            CompanionResponse response;
            response.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            response.error = reply->errorString().left(240);
            response.networkError = reply->error();
            response.timedOut = reply->property("creatora_timeout").toBool();
            response.tooLarge = reply->property("creatora_too_large").toBool() || reply->bytesAvailable() > limit;
            if (!response.tooLarge) response.json = QJsonDocument::fromJson(reply->readAll());
            reply->deleteLater();
            QMetaObject::invokeMethod(this, [this, done, response = std::move(response)] {
                if (!stopped_) done(response);
            }, Qt::QueuedConnection);
        });
    }, Qt::QueuedConnection);
    return id;
}

void CompanionIo::cancel(quint64 id)
{
    if (!stopped_ && id)
        QMetaObject::invokeMethod(worker_, [this, id] {
            if (auto *reply = replies_.value(id)) reply->abort();
        }, Qt::QueuedConnection);
}
