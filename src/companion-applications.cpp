#include "companion-applications.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <array>
#endif

namespace {
constexpr int maxPrograms = 20;
const QStringList flags{"autoStart", "closeWithObs", "minimized", "remote"};

QString statusLabel(const QString &state)
{
    if (state == "running") return "Running";
    if (state == "stopped") return "Stopped";
    if (state == "busy") return "Working…";
    return "Checking…";
}

#ifdef Q_OS_WIN
using ProcessHandle = std::shared_ptr<void>;
struct Process {
    DWORD pid;
    ProcessHandle handle;
};

ProcessHandle openProcess(DWORD pid)
{
    const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    return handle ? ProcessHandle(handle, CloseHandle) : ProcessHandle();
}

QString normalizedPath(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}

QString approvedPath(const QString &path)
{
    const QFileInfo original(path);
    if (!original.isAbsolute() || original.suffix().compare("exe", Qt::CaseInsensitive) != 0) return {};
    const auto canonical = original.canonicalFilePath();
    if (canonical.isEmpty() || !QFileInfo(canonical).isFile()) return {};
    const auto executable = QFileInfo(canonical).fileName().toCaseFolded();
    if (executable == "obs64.exe" || executable == "obs32.exe" ||
        normalizedPath(canonical) == normalizedPath(QCoreApplication::applicationFilePath())) return {};
    return canonical;
}

struct ProcessSnapshot {
    QHash<QString, QList<Process>> programs;
    QSet<QString> inaccessible;
    bool valid = false;
};

ProcessSnapshot findProcesses(const QSet<QString> &paths)
{
    ProcessSnapshot result;
    QSet<QString> names;
    for (const auto &path : paths) names.insert(QFileInfo(path).fileName().toCaseFolded());
    if (names.isEmpty()) { result.valid = true; return result; }
    DWORD session;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return result;
    auto raw = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (raw == INVALID_HANDLE_VALUE) return result;
    const ProcessHandle snapshot(raw, CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.get(), &entry)) return result;
    std::array<wchar_t, 32768> buffer;
    do {
        const auto name = QString::fromWCharArray(entry.szExeFile).toCaseFolded();
        DWORD targetSession;
        if (!names.contains(name) || !ProcessIdToSessionId(entry.th32ProcessID, &targetSession) || targetSession != session)
            continue;
        auto handle = openProcess(entry.th32ProcessID);
        DWORD size = static_cast<DWORD>(buffer.size());
        if (!handle || !QueryFullProcessImageNameW(handle.get(), 0, buffer.data(), &size)) {
            result.inaccessible.insert(name);
            continue;
        }
        const auto path = normalizedPath(QString::fromWCharArray(buffer.data(), static_cast<int>(size)));
        if (paths.contains(path) && WaitForSingleObject(handle.get(), 0) == WAIT_TIMEOUT)
            result.programs[path].append({entry.th32ProcessID, std::move(handle)});
    } while (Process32NextW(snapshot.get(), &entry));
    result.valid = GetLastError() == ERROR_NO_MORE_FILES;
    return result;
}

bool requestClose(const Process &process)
{
    if (WaitForSingleObject(process.handle.get(), 0) != WAIT_TIMEOUT) return false;
    struct Request { const Process &process; bool posted = false; } request{process};
    EnumWindows([](HWND window, LPARAM value) -> BOOL {
        auto &request = *reinterpret_cast<Request *>(value);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == request.process.pid && !GetWindow(window, GW_OWNER) && IsWindowVisible(window) &&
            WaitForSingleObject(request.process.handle.get(), 0) == WAIT_TIMEOUT &&
            PostMessageW(window, WM_CLOSE, 0, 0)) request.posted = true;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&request));
    return request.posted;
}
#endif
}

struct CompanionApplications::Worker : QObject {
#ifdef Q_OS_WIN
    QHash<QString, Process> launched;
#endif

    QHash<QString, QString> scan(const QJsonArray &programs)
    {
        QHash<QString, QString> states;
#ifdef Q_OS_WIN
        for (auto it = launched.begin(); it != launched.end();) {
            if (WaitForSingleObject(it.value().handle.get(), 0) != WAIT_TIMEOUT) it = launched.erase(it);
            else ++it;
        }
        QSet<QString> paths;
        for (const auto &value : programs) paths.insert(normalizedPath(value.toObject().value("path").toString()));
        const auto snapshot = findProcesses(paths);
        for (const auto &value : programs) {
            const auto app = value.toObject();
            const auto path = normalizedPath(app.value("path").toString());
            const auto state = !snapshot.valid ? "unknown" : snapshot.programs.contains(path) ? "running"
                : snapshot.inaccessible.contains(QFileInfo(path).fileName()) ? "unknown" : "stopped";
            states.insert(app.value("id").toString(), state);
        }
#else
        Q_UNUSED(programs);
#endif
        return states;
    }

