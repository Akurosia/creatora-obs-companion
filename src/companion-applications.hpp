#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QWidget>
#include <functional>
#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;

class CompanionApplications final : public QWidget {
    Q_OBJECT
public:
    explicit CompanionApplications(QWidget *parent);
    ~CompanionApplications() override;
    void load(const QJsonObject &settings);
    QJsonObject settings() const;
    void startup(QWidget *mainWindow = nullptr);
    void shutdown();
    void revokeRemoteAccess();
    void setRemoteConnected(bool enabled);
    QJsonArray snapshot() const;
    void command(const QString &id, bool restart, qint64 expiry, const std::function<void(QString)> &done);

signals:
    void settingsChanged();
    void snapshotChanged();

private:
    struct Worker;
    QThread thread_;
    Worker *worker_ = nullptr;
    QTimer poll_;
    QComboBox *profile_ = nullptr;
    QCheckBox *confirmStartup_ = nullptr;
    QTableWidget *table_ = nullptr;
    QLabel *status_ = nullptr;
    QPushButton *start_ = nullptr, *restart_ = nullptr, *close_ = nullptr, *remove_ = nullptr;
    QJsonArray programs_;
    QHash<QString, QString> states_;
    QSet<QString> busy_;
    std::shared_ptr<std::atomic_bool> remoteLease_;
    QPointer<QWidget> startupParent_;
    bool loaded_ = false, started_ = false, stopping_ = false, scanning_ = false;
    bool rendering_ = false, startupReady_ = false;

    QJsonObject program(const QString &id) const;
    QString selected() const;
    void render();
    void updateActions();
    void refresh();
    void run(const QString &id, const QString &action, bool remote, qint64 expiry = 0,
             const std::function<void(QString)> &done = {});
};
