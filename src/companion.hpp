#pragma once
#include <QWidget>
#include <QTimer>
#include <QJsonObject>
#include <QJsonArray>
#include <QMutex>
#include <QSet>
#include <QQueue>
#include <QHash>
#include <QElapsedTimer>
#include <QPointer>
#include <QStringList>
#include <memory>
#include <obs-frontend-api.h>
#include "bitrate-switcher.hpp"
#include "companion-io.hpp"

class QLineEdit;
class QLabel;
class QPushButton;
class QCheckBox;
class QListWidget;
class QComboBox;
class QSpinBox;
class QTableWidget;
class QFormLayout;
class QMenu;
class CompanionApplications;

class CreatoraCompanion final : public QWidget {
    Q_OBJECT
public:
    explicit CreatoraCompanion(QWidget *parent = nullptr);
    ~CreatoraCompanion() override;
    void shutdown();
private:
    QString baseUrl_ = "https://creatora.org";
    QString deviceId_, accessToken_, refreshToken_, refreshRequestId_, pairingId_, verifier_;
    QLabel *status_ = nullptr, *pairingCode_ = nullptr, *updateInfo_ = nullptr;
    QLineEdit *urlInput_ = nullptr;
    QListWidget *allowedFilesList_ = nullptr;
    QPushButton *pairButton_ = nullptr, *connectButton_ = nullptr, *disconnectButton_ = nullptr, *unpairButton_ = nullptr;
    QCheckBox *autoConnect_ = nullptr;
    CompanionIo socket_;
    CompanionApplications *applications_ = nullptr;
    QThread backgroundThread_;
    QObject *background_ = nullptr;
#ifdef Q_OS_WIN
    QMutex allowedFileIoMutex_;
    void *allowedFileIoThread_ = nullptr;
#endif
    QTimer pairingPoll_, retryTimer_, tokenRefresh_, fileSyncTimer_;
    QTimer statusMetricsTimer_;
    QTimer controlSnapshotTimer_;
    bool controlSnapshotParts_ = false;
    struct ControlAudioMeter;
    QHash<QString, std::shared_ptr<ControlAudioMeter>> controlAudioMeters_;
    void sendControlSnapshot();
    QStringList statusMetrics_;
    QHash<QString, QCheckBox *> statusMetricOptions_;
    QPointer<QLabel> statusMetricsLabel_;
    void updateStatusMetrics();
    QSet<QString> seen_;
    QQueue<QString> seenOrder_;
    QHash<QString, qint64> recentScreenshots_;
    QHash<QString, QByteArray> lastFileHashes_;
    bool fileReadPending_ = false, screenshotPending_ = false;
    quint64 fileSession_ = 0;
    bool desiredConnected_ = false, shuttingDown_ = false, refreshing_ = false, helloAccepted_ = false;
    QJsonObject automation_;
    QJsonObject automationBase_, automationDraft_, automationCloud_;
    QJsonArray automationRelays_;
    bool automationRelayRefresh_ = false;
    bool automationManualSync_ = false, automationNeedsResync_ = false, automationResyncRequested_ = false;
    bool automationEditable_ = false, automationSaving_ = false;
    bool loadingAutomationForm_ = false, editingAutomationForm_ = false;
    double receivedAutomationVersion_ = -1;
    QString approvedStatsEndpoint_;
    QComboBox *automationSource_ = nullptr, *automationRelay_ = nullptr;
    QLineEdit *automationUrl_ = nullptr;
    QFormLayout *automationForm_ = nullptr;
    QTableWidget *automationLevels_ = nullptr;
    QSpinBox *automationDelay_ = nullptr;
    QCheckBox *automationEnabled_ = nullptr, *automationRaid_ = nullptr, *automationClose_ = nullptr;
    QPushButton *automationAdd_ = nullptr, *automationSave_ = nullptr, *automationApprove_ = nullptr;
    QPushButton *automationResync_ = nullptr;
    QMenu *automationConflictMenu_ = nullptr;
    QTimer automationSyncTimeout_;
    QLabel *automationSyncStatus_ = nullptr, *automationSourceHint_ = nullptr;
    quint64 sampleId_ = 0;
    QElapsedTimer cloudSampleWait_;
    quint64 statsReply_ = 0;
    quint64 statsGeneration_ = 0;
    QJsonArray grantedPermissions_;
    QTimer bitrateTimer_;
    QElapsedTimer bitrateClock_;
    quint64 lastOutputBytes_ = 0;
    qint64 streamStartedAtMs_ = 0;
    bool streamStartReports_ = false;
    void reportStreamStart();
    BitrateSwitcher bitrateSwitcher_;
    QLabel *automationStatus_ = nullptr;
    int retryAttempt_ = 0;
    void setStatus(const QString &text);
    void sampleBitrate();
    void resetBitrate();
    void applyBitrate(double kbps);
    void sampleMediaMtx(const QJsonObject &sample);
    void sampleExternal(const QJsonObject &source);
    void sampleCounter(quint64 bytes);
    void sampleUnavailable(const QString &status);
    QWidget *buildAutomationTab(QWidget *parent);
    void showAutomationForm(const QJsonObject &settings);
    void appendAutomationLevel(int minimum, const QString &scene);
    void updateAutomationSourceFields();
    void updateAutomationRelays(const QString &selected);
    void requestAutomationRelays();
    void saveAutomationForm();
    void receiveAutomation(const QJsonObject &message);
    void syncAutomationDraft();
    void requestAutomationSync();
    void warnAutomationSync(const QString &details, bool conflict = false);
    void persistAutomation();
    static void frontendEvent(enum obs_frontend_event event, void *data);
    void checkForUpdates();
    void startPairing();
    void pollPairing();
    void connectNow();
    void openSocket();
    void refreshCredentials(bool andConnect);
    void requestCredentialRefresh(bool andConnect);
    void processCommand(const QJsonObject &command);
    void captureScreenshot(const QString &id, qint64 expiry, const QJsonObject &args);
    void takeScreenshot(const QString &id, qint64 expiry, const QJsonObject &args, std::shared_ptr<obs_source_t> showing);
    void uploadScreenshot(const QNetworkRequest &request, const QByteArray &body, const QString &id,
                          qint64 expiry, quint64 session, bool retry);
    void sendResult(const QString &id, bool ok, const QString &reason);
    void sendApplicationSnapshot();
    void request(const QString &path, const QJsonObject &body,
                 const std::function<void(int, QJsonObject)> &done,
                 const QString &bearer = {});
    void loadSettings();
    void saveSettings();
    void persistSecrets(const QJsonObject &data, std::function<void(bool)> done);
    void forgetSecrets();
    QJsonArray allowedFileInventory() const;
    void sendAllowedFileValues();
    void beginAllowedFileIo();
    void endAllowedFileIo();
    bool isSecureEndpoint() const;
    static QString randomString();
};