    QString operate(const QJsonObject &app, const QString &action, qint64 expiry, const std::shared_ptr<std::atomic_bool> &lease)
    {
#ifdef Q_OS_WIN
        const auto permitted = [&lease, expiry] {
            return !QThread::currentThread()->isInterruptionRequested() &&
                (!lease || lease->load()) && (!expiry || QDateTime::currentMSecsSinceEpoch() < expiry);
        };
        if (!permitted()) return "application_expired";
        const auto path = approvedPath(app.value("path").toString());
        if (path.isEmpty()) return "application_invalid_path";
        const auto key = normalizedPath(path);
        const auto before = findProcesses({key});
        if (!before.valid || before.inaccessible.contains(QFileInfo(key).fileName())) return "application_status_unknown";
        const auto processes = before.programs.value(key);
        if (!processes.isEmpty()) {
            if (action == "start") return {};
            if (processes.size() != 1) return "application_multiple_instances";
            if (!permitted() || (expiry && action == "restart" && expiry - QDateTime::currentMSecsSinceEpoch() < 5500))
                return "application_expired";
            const auto &process = processes.first();
            if (!requestClose(process)) return "application_cannot_close";
            if (action == "close") return {};
            bool closed = false;
            for (int attempt = 0; attempt < 40 && !QThread::currentThread()->isInterruptionRequested(); ++attempt) {
                if (WaitForSingleObject(process.handle.get(), 125) == WAIT_OBJECT_0) { closed = true; break; }
            }
            if (!closed) return "application_did_not_close";
            const auto after = findProcesses({key});
            if (!after.valid || after.inaccessible.contains(QFileInfo(key).fileName()) || after.programs.contains(key))
                return "application_status_unknown";
        }
        if (action == "close") return {};
        if (!permitted()) return "application_expired";
        QProcess launcher;
        launcher.setProgram(path);
        launcher.setWorkingDirectory(QFileInfo(path).absolutePath());
        if (app.value("minimized").toBool()) {
            launcher.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
                args->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
                args->startupInfo->wShowWindow = SW_SHOWMINNOACTIVE;
            });
        }
        qint64 pid = 0;
        if (!launcher.startDetached(&pid)) return "application_launch_failed";
        if (auto process = openProcess(static_cast<DWORD>(pid)))
            launched.insert(app.value("id").toString(), {static_cast<DWORD>(pid), std::move(process)});
        return {};
#else
        Q_UNUSED(app);
        Q_UNUSED(action);
        Q_UNUSED(expiry);
        Q_UNUSED(lease);
        return "application_unsupported";
#endif
    }

    void closeWithObs(const QJsonArray &programs)
    {
#ifdef Q_OS_WIN
        for (const auto &value : programs) {
            const auto app = value.toObject();
            const auto it = launched.constFind(app.value("id").toString());
            if (app.value("closeWithObs").toBool() && it != launched.cend()) requestClose(it.value());
        }
#else
        Q_UNUSED(programs);
#endif
    }
};

