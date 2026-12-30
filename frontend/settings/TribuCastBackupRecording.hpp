// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "TribuCastBackupPolicy.hpp"
#include <obs.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <QAction>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLockFile>
#include <QMainWindow>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStatusBar>
#include <QStorageInfo>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <atomic>
#include <limits>
#include <memory>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

// Recording-output pilot: one independent file output, no changes to OBS's
// normal recording, schedule, encoder configuration, or streaming controls.
// All controller mutations run on the OBS GUI thread. Output callbacks only
// publish atomics. No video is ever deleted by this code.
namespace tribucast_backup_recording {
namespace rules = tribucast_backup_policy;
inline constexpr int Unknown = (std::numeric_limits<int>::min)();
inline constexpr const char *ProfileSection = "TribuCastBackup";
inline QString nowUtc() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }

struct Admin {
    rules::Policy policy;
    QString root;
    rules::Bytes simulated;
};
inline Admin readAdmin() {
    Admin a;
#ifdef _WIN32
    QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\TribuCast\\OBSBackup"),
                  QSettings::Registry64Format);
    reg.setFallbacksEnabled(false);
    bool enabledOK = false, warnOK = false, startOK = false, stopOK = false, daysOK = false;
    const auto enabled = reg.value(QStringLiteral("RecordingAllowed"), 0).toUInt(&enabledOK);
    const auto warn = reg.value(QStringLiteral("WarnGB"), 20).toUInt(&warnOK);
    const auto start = reg.value(QStringLiteral("StartGB"), 10).toUInt(&startOK);
    const auto stop = reg.value(QStringLiteral("StopGB"), 5).toUInt(&stopOK);
    const auto days = reg.value(QStringLiteral("RetentionDays"), 30).toUInt(&daysOK);
    a.root = QDir::fromNativeSeparators(reg.value(QStringLiteral("ApprovedRecordingRoot")).toString());
    a.policy.warn = warn * rules::GB;
    a.policy.start = start * rules::GB;
    a.policy.stop = stop * rules::GB;
    a.policy.retentionDays = days;
    a.policy.allowed = enabledOK && enabled == 1 && warnOK && startOK && stopOK
        && daysOK && a.policy.valid() && !a.root.isEmpty() &&
        reg.status() == QSettings::NoError;
    if (reg.contains(QStringLiteral("SimulateFreeGB"))) {
        bool ok = false;
        const auto value = reg.value(QStringLiteral("SimulateFreeGB")).toUInt(&ok);
        if (!ok) a.policy.allowed = false;
        else a.simulated = value * rules::GB;
    }
#endif
    return a;
}

