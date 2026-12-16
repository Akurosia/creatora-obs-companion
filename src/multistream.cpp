#include "multistream.hpp"

#include <obs-frontend-api.h>
#include <obs.h>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyle>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <atomic>
#include <functional>
#include <vector>

bool loadMultistreamSettings(QJsonObject &data);
bool saveMultistreamSettings(const QJsonObject &data);

namespace {
const QString streamEncoder = "<OBS_STREAMING_ENCODER>";
const QString recordingEncoder = "<OBS_RECORDING_ENCODER>";

struct Destination {
    QString id, name, server, key, username, password;
    bool auth = false, autoStart = false, autoStop = true;
    bool enabled = true;
    QJsonObject video, audio, output, service;
    QString videoSource, audioSource;

    QJsonObject json() const
    {
        return {{"id", id}, {"name", name}, {"server", server}, {"key", key},
                {"username", username}, {"password", password}, {"auth", auth},
                {"autoStart", autoStart}, {"autoStop", autoStop}, {"enabled", enabled},
                {"video", video}, {"audio", audio}, {"output", output}, {"service", service},
                {"videoSource", videoSource}, {"audioSource", audioSource}};
    }

    static Destination fromJson(const QJsonObject &data)
    {
        return {data["id"].toString(), data["name"].toString(), data["server"].toString(),
                data["key"].toString(), data["username"].toString(), data["password"].toString(),
                data["auth"].toBool(), data["autoStart"].toBool(), data["autoStop"].toBool(true),
                data["enabled"].toBool(true), data["video"].toObject(), data["audio"].toObject(),
                data["output"].toObject(), data["service"].toObject(),
                data["videoSource"].toString(), data["audioSource"].toString()};
    }

    QJsonObject serviceSettings() const
    {
        auto result = service;
        result["server"] = server;
        result["key"] = key;
        result["use_auth"] = auth;
        result["username"] = username;
        result["password"] = password;
        return result;
    }
};

QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

bool validServer(const QString &server)
{
    const QUrl url(server, QUrl::StrictMode);
    return url.isValid() && (url.scheme() == "rtmp" || url.scheme() == "rtmps") && !url.host().isEmpty() &&
           url.userInfo().isEmpty() && !url.hasFragment();
}

QSize resolution(const QString &text)
{
    static const QRegularExpression dimensions(R"(^\s*(\d{1,5})\s*x\s*(\d{1,5})\s*$)");
    const auto match = dimensions.match(text);
    const QSize size(match.captured(1).toInt(), match.captured(2).toInt());
    return size.width() >= 16 && size.height() >= 16 && size.width() % 2 == 0 && size.height() % 2 == 0
        ? size : QSize{};
}

using ObsData = std::unique_ptr<obs_data_t, decltype(&obs_data_release)>;
using Encoder = std::unique_ptr<obs_encoder_t, decltype(&obs_encoder_release)>;
using Source = std::unique_ptr<obs_source_t, decltype(&obs_source_release)>;
ObsData obsSettings(const QJsonObject &object)
{
    return {obs_data_create_from_json(QJsonDocument(object).toJson(QJsonDocument::Compact).constData()),
            obs_data_release};
}

struct VideoView {
    obs_view_t *view = obs_view_create();
    bool followsProgram = true;

    bool selectScene(const QString &name)
    {
        Source source(name.isEmpty() ? obs_get_output_source(0) : obs_get_source_by_name(name.toUtf8().constData()),
                      obs_source_release);
        if (!view || !source || (!name.isEmpty() && obs_source_get_type(source.get()) != OBS_SOURCE_TYPE_SCENE))
            return false;
        obs_view_set_source(view, 0, source.get());
        followsProgram = name.isEmpty();
        return true;
    }

    void updateProgram()
    {
        if (!followsProgram) return;
        const Source program(obs_get_output_source(0), obs_source_release);
        const Source current(obs_view_get_source(view, 0), obs_source_release);
        if (program && program.get() != current.get()) obs_view_set_source(view, 0, program.get());
    }

    ~VideoView()
    {
        if (view) {
            obs_view_remove(view);
            obs_view_destroy(view);
        }
    }
};

struct RunningOutput {
    explicit RunningOutput(const Destination &config)
    {
        const auto name = ("creatora-multistream-" + config.id).toUtf8();
        const auto serviceData = obsSettings(config.serviceSettings());
        const auto outputData = obsSettings(config.output);
        service = obs_service_create_private("rtmp_custom", name.constData(), serviceData.get());
        output = obs_output_create("rtmp_output", name.constData(), outputData.get(), nullptr);
        if (output) signal_handler_connect(obs_output_get_signal_handler(output), "stop", stopped, this);
    }

    ~RunningOutput()
    {
        if (output) {
            signal_handler_disconnect(obs_output_get_signal_handler(output), "stop", stopped, this);
            obs_output_release(output);
        }
        obs_service_release(service);
    }

    static void stopped(void *data, calldata_t *params)
    {
        auto *self = static_cast<RunningOutput *>(data);
        self->result.store(calldata_int(params, "code") == OBS_OUTPUT_SUCCESS ? 1 : -1);
    }

    void stop()
    {
        if (stopping || result.load() != 0) return;
        stopping = true;
        if (obs_output_active(output)) obs_output_stop(output);
        else obs_output_force_stop(output);
    }

    QString sampleBitrate(bool live)
    {
        if (!live) {
            bitrateClock.invalidate();
            bitrate.clear();
            return {};
        }
        const auto bytes = obs_output_get_total_bytes(output);
        if (!bitrateClock.isValid() || bytes < lastBytes) {
            bitrateClock.start();
            lastBytes = bytes;
            bitrate.clear();
        } else if (const auto elapsed = bitrateClock.elapsed(); elapsed >= 1000) {
            const auto kbps = qRound64(double(bytes - lastBytes) * 8.0 / double(elapsed));
            bitrate = QString("%L1 kb/s").arg(kbps);
            bitrateClock.restart();
            lastBytes = bytes;
        }
        return bitrate.isEmpty() ? QString("— kb/s") : bitrate;
    }