CompanionApplications::CompanionApplications(QWidget *parent) : QWidget(parent)
{
    worker_ = new Worker;
    worker_->moveToThread(&thread_);
    thread_.setObjectName("Creatora application launcher");
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.start();

    auto *layout = new QVBoxLayout(this);
    auto *profiles = new QHBoxLayout;
    profiles->addWidget(new QLabel("Loadout", this));
    profile_ = new QComboBox(this);
    profile_->addItem("Default");
    profiles->addWidget(profile_, 1);
    auto *addProfile = new QPushButton("Add loadout…", this);
    auto *removeProfile = new QPushButton("Remove loadout", this);
    profiles->addWidget(addProfile);
    profiles->addWidget(removeProfile);
    layout->addLayout(profiles);
    confirmStartup_ = new QCheckBox("Confirm before auto-starting applications", this);
    layout->addWidget(confirmStartup_);
    table_ = new QTableWidget(0, 6, this);
    table_->setHorizontalHeaderLabels({"Application", "Status", "Start with OBS", "Close with OBS", "Minimized", "Remote control"});
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->hide();
    layout->addWidget(table_, 1);
    auto *actions = new QHBoxLayout;
    auto *add = new QPushButton("Add application…", this);
    start_ = new QPushButton("Start", this);
    restart_ = new QPushButton("Restart", this);
    close_ = new QPushButton("Close", this);
    remove_ = new QPushButton("Remove", this);
    for (auto *button : {add, start_, restart_, close_, remove_}) actions->addWidget(button);
    layout->addLayout(actions);
    status_ = new QLabel(this);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);

    connect(addProfile, &QPushButton::clicked, this, [this] {
        bool ok;
        const auto name = QInputDialog::getText(this, "Add loadout", "Name", QLineEdit::Normal, {}, &ok).trimmed().left(60);
        if (!ok || name.isEmpty() || profile_->findText(name) >= 0 || profile_->count() >= 20) return;
        profile_->addItem(name);
        profile_->setCurrentIndex(profile_->count() - 1);
    });
    connect(removeProfile, &QPushButton::clicked, this, [this] {
        const auto name = profile_->currentText();
        if (profile_->currentIndex() <= 0) return;
        const auto configured = std::any_of(programs_.begin(), programs_.end(), [&name](const auto &value) {
            return value.toObject().value("profile").toString() == name;
        });
        if (configured) { status_->setText("Remove applications from this loadout first."); return; }
        profile_->removeItem(profile_->currentIndex());
    });
    connect(profile_, &QComboBox::currentIndexChanged, this, [this] {
        if (remoteLease_) setRemoteConnected(true);
        render();
        if (!loaded_) return;
        emit settingsChanged();
        emit snapshotChanged();
    });
    connect(confirmStartup_, &QCheckBox::toggled, this, [this] { if (loaded_) emit settingsChanged(); });
    connect(add, &QPushButton::clicked, this, [this, add] {
        if (programs_.size() >= maxPrograms) { status_->setText("Up to 20 applications can be configured."); return; }
        const auto path = QFileDialog::getOpenFileName(this, "Choose an application", {}, "Windows applications (*.exe)");
        if (path.isEmpty()) return;
        add->setEnabled(false);
        QMetaObject::invokeMethod(worker_, [this, path, add] {
#ifdef Q_OS_WIN
            const auto approved = approvedPath(path);
#else
            const QString approved;
#endif
            QMetaObject::invokeMethod(this, [this, add, approved] {
                if (stopping_) return;
                add->setEnabled(true);
                if (approved.isEmpty()) { status_->setText("Choose an installed Windows application other than OBS."); return; }
                const auto loadout = profile_->currentText();
                for (const auto &value : programs_) {
                    const auto app = value.toObject();
                    if (app.value("profile").toString() == loadout &&
                        app.value("path").toString().compare(approved, Qt::CaseInsensitive) == 0) return;
                }
                programs_.append(QJsonObject{{"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                    {"path", approved}, {"name", QFileInfo(approved).completeBaseName().left(60)}, {"profile", loadout}});
                render();
                emit settingsChanged();
                refresh();
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    });
    connect(table_, &QTableWidget::cellChanged, this, [this](int row, int column) {
        if (rendering_ || column == 1) return;
        const auto id = table_->item(row, 0)->data(Qt::UserRole).toString();
        for (qsizetype index = 0; index < programs_.size(); ++index) {
            auto app = programs_[index].toObject();
            if (app.value("id").toString() != id) continue;
            if (column == 0) {
                auto name = table_->item(row, 0)->text().trimmed().left(60);
                if (name.isEmpty()) name = app.value("name").toString();
                app.insert("name", name);
                const QSignalBlocker block(table_);
                table_->item(row, 0)->setText(name);
            } else {
                app.insert(flags.at(column - 2), table_->item(row, column)->checkState() == Qt::Checked);
                if (column == 5 && remoteLease_) setRemoteConnected(true);
            }
            programs_[index] = app;
            emit settingsChanged();
            emit snapshotChanged();
            break;
        }
    });
    connect(table_, &QTableWidget::itemSelectionChanged, this, &CompanionApplications::updateActions);
    connect(start_, &QPushButton::clicked, this, [this] { run(selected(), "start", false); });
    connect(restart_, &QPushButton::clicked, this, [this] { run(selected(), "restart", false); });
    connect(close_, &QPushButton::clicked, this, [this] { run(selected(), "close", false); });
    connect(remove_, &QPushButton::clicked, this, [this] {
        const auto id = selected();
        for (qsizetype index = 0; index < programs_.size(); ++index) {
            if (programs_[index].toObject().value("id").toString() != id) continue;
            programs_.removeAt(index);
            render();
            emit settingsChanged();
            emit snapshotChanged();
            break;
        }
    });
    connect(&poll_, &QTimer::timeout, this, &CompanionApplications::refresh);
    poll_.start(4000);
    updateActions();
}

CompanionApplications::~CompanionApplications() { shutdown(); }

void CompanionApplications::load(const QJsonObject &settings)
{
    for (const auto &value : settings.value("profiles").toArray()) {
        const auto name = value.toString().trimmed().left(60);
        if (!name.isEmpty() && profile_->findText(name) < 0 && profile_->count() < 20) profile_->addItem(name);
    }
    QSet<QString> ids;
    for (const auto &value : settings.value("programs").toArray()) {
        const auto app = value.toObject();
        const auto id = app.value("id").toString();
        if (programs_.size() >= maxPrograms) break;
        if (QUuid(id).isNull() || ids.contains(id) || app.value("name").toString().trimmed().isEmpty() ||
            profile_->findText(app.value("profile").toString()) < 0) continue;
        ids.insert(id);
        programs_.append(app);
    }
    confirmStartup_->setChecked(settings.value("confirmStartup").toBool());
    const int selected = profile_->findText(settings.value("profile").toString());
    profile_->setCurrentIndex(qMax(0, selected));
    const auto arguments = QCoreApplication::arguments();
    const int flag = arguments.indexOf("--autostarter");
    if (flag >= 0 && flag + 1 < arguments.size()) {
        const int loadout = profile_->findText(arguments.at(flag + 1));
        if (loadout >= 0) profile_->setCurrentIndex(loadout);
    }
    loaded_ = true;
    render();
    refresh();
    if (startupReady_) startup();
}

QJsonObject CompanionApplications::settings() const
{
    QJsonArray profiles;
    for (int index = 0; index < profile_->count(); ++index) profiles.append(profile_->itemText(index));
    return {{"profiles", profiles}, {"profile", profile_->currentText()}, {"confirmStartup", confirmStartup_->isChecked()},
            {"programs", programs_}};
}

void CompanionApplications::startup(QWidget *mainWindow)
{
    if (mainWindow) startupParent_ = mainWindow;
    startupReady_ = true;
    if (!loaded_ || started_ || stopping_) return;
    started_ = true;
    QStringList ids;
    for (const auto &value : programs_) {
        const auto app = value.toObject();
        if (app.value("profile").toString() == profile_->currentText() && app.value("autoStart").toBool())
            ids.append(app.value("id").toString());
    }
    if (ids.isEmpty()) return;
    if (!confirmStartup_->isChecked()) {
        for (const auto &id : ids) run(id, "start", false);
        return;
    }
    auto *confirmation = new QMessageBox(QMessageBox::Question, "Start applications",
        "Start the applications configured to launch with OBS in this loadout?", QMessageBox::Yes | QMessageBox::No,
        startupParent_);
    confirmation->setAttribute(Qt::WA_DeleteOnClose);
    confirmation->setDefaultButton(QMessageBox::No);
    connect(confirmation, &QMessageBox::finished, this, [this, ids](int answer) {
        if (answer == QMessageBox::Yes)
            for (const auto &id : ids) run(id, "start", false);
    });
    confirmation->show();
}

void CompanionApplications::shutdown()
{
    if (stopping_) return;
    stopping_ = true;
    setRemoteConnected(false);
    poll_.stop();
    thread_.requestInterruption();
    QMetaObject::invokeMethod(worker_, [worker = worker_, programs = programs_] {
        worker->closeWithObs(programs);
        QThread::currentThread()->quit();
    }, Qt::QueuedConnection);
    thread_.wait();
}

void CompanionApplications::revokeRemoteAccess()
{
    setRemoteConnected(false);
    bool changed = false;
    for (qsizetype index = 0; index < programs_.size(); ++index) {
        auto app = programs_[index].toObject();
        if (!app.value("remote").toBool()) continue;
        app.insert("remote", false);
        programs_[index] = app;
        changed = true;
    }
    if (changed) {
        render();
        emit settingsChanged();
        emit snapshotChanged();
    }
}

void CompanionApplications::setRemoteConnected(bool enabled)
{
    if (remoteLease_) remoteLease_->store(false);
    remoteLease_ = enabled ? std::make_shared<std::atomic_bool>(true) : nullptr;
}

QJsonObject CompanionApplications::program(const QString &id) const
{
    for (const auto &value : programs_) {
        const auto app = value.toObject();
        if (app.value("id").toString() == id && app.value("profile").toString() == profile_->currentText()) return app;
    }
    return {};
}

QString CompanionApplications::selected() const
{
    const auto *item = table_->item(table_->currentRow(), 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

void CompanionApplications::render()
{
    const auto selection = selected();
    rendering_ = true;
    table_->setRowCount(0);
    for (const auto &value : programs_) {
        const auto app = value.toObject();
        if (app.value("profile").toString() != profile_->currentText()) continue;
        const auto id = app.value("id").toString();
        const auto row = table_->rowCount();
        table_->insertRow(row);
        auto *name = new QTableWidgetItem(app.value("name").toString());
        name->setData(Qt::UserRole, id);
        name->setToolTip(app.value("path").toString());
        table_->setItem(row, 0, name);
        auto *status = new QTableWidgetItem;
        status->setFlags(status->flags() & ~Qt::ItemIsEditable);
        table_->setItem(row, 1, status);
        for (int index = 0; index < flags.size(); ++index) {
            auto *option = new QTableWidgetItem;
            option->setFlags(option->flags() & ~Qt::ItemIsEditable);
            option->setCheckState(app.value(flags[index]).toBool() ? Qt::Checked : Qt::Unchecked);
            table_->setItem(row, index + 2, option);
        }
        if (id == selection) table_->selectRow(row);
    }
    rendering_ = false;
    updateActions();
}

void CompanionApplications::updateActions()
{
    const QSignalBlocker block(table_);
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto *name = table_->item(row, 0);
        auto *status = table_->item(row, 1);
        if (!name || !status) continue;
        const auto id = name->data(Qt::UserRole).toString();
        status->setText(statusLabel(busy_.contains(id) ? "busy" : states_.value(id)));
    }
    const auto id = selected();
    const auto state = states_.value(id);
    const bool ready = !id.isEmpty() && !busy_.contains(id);
    start_->setEnabled(ready && state == "stopped");
    restart_->setEnabled(ready && state == "running");
    close_->setEnabled(ready && state == "running");
    remove_->setEnabled(ready);
}

QJsonArray CompanionApplications::snapshot() const
{
    QJsonArray values;
    for (const auto &value : programs_) {
        const auto app = value.toObject();
        if (app.value("profile").toString() != profile_->currentText()) continue;
        const auto id = app.value("id").toString();
        values.append(QJsonObject{{"applicationId", id}, {"name", app.value("name").toString().left(60)},
            {"state", busy_.contains(id) ? "busy" : states_.value(id, "unknown")}, {"controllable", app.value("remote").toBool()}});
    }
    return values;
}

void CompanionApplications::refresh()
{
    if (!loaded_ || stopping_ || scanning_) return;
    if (programs_.isEmpty()) { emit snapshotChanged(); return; }
    scanning_ = true;
    QMetaObject::invokeMethod(worker_, [this, programs = programs_] {
        const auto states = worker_->scan(programs);
        QMetaObject::invokeMethod(this, [this, states] {
            if (stopping_) return;
            scanning_ = false;
            states_ = states;
            updateActions();
            emit snapshotChanged();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void CompanionApplications::command(const QString &id, bool restart, qint64 expiry, const std::function<void(QString)> &done)
{
    run(id, restart ? "restart" : "start", true, expiry, done);
}

void CompanionApplications::run(const QString &id, const QString &action, bool remote, qint64 expiry,
                                const std::function<void(QString)> &done)
{
    const auto app = program(id);
    if (stopping_ || app.isEmpty() || (remote && (!remoteLease_ || !app.value("remote").toBool())) || busy_.contains(id)) {
        if (done) done(busy_.contains(id) ? "application_busy" : "application_not_allowed");
        return;
    }
    busy_.insert(id);
    updateActions();
    emit snapshotChanged();
    QMetaObject::invokeMethod(worker_, [this, app, id, action, expiry, done, lease = remote ? remoteLease_ : nullptr] {
        const auto failure = worker_->operate(app, action, expiry, lease);
        QMetaObject::invokeMethod(this, [this, id, failure, done] {
            if (stopping_) return;
            busy_.remove(id);
            status_->setText(failure.isEmpty() ? QString() :
                failure == "application_did_not_close" ? "The application did not close. Check it on this computer." :
                failure == "application_cannot_close" ? "The application could not be closed gracefully." :
                failure == "application_multiple_instances" ? "Multiple copies are running. Close the extra copies first." :
                "The application action could not be completed.");
            if (done) done(failure);
            states_.remove(id);
            updateActions();
            refresh();
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