inline bool samePath(const QString &a, const QString &b) {
    return QDir::cleanPath(a).compare(QDir::cleanPath(b), Qt::CaseInsensitive) == 0;
}
// Restrict the pilot to existing local fixed-volume directories and reject
// reparse points along every component. Not a defense against concurrent
// adversarial path substitution; no retention deletion is implemented.
inline bool safeDirectory(const QString &path) {
#ifdef _WIN32
    const QString p = QDir::fromNativeSeparators(path);
    if (p.size() < 3 || !p.at(0).isLetter() || p.at(1) != QLatin1Char(':') ||
        p.at(2) != QLatin1Char('/') || p.indexOf(QLatin1Char(':'), 2) != -1 ||
        p != QDir::cleanPath(p))
        return false;
    const auto drive = QDir::toNativeSeparators(p.left(3)).toStdWString();
    if (GetDriveTypeW(drive.c_str()) != DRIVE_FIXED) return false;
    const auto parts = p.mid(3).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString current = p.left(3);
    for (const auto &part : parts) {
        if (part == QStringLiteral(".") || part == QStringLiteral("..")) return false;
        if (!current.endsWith(QLatin1Char('/'))) current += QLatin1Char('/');
        current += part;
        const auto native = QDir::toNativeSeparators(current).toStdWString();
        const DWORD attr = GetFileAttributesW(native.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
            (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    const QFileInfo info(p);
    return info.isDir() && !info.canonicalFilePath().isEmpty() &&
        samePath(info.canonicalFilePath(), p);
#else
    Q_UNUSED(path);
    return false;
#endif
}
inline QString approvedRoot(const Admin &a) {
    const auto p = QDir::cleanPath(a.root);
    return a.policy.allowed && p.size() > 3 && safeDirectory(p) ? p : QString{};
}
inline bool safeRegularFile(const QString &path) {
#ifdef _WIN32
    if (!safeDirectory(QFileInfo(path).absolutePath())) return false;
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    const DWORD attr = GetFileAttributesW(native.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attr & FILE_ATTRIBUTE_REPARSE_POINT) && QFileInfo(path).isFile();
#else
    Q_UNUSED(path);
    return false;
#endif
}
inline rules::Bytes freeBytes(const QString &path, rules::Bytes simulated) {
    if (!safeDirectory(path)) return {};
    QStorageInfo volume(path);
    volume.refresh();
    if (!volume.isValid() || !volume.isReady() || volume.isReadOnly() || volume.bytesAvailable() < 0)
        return {};
    return rules::restrictForTest(static_cast<std::uint64_t>(volume.bytesAvailable()), simulated);
}
inline bool selectedTribuCast(obs_service_t *service) {
    if (!service) return false;
    obs_data_t *settings = obs_service_get_settings(service);
    if (!settings) return false;
    const bool yes = QString::fromUtf8(obs_data_get_string(settings, "service")) == QStringLiteral("TribuCast");
    obs_data_release(settings);
    return yes;
}
inline bool optedIn() {
    auto *cfg = obs_frontend_get_profile_config();
    return cfg && config_get_bool(cfg, ProfileSection, "Enabled");
}
inline bool nativeAutoRecording() {
    auto *cfg = obs_frontend_get_user_config();
    return cfg && config_get_bool(cfg, "BasicWindow", "RecordWhenStreaming");
}
inline bool isSimple() {
    auto *cfg = obs_frontend_get_profile_config();
    return cfg && QString::fromUtf8(config_get_string(cfg, "Output", "Mode")) == QStringLiteral("Simple")
        && !config_get_bool(cfg, "Stream1", "EnableMultitrackVideo");
}

struct SignalFlags {
    std::atomic<int> stopCode{Unknown};
    std::atomic<bool> interrupted{false};
};
inline void stopSignal(void *data, calldata_t *params) {
    auto *flags = static_cast<SignalFlags *>(data);
    flags->stopCode.store(static_cast<int>(calldata_int(params, "code")));
}
inline void reconnectSignal(void *data, calldata_t *) {
    static_cast<SignalFlags *>(data)->interrupted.store(true);
}
inline void attach(obs_output_t *out, SignalFlags &flags, bool stream) {
    flags.stopCode.store(Unknown);
    flags.interrupted.store(false);
    auto *handler = obs_output_get_signal_handler(out);
    signal_handler_connect(handler, "stop", stopSignal, &flags);
    if (stream) signal_handler_connect(handler, "reconnect", reconnectSignal, &flags);
}
inline void detach(obs_output_t *out, SignalFlags &flags, bool stream) {
    if (!out) return;
    auto *handler = obs_output_get_signal_handler(out);
    signal_handler_disconnect(handler, "stop", stopSignal, &flags);
    if (stream) signal_handler_disconnect(handler, "reconnect", reconnectSignal, &flags);
    obs_output_release(out);
}

struct Journal {
    QString id, dir, root, started, ended, state, reason;
    bool protectedRecording = true;
    bool manual = false;
    QString file() const { return QDir(dir).filePath(QStringLiteral("recording.mkv")); }
    QString manifest() const { return QDir(dir).filePath(QStringLiteral("backup.json")); }
    bool exists() const { return !id.isEmpty(); }
    bool write() const {
        if (!exists() || !safeDirectory(dir)) return false;
        const QString path = manifest();
        if (QFileInfo::exists(path) && !safeRegularFile(path)) return false;
        QJsonObject j{
            {QStringLiteral("schema"), 1}, {QStringLiteral("recordingId"), id},
            {QStringLiteral("createdBy"), QStringLiteral("TribuCast OBS backup pilot")},
            {QStringLiteral("file"), QStringLiteral("recording.mkv")},
            {QStringLiteral("state"), state}, {QStringLiteral("startedUtc"), started},
            {QStringLiteral("completedUtc"), ended}, {QStringLiteral("protected"), protectedRecording},
            {QStringLiteral("manualProtect"), manual}, {QStringLiteral("reason"), reason},
            {QStringLiteral("automaticDeletionEligible"), false}
        };
        QSaveFile f(path);
        f.setDirectWriteFallback(false);
        if (!f.open(QIODevice::WriteOnly)) return false;
        const auto bytes = QJsonDocument(j).toJson(QJsonDocument::Indented);
        if (f.write(bytes) != bytes.size()) { f.cancelWriting(); return false; }
        return f.commit();
    }
};

class Controller {
    QTimer timer;
    QElapsedTimer spaceClock;
    QElapsedTimer stopClock;
    QElapsedTimer startClock;
    obs_output_t *stream = nullptr; // owned frontend reference
    obs_output_t *backup = nullptr; // owned independent muxer
    SignalFlags streamFlags, fileFlags;
    std::unique_ptr<QLockFile> rootLock;
    Journal journal, last;
    rules::Completion completion;
    QString status = QStringLiteral("Ready. No automatic recording in progress.");
    rules::Bytes measured;
    bool eventOpen = false, streamEnded = false, stopping = false, forced = false;
    bool warning = false, shutdownDone = false;

    void notify(const QString &text, bool warn = false) {
        status = text;
        const QByteArray msg = text.toUtf8();
        blog(warn ? LOG_WARNING : LOG_INFO, "[TribuCast backup] %s", msg.constData());
        auto *main = static_cast<QWidget *>(obs_frontend_get_main_window());
        if (auto *window = qobject_cast<QMainWindow *>(main))
            window->statusBar()->showMessage(text, warn ? 20000 : 10000);
    }
    void releaseBackup() {
        auto *out = backup;
        backup = nullptr;
        detach(out, fileFlags, false);
    }
    void releaseStream() {
        auto *out = stream;
        stream = nullptr;
        detach(out, streamFlags, true);
    }
    bool mark(const QString &reason, bool backupFault) {
        completion.backupFault = completion.backupFault || backupFault;
        journal.protectedRecording = true;
        if (journal.reason.isEmpty()) journal.reason = reason;
        const bool ok = journal.write();
        if (!ok) {
            completion.backupFault = true;
            blog(LOG_WARNING, "[TribuCast backup] Cannot update recovery manifest; treat as uncertain.");
        }
        return ok;
    }
    void stopBackup(const QString &reason, bool fault) {
        if (!journal.exists()) return;
        if (fault) mark(reason, true);
        if (backup && !stopping) {
            stopping = true;
            stopClock.start();
            journal.state = QStringLiteral("finalizing");
            journal.write(); // previous manifest remains protected if this fails
            obs_output_stop(backup); // NEVER stop stream or native recording
        }
    }
    void finalize() {
        if (!journal.exists() || backup) return;
        if (!streamEnded && !completion.backupFault) return;
        completion.nonemptyFile = safeRegularFile(journal.file()) && QFileInfo(journal.file()).size() > 0;
        completion.manualProtect = journal.manual;
        journal.state = completion.complete() ? QStringLiteral("complete") : QStringLiteral("interrupted_or_uncertain");
        journal.ended = nowUtc(); // time observed finalization, not cloud VOD confirmation
        journal.protectedRecording = completion.protectedRecording();
        if (!journal.write()) {
            journal.protectedRecording = true;
            journal.reason = QStringLiteral("Manifest finalization failed; treat as uncertain.");
            notify(QStringLiteral("Backup recording manifest could not be finalized. Preserve the file and notify SCI."), true);
        } else if (journal.protectedRecording) {
            notify(QStringLiteral("Backup recording protected. Notify your TribuCast monitor if recovery is needed."), true);
        } else {
            notify(QStringLiteral("TribuCast backup recording finalized. Retained locally; automatic deletion disabled."));
        }
        last = journal;
        journal = Journal{};
        releaseStream();
        rootLock.reset();
        timer.stop();
        stopping = forced = false;
    }
    void startFailure(const QString &reason) {
        if (journal.exists()) {
            mark(reason, true);
            if (backup && obs_output_active(backup)) {
                stopBackup(reason, true);
                timer.start();
                notify(reason, true);
                return;
            }
            releaseBackup();
            finalize();
        } else {
            releaseStream();
            rootLock.reset();
        }
        notify(reason, true);
    }
    void diskCheck() {
        const auto a = readAdmin();
        const auto root = approvedRoot(a);
        measured = samePath(root, journal.root) ? freeBytes(journal.dir, a.simulated) : rules::Bytes{};
        const auto decision = rules::during(a.policy, measured, false);
        if (decision == rules::Continue::StopBackupOnly) {
            notify(QStringLiteral("Backup Recording Stopped: storage is critically low, unavailable, or recording approval changed. Livestream continues; notify your monitor."), true);
            stopBackup(QStringLiteral("Storage or policy safety stop"), true);
        } else if (decision == rules::Continue::Warn && !warning) {
            warning = true;
            notify(QStringLiteral("Available Storage Running Low: livestream and backup can continue. Contact IT support."), true);
        } else if (decision == rules::Continue::Record && warning) {
            warning = false;
            notify(QStringLiteral("TribuCast backup recording active; storage recovered."));
        }
    }
public:
    Controller() {
        timer.setInterval(1000);
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] { tick(); });
    }
    bool busy() const { return journal.exists(); }
    const QString &message() const { return status; }
    bool isShutDown() const { return shutdownDone; }
    bool canProtect() const { return journal.exists() || last.exists(); }
    QString path() const { return journal.exists() ? journal.file() : last.exists() ? last.file() : QString{}; }
    rules::Bytes disk() const { return measured; }

    void begin() {
        if (shutdownDone || eventOpen) return;
        eventOpen = true; // prevent repeated STARTED events during reconnect
        if (busy()) {
            notify(QStringLiteral("Backup Recording Unavailable: previous backup is still finalizing. Livestream continues."), true);
            return;
        }
        auto *current = obs_frontend_get_streaming_output();
        if (!current) return;
        if (!selectedTribuCast(obs_output_get_service(current))) {
            obs_output_release(current);
            return;
        }
        const auto a = readAdmin();
        if (!optedIn() || !a.policy.allowed) {
            obs_output_release(current);
            notify(QStringLiteral("TribuCast automatic backup is not enabled."));
            return;
        }
        if (!isSimple() || obs_frontend_recording_active() || nativeAutoRecording()) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: pilot requires Simple Output and no native recording or Always Record When Streaming. Livestream continues."), true);
            return;
        }
        auto *video = obs_output_get_video_encoder(current);
        auto *audio = obs_output_get_audio_encoder(current, 0);
        if (!video || !audio || QString::fromUtf8(obs_encoder_get_codec(video)) != QStringLiteral("h264") ||
            QString::fromUtf8(obs_encoder_get_codec(audio)) != QStringLiteral("aac")) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: no compatible active H.264/AAC stream encoder. Livestream continues."), true);
            return;
        }
        const QString root = approvedRoot(a);
        if (root.isEmpty()) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: administrator-approved local directory is missing or unsafe."), true);
            return;
        }
        const auto folder = QDir(root).filePath(QStringLiteral("TribuCast Backups"));
        if ((!QFileInfo::exists(folder) && !QDir(root).mkdir(QStringLiteral("TribuCast Backups"))) || !safeDirectory(folder)) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: cannot open the dedicated backup directory."), true);
            return;
        }
        measured = freeBytes(folder, a.simulated);
        const auto decision = rules::before(a.policy, true, measured);
        if (decision == rules::Begin::LowOrUnknown || decision == rules::Begin::Disabled) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: insufficient or unknown storage. Livestream can continue; notify your monitor."), true);
            return;
        }
        const QString lockPath = QDir(folder).filePath(QStringLiteral(".tribucast-recording.lock"));
        if (QFileInfo::exists(lockPath) && !safeRegularFile(lockPath)) {
            obs_output_release(current);
            notify(QStringLiteral("Backup Recording Unavailable: unsafe backup directory lock."), true);
            return;
        }
        rootLock = std::make_unique<QLockFile>(lockPath);
        rootLock->setStaleLockTime(0);
        if (!rootLock->tryLock(0)) {
            obs_output_release(current);
            rootLock.reset();
            notify(QStringLiteral("Backup Recording Unavailable: another backup controller may be using the directory."), true);
            return;
        }
        // Random new directory; the muxer never receives an existing video path.
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto name = QStringLiteral("backup-") + id;
        const auto dir = QDir(folder).filePath(name);
        if (!QDir(folder).mkdir(name) || !safeDirectory(dir)) {
            obs_output_release(current);
            rootLock.reset();
            notify(QStringLiteral("Backup Recording Unavailable: could not reserve a unique backup directory."), true);
            return;
        }
        journal = Journal{};
        journal.id = id; journal.dir = dir; journal.root = root;
        journal.started = nowUtc(); journal.state = QStringLiteral("starting");
        completion = rules::Completion{};
        streamEnded = stopping = forced = false;
        warning = decision == rules::Begin::Warn;
        stream = current;
        attach(stream, streamFlags, true);
        if (!journal.write() || QFileInfo::exists(journal.file())) {
            startFailure(QStringLiteral("Backup Recording Unavailable: could not reserve the recording manifest or file."));
            return;
        }
        auto *settings = obs_data_create();
        if (!settings) {
            startFailure(QStringLiteral("Backup Recording Unavailable: could not create muxer settings."));
            return;
        }
        const auto file = journal.file().toUtf8();
        obs_data_set_string(settings, "path", file.constData());
        obs_data_set_bool(settings, "split_file", false);
        obs_data_set_bool(settings, "allow_overwrite", false);
        obs_data_set_string(settings, "muxer_settings", "");
        backup = obs_output_create("ffmpeg_muxer", "TribuCast automatic backup", settings, nullptr);
        obs_data_release(settings);
        if (!backup) {
            startFailure(QStringLiteral("Backup Recording Unavailable: MKV muxer could not be created."));
            return;
        }
        attach(backup, fileFlags, false);
        obs_output_set_video_encoder(backup, video);
        obs_output_set_audio_encoder(backup, audio, 0);
        if (!obs_output_start(backup)) {
            startFailure(QStringLiteral("Backup Recording Unavailable: MKV output failed to start. Livestream continues."));
            return;
        }
        journal.state = QStringLiteral("recording");
        startClock.start(); spaceClock.start();
        timer.start();
        if (!journal.write()) {
            stopBackup(QStringLiteral("Manifest update failed"), true);
            notify(QStringLiteral("Backup recording stopped: unable to update recovery manifest."), true);
        } else {
            notify(warning ? QStringLiteral("Available Storage Running Low: backup recording started. Contact IT support.")
                           : QStringLiteral("TribuCast Backup Recording Enabled: recording locally in MKV."), warning);
        }
    }

    void streamStopping() {
        if (journal.exists() && !streamEnded)
            stopBackup(QStringLiteral("Stream stopping"), false);
    }
    void streamStopped() {
        eventOpen = false;
        if (!journal.exists() || streamEnded) return;
        streamEnded = true;
        const int code = streamFlags.stopCode.load();
        completion.streamStopConfirmed = code != Unknown;
        completion.streamStopSuccess = code == OBS_OUTPUT_SUCCESS;
        completion.interruption = completion.interruption || streamFlags.interrupted.load();
        if (!completion.streamStopSuccess || completion.interruption)
            mark(QStringLiteral("Stream disconnected, interrupted, or final stream result uncertain"), false);
        stopBackup(QStringLiteral("Stream ended"), false);
        tick();
    }
    void manualRecordingStarting() {
        if (journal.exists() && backup) {
            notify(QStringLiteral("Automatic backup stopped to avoid conflict with native recording. Livestream continues."), true);
            stopBackup(QStringLiteral("Manual/native recording conflict"), true);
        }
    }

    void tick() {
        if (!journal.exists() || shutdownDone) return;
        if (streamFlags.interrupted.load() && !completion.interruption) {
            completion.interruption = true;
            const bool saved = mark(QStringLiteral("Streaming reconnect detected"), false);
            if (saved)
                notify(QStringLiteral("Backup Recording Protected: streaming interruption detected. Local recording continues."), true);
            else {
                notify(QStringLiteral("Backup manifest could not be updated. Stopping automatic backup only."), true);
                stopBackup(QStringLiteral("Manifest update failed"), true);
            }
        }
        if (backup) {
            const int code = fileFlags.stopCode.load();
            if (code != Unknown && !obs_output_active(backup)) {
                completion.recordingStopConfirmed = true;
                completion.recordingStopSuccess = code == OBS_OUTPUT_SUCCESS;
                if (!completion.recordingStopSuccess || !stopping)
                    mark(QStringLiteral("Recording ended unexpectedly or write/encoder failed"), true);
                releaseBackup();
            } else if (stopping && stopClock.elapsed() > 15000 && !forced) {
                forced = true;
                mark(QStringLiteral("Backup finalization timed out"), true);
                obs_output_force_stop(backup); // only independent recorder
            } else if (!obs_output_active(backup) &&
                       ((stopping && stopClock.elapsed() > 20000) ||
                        (!stopping && startClock.isValid() && startClock.elapsed() > 5000))) {
                mark(QStringLiteral("Recording stop result unavailable"), true);
                releaseBackup();
            } else if (!stopping && spaceClock.elapsed() >= 30000) {
                spaceClock.restart();
                diskCheck();
            }
        }
        finalize();
    }

    void protect() {
        if (shutdownDone) return;
        if (journal.exists()) {
            journal.manual = true; completion.manualProtect = true;
            const bool saved = mark(QStringLiteral("Protected by operator"), false);
            notify(saved ? QStringLiteral("Current backup marked protected.")
                         : QStringLiteral("Could not save protection marker; preserve manually."), !saved);
        } else if (last.exists() && safeRegularFile(last.manifest())) {
            QFile f(last.manifest());
            if (!f.open(QIODevice::ReadOnly) || f.size() > 16384) return;
            const auto existing = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            if (existing.value(QStringLiteral("recordingId")).toString() != last.id) {
                notify(QStringLiteral("Cannot establish the last backup's manifest identity; preserve manually."), true);
                return;
            }
            last.manual = true; last.protectedRecording = true;
            if (last.reason.isEmpty()) last.reason = QStringLiteral("Protected by operator");
            notify(last.write() ? QStringLiteral("Last backup marked protected.")
                                : QStringLiteral("Could not mark last backup; preserve manually."), true);
        } else {
            notify(QStringLiteral("No current or last automatic backup is available in this OBS session."));
        }
    }
    bool toggle() {
        if (shutdownDone || eventOpen || busy() || obs_frontend_streaming_active()) return false;
        auto *cfg = obs_frontend_get_profile_config();
        if (!cfg) return false;
        const bool old = optedIn();
        if (!old && approvedRoot(readAdmin()).isEmpty()) return false;
        config_set_bool(cfg, ProfileSection, "Enabled", !old);
        if (config_save_safe(cfg, "tmp", nullptr) != CONFIG_SUCCESS) {
            config_set_bool(cfg, ProfileSection, "Enabled", old);
            notify(QStringLiteral("Could not save the backup opt-in."), true);
            return false;
        }
        notify(!old ? QStringLiteral("Automatic backup enabled for future TribuCast broadcasts.")
                    : QStringLiteral("Automatic backup disabled for future TribuCast broadcasts."));
        return true;
    }
    void shutdown() {
        if (shutdownDone) return;
        shutdownDone = true;
        timer.stop();
        if (journal.exists()) {
            journal.protectedRecording = true;
            journal.state = QStringLiteral("interrupted_or_uncertain");
            journal.reason = QStringLiteral("OBS exited before confirmed finalization");
            journal.write();
        }
        if (backup) {
            // Normal StopStreaming should finalize first; during shutdown,
            // never leave an independent output holding encoders at libobs teardown.
            if (obs_output_active(backup)) obs_output_force_stop(backup);
            releaseBackup();
        }
        releaseStream();
        rootLock.reset();
    }
};