    obs_service_t *service = nullptr;
    obs_output_t *output = nullptr;
    std::shared_ptr<VideoView> videoView;
    std::atomic<int> result{0};
    bool stopping = false;
    QElapsedTimer bitrateClock;
    uint64_t lastBytes = 0;
    QString bitrate;
};

struct Entry {
    Destination config;
    std::unique_ptr<RunningOutput> running;
    QString status;
};

struct DestinationRow : QWidget {
    DestinationRow()
    {
        auto *layout = new QGridLayout(this);
        layout->setContentsMargins(6, 3, 6, 3);
        enabled = new QCheckBox(this);
        enabled->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        enabled->setMinimumWidth(enabled->style()->pixelMetric(QStyle::PM_IndicatorWidth, nullptr, enabled) + 4);
        action = new QPushButton("Start", this);
        bitrate = new QLabel(this);
        bitrate->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        bitrate->setToolTip("Measured bitrate sent to this destination");
        scene = new QPushButton("Scene…", this);
        layout->addWidget(enabled, 0, 0);
        layout->addWidget(action, 0, 1);
        layout->addWidget(bitrate, 1, 0);
        layout->addWidget(scene, 1, 1);
        layout->setColumnStretch(0, 1);
        bitrate->hide();
        scene->hide();
    }

    QCheckBox *enabled;
    QPushButton *action;
    QLabel *bitrate;
    QPushButton *scene;
};

QJsonObject compatibleExport(const std::vector<Entry> &entries, int selected = -1)
{
    QJsonArray targets, video, audio;
    QSet<QString> videoIds, audioIds;
    const auto reference = [](const QJsonObject &config, const QString &source, QJsonArray &array, QSet<QString> &ids) {
        if (config.isEmpty()) return source;
        const auto id = config["id"].toString();
        if (!ids.contains(id)) {
            array.append(config);
            ids.insert(id);
        }
        return id;
    };
    for (size_t index = 0; index < entries.size(); ++index) {
        if (selected >= 0 && size_t(selected) != index) continue;
        const auto &config = entries[index].config;
        QJsonObject target{{"id", config.id}, {"name", config.name}, {"protocol", "RTMP"},
                           {"service-param", config.serviceSettings()}, {"output-param", config.output},
                           {"sync-start", config.autoStart}, {"sync-stop", config.autoStop},
                           {"enabled", config.enabled}};
        const auto videoId = reference(config.video, config.videoSource, video, videoIds);
        const auto audioId = reference(config.audio, config.audioSource, audio, audioIds);
        if (!videoId.isEmpty()) target["video-config"] = videoId;
        if (!audioId.isEmpty()) target["audio-config"] = audioId;
        targets.append(target);
    }
    return {{"targets", targets}, {"video_configs", video}, {"audio_configs", audio}};
}

bool compatibleImport(const QJsonObject &document, std::vector<Destination> &destinations, QString &error)
{
    if (!document["targets"].isArray()) {
        error = "Choose an obs-multi-rtmp JSON configuration.";
        return false;
    }
    QHash<QString, QJsonObject> video, audio;
    const auto profiles = [&document](const QString &field, QHash<QString, QJsonObject> &profiles) {
        for (const auto &value : document[field].toArray()) {
            auto profile = value.toObject();
            const auto id = profile["id"].toString();
            if (id.isEmpty() || profiles.contains(id) || profile["encoder"].toString().isEmpty()) return false;
            profile["id"] = newId();
            profiles.insert(id, profile);
        }
        return true;
    };
    if (!profiles("video_configs", video) || !profiles("audio_configs", audio)) {
        error = "The file contains invalid or duplicate encoder profiles.";
        return false;
    }
    const auto resolve = [](const QJsonValue &value, const QHash<QString, QJsonObject> &profiles,
                            QString &source, QJsonObject &config) {
        const auto id = value.toString();
        if (id.isEmpty() || id == streamEncoder || id == recordingEncoder) {
            source = id;
            return true;
        }
        config = profiles.value(id);
        return !config.isEmpty();
    };
    int number = 0;
    for (const auto &value : document["targets"].toArray()) {
        ++number;
        const auto target = value.toObject();
        const auto service = target["service-param"].toObject();
        Destination config;
        config.id = newId();
        config.name = target["name"].toString();
        config.server = service["server"].toString();
        config.key = service["key"].toString();
        config.auth = service["use_auth"].toBool();
        config.username = service["username"].toString();
        config.password = service["password"].toString();
        config.service = service;
        config.output = target["output-param"].toObject();
        config.autoStart = target["sync-start"].toBool();
        config.autoStop = target["sync-stop"].toBool(config.autoStart);
        config.enabled = target["enabled"].toBool(true);
        if (target["protocol"].toString("RTMP") != "RTMP" || !validServer(config.server)) {
            error = QString("Destination %1 must have an RTMP or RTMPS server URL.").arg(number);
            return false;
        }
        if (!resolve(target["video-config"], video, config.videoSource, config.video) ||
            !resolve(target["audio-config"], audio, config.audioSource, config.audio)) {
            error = QString("Destination %1 references a missing encoder profile.").arg(number);
            return false;
        }
        destinations.push_back(std::move(config));
    }
    return true;
}

class EncoderEditor : public QGroupBox {
public:
    EncoderEditor(bool video, const Destination &target, const std::vector<Entry> &entries)
        : QGroupBox(video ? "Video encoder" : "Audio encoder"), video_(video),
          original_(video ? target.video : target.audio)
    {
        auto *form = new QFormLayout(this);
        const auto initialSource = video ? target.videoSource : target.audioSource;
        encoder_.addItem("Use OBS streaming encoder", streamEncoder);
        encoder_.addItem("Use OBS recording encoder", recordingEncoder);
        const QString originalId = original_["id"].toString();
        QSet<QString> offered;
        for (const auto &entry : entries) {
            if (entry.config.id == target.id) continue;
            const auto profile = video ? entry.config.video : entry.config.audio;
            const auto id = profile["id"].toString();
            if (id.isEmpty() || offered.contains(id)) continue;
            offered.insert(id);
            encoder_.addItem("Share with " + entry.config.name, id);
            shared_.insert(id, profile);
        }
        const char *id = nullptr;
        const auto type = video ? OBS_ENCODER_VIDEO : OBS_ENCODER_AUDIO;
        for (size_t index = 0; obs_enum_encoder_types(index, &id); ++index) {
            if (obs_get_encoder_type(id) == type)
                encoder_.addItem(QString::fromUtf8(obs_encoder_get_display_name(id)), QString::fromUtf8(id));
        }
        auto initial = original_.isEmpty() ? initialSource : original_["encoder"].toString();
        if (shared_.contains(originalId)) initial = originalId;
        if (!initial.isEmpty() && encoder_.findData(initial) == -1)
            encoder_.addItem(initial + " (unavailable)", initial);
        encoder_.setCurrentIndex(qMax(0, encoder_.findData(initial)));
        form->addRow("Encoder", &encoder_);
        if (video_) {
            scene_.addItem("OBS program output", QString{});
            obs_frontend_source_list scenes{};
            obs_frontend_get_scenes(&scenes);
            for (size_t index = 0; index < scenes.sources.num; ++index) {
                const auto name = QString::fromUtf8(obs_source_get_name(scenes.sources.array[index]));
                scene_.addItem(name, name);
            }
            obs_frontend_source_list_free(&scenes);
            form->addRow("Scene", &scene_);
            size_.setPlaceholderText("Use OBS resolution");
            form->addRow("Resolution (width × height)", &size_);
            divisor_.setRange(1, 16);
            form->addRow("Frame-rate divisor", &divisor_);
        } else {
            for (int i = 0; i < MAX_AUDIO_MIXES; ++i) mixer_.addItem(QString::number(i + 1), i);
            vod_.addItem("None", -1);
            for (int i = 0; i < MAX_AUDIO_MIXES; ++i) vod_.addItem(QString::number(i + 1), i);
            form->addRow("Audio mixer", &mixer_);
            form->addRow("VOD track mixer", &vod_);
        }
        form->addRow(&properties_);
        connect(&encoder_, &QComboBox::currentIndexChanged, this, [this] { populate(); });
        populate();
    }

