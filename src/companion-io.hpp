#pragma once

#include <QAbstractSocket>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <functional>

class QNetworkAccessManager;
class QWebSocket;

struct CompanionResponse {
    QJsonDocument json;
    QString error;
    int status = 0;
    QNetworkReply::NetworkError networkError = QNetworkReply::NoError;
    bool timedOut = false;
    bool tooLarge = false;
};

class CompanionIo final : public QObject {
    Q_OBJECT
public:
    CompanionIo();
    ~CompanionIo() override;
    void stop();
    void open(const QNetworkRequest &request);
    void close();
    void sendTextMessage(const QString &message);
    QAbstractSocket::SocketState state() const { return state_; }
    quint64 request(const QNetworkRequest &request, const QByteArray &body, int timeout, qint64 limit,
                    std::function<void(CompanionResponse)> done);
    void cancel(quint64 id);

signals:
    void connected();
    void disconnected();
    void messageReceived(const QJsonObject &message);

private:
    QThread thread_;
    QObject *worker_ = nullptr;
    QWebSocket *socket_ = nullptr;
    QNetworkAccessManager *network_ = nullptr;
    QHash<quint64, QNetworkReply *> replies_;
    QAbstractSocket::SocketState state_ = QAbstractSocket::UnconnectedState;
    quint64 nextRequest_ = 0;
    quint64 connectAttempt_ = 0;
    bool stopped_ = false;
};