// Process lifetime: remains available even when Settings is closed. Stop
// timer and release all OBS references explicitly before libobs shutdown.
inline Controller &controller() {
    static Controller *c = new Controller;
    return *c;
}
inline void onFrontendEvent(enum obs_frontend_event event) {
    try {
    switch (event) {
    case OBS_FRONTEND_EVENT_FINISHED_LOADING: {
        // Tools action remains available while the Stream Settings page is disabled.
        auto *action = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction("TribuCast: Protect current / last backup"));
        if (action) QObject::connect(action, &QAction::triggered, action, [] { controller().protect(); });
        break;
    }
    case OBS_FRONTEND_EVENT_STREAMING_STARTED: controller().begin(); break;
    case OBS_FRONTEND_EVENT_STREAMING_STOPPING: controller().streamStopping(); break;
    case OBS_FRONTEND_EVENT_STREAMING_STOPPED: controller().streamStopped(); break;
    case OBS_FRONTEND_EVENT_RECORDING_STARTING: controller().manualRecordingStarting(); break;
    case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
    case OBS_FRONTEND_EVENT_EXIT: controller().shutdown(); break;
    default: break;
    }
    } catch (...) {
        // The backup feature must not abort the native OBS event dispatch.
        blog(LOG_WARNING, "[TribuCast backup] Backup lifecycle handler failed; livestream controls remain unchanged.");
    }
}