    bool read(QJsonObject &profile, QString &source)
    {
        const auto id = encoder_.currentData().toString();
        source.clear();
        if (id == streamEncoder || id == recordingEncoder) {
            profile = {};
            source = id;
            return true;
        }
        if (shared_.contains(id)) {
            profile = shared_.value(id);
            return true;
        }
        profile = original_["encoder"].toString() == id ? original_ : QJsonObject{};
        profile["encoder"] = id;
        auto parameters = profile["param"].toObject();
        for (const auto &write : values_) write(parameters);
        profile["param"] = parameters;
        if (video_) {
            const auto size = size_.text().trimmed();
            if (!size.isEmpty() && !resolution(size).isValid()) return false;
            const auto scene = scene_.currentData().toString();
            if (scene.isEmpty()) profile.remove("scene");
            else profile["scene"] = scene;
            if (size.isEmpty()) profile.remove("resolution");
            else profile["resolution"] = size;
            profile["fps-denominator"] = divisor_.value();
        } else {
            profile["mixerId"] = mixer_.currentData().toInt();
            QJsonArray tracks;
            if (vod_.currentData().toInt() >= 0)
                tracks.append(QJsonObject{{"output_track", 1}, {"mixer_track", vod_.currentData().toInt()}});
            for (const auto &track : profile["audioTracks"].toArray())
                if (track.toObject()["output_track"].toInt() != 1) tracks.append(track);
            profile["audioTracks"] = tracks;
        }
        if (profile["id"].toString().isEmpty() || (profile != original_ && shared_.contains(profile["id"].toString())))
            profile["id"] = newId();
        return true;
    }

private:
    void populate()
    {
        delete properties_.findChild<QWidget *>("encoder-properties", Qt::FindDirectChildrenOnly);
        if (!properties_.layout()) new QVBoxLayout(&properties_);
        auto *container = new QWidget(&properties_);
        container->setObjectName("encoder-properties");
        properties_.layout()->addWidget(container);
        auto *form = new QFormLayout(container);
        form->setContentsMargins(0, 0, 0, 0);
        values_.clear();
        const auto id = encoder_.currentData().toString();
        const auto profile = shared_.value(id, original_["encoder"].toString() == id ? original_ : QJsonObject{});
        const bool editable = id != streamEncoder && id != recordingEncoder && !shared_.contains(id);
        scene_.setEnabled(editable);
        size_.setEnabled(editable);
        divisor_.setEnabled(editable);
        mixer_.setEnabled(editable);
        vod_.setEnabled(editable);
        if (video_) {
            const auto scene = profile["scene"].toString();
            if (scene_.findData(scene) < 0) scene_.addItem(scene + " (unavailable)", scene);
            scene_.setCurrentIndex(scene_.findData(scene));
            size_.setText(profile["resolution"].toString());
            divisor_.setValue(profile["fps-denominator"].toInt(1));
        } else {
            mixer_.setCurrentIndex(qMax(0, mixer_.findData(profile["mixerId"].toInt())));
            vod_.setCurrentIndex(0);
            for (const auto &value : profile["audioTracks"].toArray()) {
                const auto track = value.toObject();
                if (track["output_track"].toInt() == 1)
                    vod_.setCurrentIndex(qMax(0, vod_.findData(track["mixer_track"].toInt())));
            }
        }
        if (!editable) return;
        const auto encoderId = id.toUtf8();
        std::unique_ptr<obs_properties_t, decltype(&obs_properties_destroy)> properties(
            obs_get_encoder_properties(encoderId.constData()), obs_properties_destroy);
        ObsData settings(obs_encoder_defaults(encoderId.constData()), obs_data_release);
        if (!properties || !settings) return;
        auto saved = obsSettings(profile["param"].toObject());
        obs_data_apply(settings.get(), saved.get());
        obs_properties_apply_settings(properties.get(), settings.get());
        for (auto *property = obs_properties_first(properties.get()); property; obs_property_next(&property)) {
            const auto key = QString::fromUtf8(obs_property_name(property));
            const auto label = QString::fromUtf8(obs_property_description(property));
            const auto name = key.toUtf8();
            QWidget *widget = nullptr;
            switch (obs_property_get_type(property)) {
            case OBS_PROPERTY_BOOL: {
                auto *input = new QCheckBox(container);
                input->setChecked(obs_data_get_bool(settings.get(), name.constData()));
                widget = input;
                values_.push_back([input, key](QJsonObject &data) { data[key] = input->isChecked(); });
                break;
            }
            case OBS_PROPERTY_INT: {
                auto *input = new QSpinBox(container);
                input->setRange(obs_property_int_min(property), obs_property_int_max(property));
                input->setSingleStep(qMax(1, obs_property_int_step(property)));
                input->setValue(int(obs_data_get_int(settings.get(), name.constData())));
                widget = input;
                values_.push_back([input, key](QJsonObject &data) { data[key] = input->value(); });
                break;
            }
            case OBS_PROPERTY_FLOAT: {
                auto *input = new QDoubleSpinBox(container);
                input->setDecimals(4);
                input->setRange(obs_property_float_min(property), obs_property_float_max(property));
                input->setSingleStep(obs_property_float_step(property));
                input->setValue(obs_data_get_double(settings.get(), name.constData()));
                widget = input;
                values_.push_back([input, key](QJsonObject &data) { data[key] = input->value(); });
                break;
            }
            case OBS_PROPERTY_TEXT: {
                auto *input = new QLineEdit(QString::fromUtf8(obs_data_get_string(settings.get(), name.constData())), container);
                widget = input;
                values_.push_back([input, key](QJsonObject &data) { data[key] = input->text(); });
                break;
            }
            case OBS_PROPERTY_LIST: {
                const auto format = obs_property_list_format(property);
                if (format != OBS_COMBO_FORMAT_STRING && format != OBS_COMBO_FORMAT_INT &&
                    format != OBS_COMBO_FORMAT_FLOAT) break;
                auto *input = new QComboBox(container);
                for (size_t i = 0; i < obs_property_list_item_count(property); ++i) {
                    QVariant value;
                    if (format == OBS_COMBO_FORMAT_INT) value = qlonglong(obs_property_list_item_int(property, i));
                    else if (format == OBS_COMBO_FORMAT_FLOAT) value = obs_property_list_item_float(property, i);
                    else value = QString::fromUtf8(obs_property_list_item_string(property, i));
                    input->addItem(QString::fromUtf8(obs_property_list_item_name(property, i)), value);
                }
                QVariant current;
                if (format == OBS_COMBO_FORMAT_INT) current = qlonglong(obs_data_get_int(settings.get(), name.constData()));
                else if (format == OBS_COMBO_FORMAT_FLOAT) current = obs_data_get_double(settings.get(), name.constData());
                else current = QString::fromUtf8(obs_data_get_string(settings.get(), name.constData()));
                if (input->findData(current) < 0) input->addItem(current.toString(), current);
                input->setCurrentIndex(input->findData(current));
                widget = input;
                values_.push_back([input, key](QJsonObject &data) {
                    data[key] = QJsonValue::fromVariant(input->currentData());
                });
                break;
            }
            default:
                break;
            }
            if (widget) {
                form->addRow(label, widget);
                auto writer = std::move(values_.back());
                QJsonObject baseline;
                writer(baseline);
                values_.back() = [writer = std::move(writer), baseline = baseline.value(key), key](QJsonObject &data) {
                    QJsonObject current;
                    writer(current);
                    if (current.value(key) != baseline) data[key] = current.value(key);
                };
            }
        }
    }