inline QGroupBox *makePanel(QWidget *parent, QComboBox *service) {
    auto *group = new QGroupBox(QStringLiteral("TribuCast automatic backup"), parent);
    group->setObjectName(QStringLiteral("tribucastBackupRecording"));
    auto *layout = new QVBoxLayout(group);
    auto *status = new QLabel(group);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    auto *storage = new QLabel(group);
    storage->setWordWrap(true);
    auto *location = new QLabel(group);
    location->setWordWrap(true);
    location->setTextFormat(Qt::PlainText);
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *toggle = new QPushButton(group);
    auto *protect = new QPushButton(QStringLiteral("Protect current / last backup"), group);
    auto *notice = new QLabel(QStringLiteral("MKV · local backup uses the stream encoder · automatic deletion disabled in this pilot."), group);
    notice->setWordWrap(true);
    layout->addWidget(status); layout->addWidget(storage); layout->addWidget(location);
    layout->addWidget(toggle); layout->addWidget(protect); layout->addWidget(notice);
    auto refresh = [=] {
        auto &c = controller();
        if (c.isShutDown()) return;
        const bool selected = service->currentText() == QStringLiteral("TribuCast");
        group->setVisible(selected);
        if (!selected) return;
        const auto a = readAdmin();
        const auto root = approvedRoot(a);
        const bool on = optedIn();
        status->setText((root.isEmpty() ? QStringLiteral("Administrator approval/location required. ")
                                        : on ? QStringLiteral("Enabled. ") : QStringLiteral("Disabled. ")) + c.message());
        auto available = c.busy() ? c.disk() : root.isEmpty() ? rules::Bytes{} : freeBytes(root, a.simulated);
        storage->setText(available ? QStringLiteral("Available storage: %1 GB%2")
            .arg(double(*available) / double(rules::GB), 0, 'f', 1)
            .arg(a.simulated ? QStringLiteral(" (test ceiling active)") : QString{})
            : QStringLiteral("Available storage: unknown"));
        location->setText(c.path().isEmpty() ? (root.isEmpty() ? QStringLiteral("Location: not approved")
            : QStringLiteral("Location: ") + QDir(root).filePath(QStringLiteral("TribuCast Backups")))
            : QStringLiteral("Current / last file: ") + c.path());
        toggle->setText(on ? QStringLiteral("Disable automatic backup") : QStringLiteral("Enable automatic backup"));
        toggle->setEnabled(!c.busy() && !obs_frontend_streaming_active() && (on || !root.isEmpty()));
        protect->setEnabled(c.canProtect());
    };
    QObject::connect(toggle, &QPushButton::clicked, group, [=] { controller().toggle(); refresh(); });
    QObject::connect(protect, &QPushButton::clicked, group, [=] { controller().protect(); refresh(); });
    QObject::connect(service, &QComboBox::currentTextChanged, group, [=](const QString &) { refresh(); });
    auto *update = new QTimer(group);
    update->setInterval(3000);
    QObject::connect(update, &QTimer::timeout, group, refresh);
    update->start();
    refresh();
    return group;
}
} // namespace tribucast_backup_recording