    bool video_;
    QJsonObject original_;
    QHash<QString, QJsonObject> shared_;
    QComboBox encoder_, scene_, mixer_, vod_;
    QLineEdit size_;
    QSpinBox divisor_;
    QWidget properties_;
    std::vector<std::function<void(QJsonObject &)>> values_;
};
}

struct MultistreamDock::State {
    explicit State(MultistreamDock *widget) : owner(widget)
    {
        auto *layout = new QVBoxLayout(owner);
        layout->setContentsMargins(6, 6, 6, 6);
        auto *manage = new QPushButton("Menu", owner);
        manage->setAccessibleName("Destinations menu");
        manage->setToolTip("Manage destinations");
        layout->addWidget(manage, 0, Qt::AlignLeft);
        list = new QListWidget(owner);
        list->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        list->setContextMenuPolicy(Qt::CustomContextMenu);
        layout->addWidget(list);
        notice = new QLabel(owner);
        notice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        notice->setTextFormat(Qt::PlainText);
        notice->setWordWrap(true);
        layout->addWidget(notice);
        all = new QPushButton("Start all enabled", owner);
        layout->addWidget(all);

        QJsonObject data;
        writable = loadMultistreamSettings(data);
        if (!writable) notice->setText("Could not read the encrypted destination settings.");
        for (const auto &value : data["destinations"].toArray()) {
            entries.push_back({Destination::fromJson(value.toObject()), {}, {}});
            addRow();
        }
        if (!entries.empty()) list->setCurrentRow(0);

        QObject::connect(list, &QListWidget::currentRowChanged, owner, [this] { refresh(); });
        QObject::connect(manage, &QPushButton::clicked, owner, [this, manage] {
            showMenu(manage->mapToGlobal(QPoint(0, manage->height())), nullptr, true);
        });
        QObject::connect(list, &QListWidget::customContextMenuRequested, owner, [this](const QPoint &point) {
            showMenu(list->viewport()->mapToGlobal(point), list->itemAt(point));
        });
        QObject::connect(all, &QPushButton::clicked, owner, [this] {
            if (closed) return;
            if (hasRunningOutput()) {
                for (auto &entry : entries)
                    if (entry.running) entry.running->stop();
            } else {
                for (auto &entry : entries) startOutput(entry);
            }
            refresh();
        });
        auto *poll = new QTimer(owner);
        QObject::connect(poll, &QTimer::timeout, owner, [this] { refresh(); });
        poll->start(500);
        obs_frontend_add_event_callback(frontendEvent, this);
        refresh();
    }

    static void frontendEvent(enum obs_frontend_event event, void *data)
    {
        auto *self = static_cast<State *>(data);
        if (event == OBS_FRONTEND_EVENT_EXIT) {
            self->owner->shutdown();
            return;
        }
        if (event != OBS_FRONTEND_EVENT_STREAMING_STARTED && event != OBS_FRONTEND_EVENT_STREAMING_STOPPING) return;
        QMetaObject::invokeMethod(self->owner, [self, event] {
            if (self->closed) return;
            for (auto &entry : self->entries) {
                if (event == OBS_FRONTEND_EVENT_STREAMING_STARTED && entry.config.autoStart &&
                    obs_frontend_streaming_active())
                    self->startOutput(entry);
                if (event == OBS_FRONTEND_EVENT_STREAMING_STOPPING && entry.config.autoStop && entry.running)
                    entry.running->stop();
            }
            self->refresh();
        }, Qt::QueuedConnection);
    }

    Entry *selected()
    {
        const int row = list->currentRow();
        return row >= 0 && size_t(row) < entries.size() ? &entries[size_t(row)] : nullptr;
    }

    bool hasRunningOutput() const
    {
        return std::any_of(entries.begin(), entries.end(), [](const Entry &entry) { return bool(entry.running); });
    }

    void chooseLiveScene(const Entry &entry, QPushButton *button)
    {
        if (!entry.running || !entry.running->videoView || entry.running->stopping || entry.running->result.load() != 0)
            return;
        const auto id = entry.config.id;
        const std::weak_ptr<VideoView> currentView = entry.running->videoView;
        auto &view = *entry.running->videoView;
        const Source current(obs_view_get_source(view.view, 0), obs_source_release);
        const bool shared = std::count_if(entries.begin(), entries.end(), [&view](const Entry &peer) {
            return peer.running && peer.running->videoView.get() == &view && !peer.running->stopping &&
                peer.running->result.load() == 0;
        }) > 1;
        QMenu menu(owner);
        if (shared) menu.addSection("Applies to destinations sharing this video encoder");
        auto addScene = [&menu](const QString &label, const QString &name, bool selected) {
            auto *action = menu.addAction(label);
            action->setData(name);
            action->setCheckable(true);
            action->setChecked(selected);
        };
        addScene("OBS program output", {}, view.followsProgram);
        obs_frontend_source_list scenes{};
        obs_frontend_get_scenes(&scenes);
        for (size_t index = 0; index < scenes.sources.num; ++index) {
            auto *source = scenes.sources.array[index];
            const auto name = QString::fromUtf8(obs_source_get_name(source));
            addScene(QString(name).replace("&", "&&"), name, !view.followsProgram && source == current.get());
        }
        obs_frontend_source_list_free(&scenes);

        const auto *choice = menu.exec(button->mapToGlobal(QPoint(0, button->height())));
        if (closed || !choice) return;
        const auto target = std::find_if(entries.begin(), entries.end(), [&id](const Entry &candidate) {
            return candidate.config.id == id;
        });
        const auto activeView = currentView.lock();
        if (!activeView || target == entries.end() || !target->running || target->running->videoView != activeView ||
            target->running->stopping || target->running->result.load() != 0)
            return;
        if (!activeView->selectScene(choice->data().toString()))
            QMessageBox::warning(owner, "Creatora Multistream", "The chosen scene is no longer available.");
    }

    void showMenu(const QPoint &position, QListWidgetItem *item, bool includeSelection = false)
    {
        if (closed) return;
        if (item) list->setCurrentItem(item);
        const int row = item || includeSelection ? list->currentRow() : -1;
        QMenu menu(owner);
        QAction *add = nullptr, *import = nullptr, *exportAll = nullptr;
        QAction *edit = nullptr, *remove = nullptr, *exportOne = nullptr;
        if (!item) {
            add = menu.addAction("Add destination");
            import = menu.addAction("Import configuration…");
            exportAll = menu.addAction("Export configuration…");
            add->setEnabled(writable);
            import->setEnabled(writable);
            exportAll->setEnabled(!entries.empty());
        }
        if (row >= 0) {
            if (!item) menu.addSeparator();
            edit = menu.addAction("Edit destination");
            remove = menu.addAction("Remove destination");
            exportOne = menu.addAction("Export destination…");
            edit->setEnabled(writable && !entries[size_t(row)].running);
            remove->setEnabled(edit->isEnabled());
        }
        auto *action = menu.exec(position);
        if (closed || !action) return;
        if (action == add) configure(-1);
        else if (action == import) importConfiguration();
        else if (action == exportAll) exportConfiguration();
        else if (action == edit) configure(row);
        else if (action == remove) removeSelected();
        else if (action == exportOne) exportConfiguration(row);
    }

    void addRow()
    {
        auto *item = new QListWidgetItem;
        auto *row = new DestinationRow;
        const int rowMinimum = row->minimumSizeHint().width() + 2 * list->frameWidth() +
            list->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, list);
        list->setMinimumWidth(qMax(list->minimumWidth(), rowMinimum));
        item->setSizeHint(QSize(0, row->sizeHint().height()));
        list->addItem(item);
        list->setItemWidget(item, row);
        row->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(row, &QWidget::customContextMenuRequested, row, [this, row, item](const QPoint &point) {
            showMenu(row->mapToGlobal(point), item);
        });
        QObject::connect(row->enabled, &QCheckBox::toggled, row, [this, item](bool enabled) {
            const int index = list->row(item);
            if (closed || !writable || index < 0) return;
            list->setCurrentItem(item);
            auto config = entries[size_t(index)].config;
            config.enabled = enabled;
            if (save(index, &config)) {
                entries[size_t(index)].config.enabled = enabled;
                entries[size_t(index)].status.clear();
            }
            refresh();
        });
        QObject::connect(row->action, &QPushButton::clicked, row, [this, item] {
            const int index = list->row(item);
            if (closed || index < 0) return;
            list->setCurrentItem(item);
            auto &entry = entries[size_t(index)];
            if (entry.running) entry.running->stop();
            else startOutput(entry);
            refresh();
        });
        QObject::connect(row->scene, &QPushButton::clicked, row, [this, item, row] {
            const int index = list->row(item);
            if (closed || index < 0) return;
            list->setCurrentItem(item);
            chooseLiveScene(entries[size_t(index)], row->scene);
        });
    }

    bool save(int row, const Destination *value)
    {
        QJsonArray targets;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (int(i) != row) targets.append(entries[i].config.json());
            else if (value) targets.append(value->json());
        }
        if (row < 0 && value) targets.append(value->json());
        return persist(targets);
    }

    bool persist(const QJsonArray &targets)
    {
        if (saveMultistreamSettings({{"destinations", targets}})) return true;
        QMessageBox::warning(owner, "Creatora Multistream", "Could not save destinations in encrypted local storage.");
        return false;
    }

    void importConfiguration()
    {
        if (closed || !writable) return;
        const auto path = QFileDialog::getOpenFileName(owner, "Import obs-multi-rtmp configuration", {}, "JSON (*.json)");
        if (path.isEmpty() || closed) return;
        QFile file(path);
        constexpr qint64 maxFileSize = 2 * 1024 * 1024;
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxFileSize) {
            QMessageBox::warning(owner, "Creatora Multistream", "Choose a readable JSON file up to 2 MB.");
            return;
        }
        std::vector<Destination> imported;
        QString error;
        if (!compatibleImport(QJsonDocument::fromJson(file.read(maxFileSize + 1)).object(), imported, error) ||
            imported.empty()) {
            QMessageBox::warning(owner, "Creatora Multistream",
                                 error.isEmpty() ? "The file has no streaming destinations." : error);
            return;
        }
        if (QMessageBox::question(owner, "Import destinations",
            QString("Add %1 destinations to the dock? Imported destinations may be configured to start with OBS.")
                .arg(imported.size())) != QMessageBox::Yes || closed) return;
        QJsonArray targets;
        for (const auto &entry : entries) targets.append(entry.config.json());
        for (const auto &config : imported) targets.append(config.json());
        if (!persist(targets)) return;
        const int first = list->count();
        for (auto &config : imported) {
            entries.push_back({std::move(config), {}, {}});
            addRow();
        }
        list->setCurrentRow(first);
        refresh();
    }

    void exportConfiguration(int row = -1)
    {
        if (closed || entries.empty()) return;
        if (QMessageBox::question(owner, "Export destinations",
            "The compatible JSON file contains your stream keys and passwords in plain text. Export it?") !=
            QMessageBox::Yes || closed) return;
        auto path = QFileDialog::getSaveFileName(owner, "Export obs-multi-rtmp configuration",
                                                "obs-multi-rtmp.json", "JSON (*.json)");
        if (path.isEmpty() || closed) return;
        QSaveFile file(path);
        const auto bytes = QJsonDocument(compatibleExport(entries, row)).toJson();
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            QMessageBox::warning(owner, "Creatora Multistream", "Could not write the configuration file.");
    }

    void configure(int row)
    {
        if (closed || !writable) return;
        Destination config;
        if (row >= 0) {
            if (entries[size_t(row)].running) return;
            config = entries[size_t(row)].config;
        } else {
            config.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        QDialog dialog(owner);
        dialog.setWindowTitle(row < 0 ? "Add stream destination" : "Edit stream destination");
        dialog.resize(780, 650);
        QVBoxLayout layout(&dialog);
        QFormLayout identity;
        QTabWidget sections;
        layout.addLayout(&identity);
        layout.addWidget(&sections);
        QWidget platform;
        QFormLayout form(&platform);
        sections.addTab(&platform, "Destination");
        QLineEdit name(config.name), server(config.server), key(config.key);
        QLineEdit username(config.username), password(config.password);
        key.setEchoMode(QLineEdit::Password);
        password.setEchoMode(QLineEdit::Password);
        server.setPlaceholderText("rtmps://example.com/live");
        QCheckBox enabled("Enable destination"), auth("Use server authentication");
        enabled.setChecked(config.enabled);
        auth.setChecked(config.auth);
        username.setEnabled(config.auth);
        password.setEnabled(config.auth);
        QObject::connect(&auth, &QCheckBox::toggled, &username, &QLineEdit::setEnabled);
        QObject::connect(&auth, &QCheckBox::toggled, &password, &QLineEdit::setEnabled);
        identity.addRow("Name", &name);
        form.addRow(&enabled);
        form.addRow("Server URL", &server);
        form.addRow("Stream key", &key);
        form.addRow(&auth);
        form.addRow("Username", &username);
        form.addRow("Password", &password);
        QCheckBox showKey("Show stream key");
        QObject::connect(&showKey, &QCheckBox::toggled, &key, [&key](bool shown) {
            key.setEchoMode(shown ? QLineEdit::Normal : QLineEdit::Password);
        });
        form.addRow(&showKey);
        QScrollArea encoding;
        encoding.setWidgetResizable(true);
        auto *encoderPage = new QWidget;
        encoding.setWidget(encoderPage);
        QHBoxLayout encoderLayout(encoderPage);
        EncoderEditor video(true, config, entries), audio(false, config, entries);
        encoderLayout.addWidget(&video, 2, Qt::AlignTop);
        encoderLayout.addWidget(&audio, 1, Qt::AlignTop);
        sections.addTab(&encoding, "Video & audio");
        QWidget behavior;
        QFormLayout outputForm(&behavior);
        auto *autoStart = new QCheckBox("Start with OBS streaming", &behavior);
        auto *autoStop = new QCheckBox("Stop with OBS streaming", &behavior);
        autoStart->setChecked(config.autoStart);
        autoStop->setChecked(config.autoStop);
        QPlainTextEdit outputParameters(QString::fromUtf8(QJsonDocument(config.output).toJson()));
        outputForm.addRow(autoStart);
        outputForm.addRow(autoStop);
        outputForm.addRow("Advanced OBS output settings (JSON)", &outputParameters);
        sections.addTab(&behavior, "Output & sync");
        QLabel error;
        error.setWordWrap(true);
        layout.addWidget(&error);
        QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        layout.addWidget(&buttons);
        QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const QUrl url(server.text().trimmed(), QUrl::StrictMode);
            if (name.text().trimmed().isEmpty() || key.text().trimmed().isEmpty() ||
                !validServer(server.text().trimmed()) ||
                (auth.isChecked() && (username.text().trimmed().isEmpty() || password.text().isEmpty()))) {
                error.setText("Enter a name, RTMP or RTMPS server without embedded credentials, and stream key.");
                return;
            }
            if (closed || (row >= 0 && entries[size_t(row)].running)) {
                error.setText("Stop this destination before changing its settings.");
                return;
            }
            const auto output = QJsonDocument::fromJson(outputParameters.toPlainText().toUtf8());
            if (!output.isObject()) {
                error.setText("Advanced output settings must be a JSON object.");
                return;
            }
            if (!video.read(config.video, config.videoSource) || !audio.read(config.audio, config.audioSource)) {
                error.setText("Use an even width and height in the format 1920x1080, or leave resolution empty.");
                return;
            }
            config.name = name.text().trimmed();
            config.server = url.toString(QUrl::FullyEncoded);
            config.key = key.text().trimmed();
            config.username = auth.isChecked() ? username.text() : QString{};
            config.password = auth.isChecked() ? password.text() : QString{};
            config.auth = auth.isChecked();
            config.autoStart = autoStart->isChecked();
            config.autoStop = autoStop->isChecked();
            config.enabled = enabled.isChecked();
            config.output = output.object();
            if (save(row, &config)) dialog.accept();
        });
        if (dialog.exec() != QDialog::Accepted) return;
        if (row >= 0) entries[size_t(row)].config = config;
        else {
            entries.push_back({config, {}, {}});
            addRow();
            list->setCurrentRow(list->count() - 1);
        }
        refresh();
    }

    void removeSelected()
    {
        const int row = list->currentRow();
        auto *entry = selected();
        if (!entry || entry->running) return;
        if (QMessageBox::question(owner, "Creatora Multistream", "Remove this stream destination?") != QMessageBox::Yes ||
            closed || entry->running || !save(row, nullptr)) return;
        entries.erase(entries.begin() + row);
        delete list->takeItem(row);
        refresh();
    }

    void startOutput(Entry &entry)
    {
        if (closed || entry.running || !entry.config.enabled) return;
        const auto &config = entry.config;
        auto running = std::make_unique<RunningOutput>(config);
        if (!running->output || !running->service) {
            entry.status = "OBS RTMP output is unavailable.";
            return;
        }
        if (!validServer(config.server) || config.key.isEmpty()) {
            entry.status = "Set the destination server and stream key before starting.";
            return;
        }
        obs_output_set_service(running->output, running->service);
        const auto video = videoEncoder(config, *running);
        if (!video) {
            entry.status = "Video encoder unavailable. Check the encoder, scene, resolution, and frame rate.";
            return;
        }
        obs_output_set_video_encoder(running->output, video.get());
        const auto audio = audioEncoder(config, 0, config.audio["mixerId"].toInt());
        if (!audio) {
            entry.status = "Audio encoder unavailable. Check the encoder and audio mixer.";
            return;
        }
        obs_output_set_audio_encoder(running->output, audio.get(), 0);
        size_t nextSlot = 1;
        for (const auto &value : config.audio["audioTracks"].toArray()) {
            const auto track = value.toObject();
            const int slot = track["output_track"].toInt(-1);
            if (slot != int(nextSlot) || nextSlot >= MAX_AUDIO_MIXES ||
                !(obs_output_get_flags(running->output) & OBS_OUTPUT_MULTI_TRACK)) {
                entry.status = "This RTMP output cannot use the configured additional audio tracks.";
                return;
            }
            const auto encoder = audioEncoder(config, nextSlot, track["mixer_track"].toInt(-1));
            if (!encoder) {
                entry.status = "An additional audio track uses an unavailable mixer or encoder.";
                return;
            }
            obs_output_set_audio_encoder(running->output, encoder.get(), nextSlot++);
        }
        obs_output_set_reconnect_settings(running->output, 5, 2);
        if (!obs_output_start(running->output)) {
            entry.status = "Could not start. Check the destination settings and OBS output configuration.";
            return;
        }
        entry.status.clear();
        entry.running = std::move(running);
    }

    Encoder primaryEncoder(const QString &source, bool video)
    {
        std::unique_ptr<obs_output_t, decltype(&obs_output_release)> output(
            source == recordingEncoder ? obs_frontend_get_recording_output() : obs_frontend_get_streaming_output(),
            obs_output_release);
        auto *encoder = output ? (video ? obs_output_get_video_encoder(output.get())
                                        : obs_output_get_audio_encoder(output.get(), 0)) : nullptr;
        return {obs_encoder_get_ref(encoder), obs_encoder_release};
    }

    Encoder videoEncoder(const Destination &config, RunningOutput &running)
    {
        if (config.video.isEmpty()) return primaryEncoder(config.videoSource, true);
        for (const auto &peer : entries) {
            if (peer.running && !peer.running->stopping && peer.running->result.load() == 0 &&
                peer.config.video == config.video) {
                running.videoView = peer.running->videoView;
                return {obs_encoder_get_ref(obs_output_get_video_encoder(peer.running->output)), obs_encoder_release};
            }
        }
        const auto id = config.video["encoder"].toString().toUtf8();
        const auto name = ("creatora-video-" + config.id).toUtf8();
        const auto params = obsSettings(config.video["param"].toObject());
        Encoder encoder(obs_video_encoder_create(id.constData(), name.constData(), params.get(), nullptr), obs_encoder_release);
        if (!encoder || !obs_encoder_get_codec(encoder.get())) return {nullptr, obs_encoder_release};
        const auto size = config.video["resolution"].toString();
        if (!size.isEmpty()) {
            const auto dimensions = resolution(size);
            if (!dimensions.isValid()) return {nullptr, obs_encoder_release};
            obs_encoder_set_gpu_scale_type(encoder.get(), OBS_SCALE_BICUBIC);
            obs_encoder_set_scaled_size(encoder.get(), uint32_t(dimensions.width()), uint32_t(dimensions.height()));
        }
        const int divisor = config.video["fps-denominator"].toInt(1);
        if (divisor < 1 || divisor > 16 || (divisor > 1 && !obs_encoder_set_frame_rate_divisor(encoder.get(), uint32_t(divisor))))
            return {nullptr, obs_encoder_release};
        running.videoView = std::make_shared<VideoView>();
        if (!running.videoView->selectScene(config.video["scene"].toString())) return {nullptr, obs_encoder_release};
        auto *media = obs_view_add(running.videoView->view);
        if (!media) return {nullptr, obs_encoder_release};
        obs_encoder_set_video(encoder.get(), media);
        return encoder;
    }

    Encoder audioEncoder(const Destination &config, size_t slot, int mixer)
    {
        if (config.audio.isEmpty()) return primaryEncoder(config.audioSource, false);
        if (mixer < 0 || mixer >= MAX_AUDIO_MIXES || !obs_get_audio()) return {nullptr, obs_encoder_release};
        for (const auto &peer : entries) {
            if (peer.running && !peer.running->stopping && peer.running->result.load() == 0 &&
                peer.config.audio == config.audio)
                return {obs_encoder_get_ref(obs_output_get_audio_encoder(peer.running->output, slot)), obs_encoder_release};
        }
        const auto id = config.audio["encoder"].toString().toUtf8();
        const auto name = QString("creatora-audio-%1-%2").arg(config.id).arg(slot).toUtf8();
        const auto params = obsSettings(config.audio["param"].toObject());
        Encoder encoder(obs_audio_encoder_create(id.constData(), name.constData(), params.get(), size_t(mixer), nullptr),
                        obs_encoder_release);
        if (!encoder || !obs_encoder_get_codec(encoder.get())) return {nullptr, obs_encoder_release};
        obs_encoder_set_audio(encoder.get(), obs_get_audio());
        return encoder;
    }

    void refresh()
    {
        if (closed) return;
        for (size_t index = 0; index < entries.size() && int(index) < list->count(); ++index) {
            auto &entry = entries[index];
            QString state = entry.config.enabled ? "Idle" : "Disabled";
            bool live = false;
            if (entry.running) {
                const int result = entry.running->result.load();
                if (result != 0) {
                    if (result < 0) entry.status = "Connection failed or disconnected. Check the destination and network.";
                    entry.running.reset();
                } else {
                    auto *output = entry.running->output;
                    if (entry.running->stopping) state = "Stopping";
                    else if (obs_output_reconnecting(output)) state = "Reconnecting";
                    else if (obs_output_active(output)) {
                        live = true;
                        state = "Live";
                    }
                    else state = "Connecting";
                }
            }
            if (entry.config.enabled && !entry.status.isEmpty()) state = "Error";
            auto *item = list->item(int(index));
            auto *row = static_cast<DestinationRow *>(list->itemWidget(item));
            if (!row) continue;
            const QSignalBlocker block(row->enabled);
            row->enabled->setChecked(entry.config.enabled);
            row->enabled->setEnabled(writable);
            row->enabled->setText(QString(entry.config.name).replace("&", "&&") + " · " + state);
            const auto bitrate = entry.running ? entry.running->sampleBitrate(live) : QString{};
            row->enabled->setToolTip(entry.config.name.toHtmlEscaped() + " · " + state +
                                     (bitrate.isEmpty() ? QString{} : " · " + bitrate));
            row->action->setText(entry.running ? "Stop" : "Start");
            row->action->setAccessibleName(row->action->text() + " " + entry.config.name);
            row->action->setEnabled(entry.running ? !entry.running->stopping : entry.config.enabled);
            const auto view = entry.running ? entry.running->videoView : nullptr;
            if (view && !entry.running->stopping) view->updateProgram();
            row->bitrate->setText(bitrate);
            row->bitrate->setVisible(live);
            row->scene->setVisible(bool(entry.running));
            row->scene->setEnabled(view && !entry.running->stopping);
            row->scene->setAccessibleName("Scene for " + entry.config.name);
            row->scene->setToolTip(view ? "Change the live scene"
                                       : "This destination follows the shared OBS video encoder");
            const QSize rowSize(0, row->sizeHint().height());
            if (item->sizeHint() != rowSize) item->setSizeHint(rowSize);
        }
        const auto *entry = selected();
        const bool running = hasRunningOutput();
        all->setText(running ? "Stop all active" : "Start all enabled");
        all->setEnabled(std::any_of(entries.begin(), entries.end(), [running](const Entry &entry) {
            return running ? entry.running && !entry.running->stopping : entry.config.enabled;
        }));
        if (writable) notice->setText(entry ? entry->status : QString{});
    }

    MultistreamDock *owner;
    QListWidget *list;
    QPushButton *all;
    QLabel *notice;
    std::vector<Entry> entries;
    bool writable = false, closed = false;
};

MultistreamDock::MultistreamDock() : state_(std::make_unique<State>(this)) {}
MultistreamDock::~MultistreamDock() { shutdown(); }

void MultistreamDock::shutdown()
{
    if (state_->closed) return;
    state_->closed = true;
    obs_frontend_remove_event_callback(State::frontendEvent, state_.get());
    for (auto &entry : state_->entries) {
        if (!entry.running) continue;
        if (entry.running->result.load() == 0) obs_output_force_stop(entry.running->output);
        entry.running.reset();
    }
}
