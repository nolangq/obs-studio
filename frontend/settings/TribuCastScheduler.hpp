// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <QAction>
#include <QApplication>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QFormLayout>
#include <QGroupBox>
#include <QInputDialog>
#include <QAbstractScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QComboBox>
#include <QTimer>
#include <QTimeZone>
#include <QLayout>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QByteArray>
#include <QPointer>

// Header-only prototype: included once from OBSBasicSettings_Stream.cpp.
// No networking, worker process, or WebSocket server is introduced.
namespace tribucast {

inline QString tr(const char *s)
{
    return QCoreApplication::translate("TribuCastScheduler", s);
}

inline bool validCode(const QString &key)
{
    return key.startsWith(QStringLiteral("Gipfy-")) && key.size() > 6 &&
           key == key.trimmed() && !key.contains(QChar::Space);
}

inline bool validServer(const QString &url)
{
    return url == QStringLiteral("rtmp://bintu-stream.nanocosmos.de:1935/rec") ||
           url == QStringLiteral("rtmp://bintu-stream.nanocosmos.de:80/rec");
}

// Never log, copy to a separate configuration file, or put credentials in Git.
// Digest is kept only in RAM and prevents a changed destination from being started.
inline QByteArray digest(const QString &server, const QString &key)
{
    QByteArray bytes = server.toUtf8();
    bytes.append('\0');
    bytes.append(key.toUtf8());
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

inline QByteArray currentDestination()
{
    // Borrowed service pointer; the settings object is an owned reference.
    obs_service_t *service = obs_frontend_get_streaming_service();
    if (!service)
        return {};
    obs_data_t *data = obs_service_get_settings(service);
    if (!data)
        return {};
    const QString name = QString::fromUtf8(obs_data_get_string(data, "service"));
    const QString server = QString::fromUtf8(obs_data_get_string(data, "server"));
    const QString key = QString::fromUtf8(obs_data_get_string(data, "key"));
    obs_data_release(data);
    if (name != QStringLiteral("TribuCast") || !validServer(server) || !validCode(key))
        return {};
    return digest(server, key);
}

class Scheduler final : public QObject {
    enum class State { Idle, Armed, Starting, Running, Stopping };
    State state = State::Idle;
    QTimer poll;
    QDateTime startAt, stopAt, requestAt;
    QByteArray destination;
    QString message = tr("Not activated");
    QPointer<QAction> cancelAction;
    QPointer<QAction> extendAction;
    QPointer<QAction> quickExtendAction;
    QPointer<QWidget> settingsDialog;
    bool streamBusy = false;
    bool exiting = false;

    void setMessage(const QString &text)
    {
        message = text;
        if (cancelAction)
            cancelAction->setEnabled(state != State::Idle);
        const bool canExtend = !exiting && state == State::Running;
        if (extendAction)
            extendAction->setEnabled(canExtend);
        if (quickExtendAction)
            quickExtendAction->setEnabled(canExtend);
    }

    QString runningMessage() const
    {
        return tr("Scheduled broadcast streaming. Stop: %1 (local time).")
            .arg(stopAt.toLocalTime().toString("MMM d yyyy, h:mm AP"));
    }

    void finish(const QString &text)
    {
        state = State::Idle;
        destination.clear();
        setMessage(text);
    }

    void tick()
    {
        if (exiting || state == State::Idle)
            return;
        const auto now = QDateTime::currentDateTimeUtc();
        if (state != State::Stopping && currentDestination() != destination) {
            finish(tr("Canceled: saved streaming destination changed. Check OBS manually."));
            return;
        }
        switch (state) {
        case State::Armed:
            if (streamBusy || obs_frontend_streaming_active()) {
                finish(tr("Canceled: streaming was started manually."));
                return;
            }
            if (now < startAt)
                return;
            // Never catch up a missed service after sleeping or being shut down.
            if (now >= stopAt || startAt.secsTo(now) > 30) {
                finish(tr("Missed scheduled start. Start manually if appropriate."));
                return;
            }
            if ((settingsDialog && settingsDialog->isVisible()) || QApplication::activeModalWidget()) {
                // Give the operator up to the same 30s grace to close Settings.
                return;
            }
            state = State::Starting;
            requestAt = now;
            setMessage(tr("Starting: waiting for OBS confirmation."));
            obs_frontend_streaming_start();
            return;
        case State::Starting:
            if (now >= stopAt || requestAt.secsTo(now) > 60) {
                finish(tr("Start not confirmed. Check OBS manually."));
            }
            return;
        case State::Running:
            if (!obs_frontend_streaming_active()) {
                finish(tr("Stream ended; schedule cleared."));
                return;
            }
            if (now >= stopAt) {
                state = State::Stopping;
                requestAt = now;
                setMessage(tr("Stopping: waiting for OBS confirmation."));
                obs_frontend_streaming_stop();
            }
            return;
        case State::Stopping:
            if (requestAt.secsTo(now) > 60)
                finish(tr("Stop not confirmed. Check OBS manually."));
            return;
        case State::Idle:
            return;
        }
    }

    static void onEvent(enum obs_frontend_event event, void *context)
    {
        auto *self = static_cast<Scheduler *>(context);
        switch (event) {
        case OBS_FRONTEND_EVENT_STREAMING_STARTING:
            self->streamBusy = true;
            if (self->state == State::Armed)
                self->finish(tr("Canceled: streaming was started manually."));
            break;
        case OBS_FRONTEND_EVENT_STREAMING_STARTED:
            self->streamBusy = true;
            if (self->state == State::Starting) {
                self->state = State::Running;
                self->setMessage(self->runningMessage());
            } else if (self->state == State::Armed) {
                self->finish(tr("Canceled: streaming was started manually."));
            }
            break;
        case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
            if (self->state == State::Running || self->state == State::Starting)
                self->finish(tr("Manual stop: schedule cleared."));
            break;
        case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
            self->streamBusy = false;
            if (self->state == State::Stopping)
                self->finish(tr("Scheduled broadcast stopped."));
            else if (self->state != State::Idle)
                self->finish(tr("Stream stopped; schedule cleared."));
            break;
        case OBS_FRONTEND_EVENT_PROFILE_CHANGING:
        case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
        case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
        case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
            if (self->state != State::Idle)
                self->finish(tr("Canceled: profile or scene collection changed."));
            break;
        case OBS_FRONTEND_EVENT_EXIT:
            self->exiting = true;
            self->poll.stop();
            self->finish(tr("OBS exiting."));
            break;
        default:
            break;
        }
    }

    explicit Scheduler(QObject *parent) : QObject(parent)
    {
        streamBusy = obs_frontend_streaming_active();
        poll.setInterval(500);
        connect(&poll, &QTimer::timeout, this, [this] { tick(); });
        obs_frontend_add_event_callback(onEvent, this);
        cancelAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
            "TribuCast: Cancel automatic schedule"));
        if (cancelAction) {
            cancelAction->setEnabled(false);
            connect(cancelAction.data(), &QAction::triggered, this, [this] {
                cancel();
            });
        }
        auto *statusAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
            "TribuCast: Schedule status"));
        if (statusAction) {
            connect(statusAction, &QAction::triggered, this, [this] {
                QMessageBox::information(nullptr, tr("TribuCast schedule"), status());
            });
        }
        // OBS disables the Stream settings page while live. Keep extension
        // controls in Tools, available without modifying the streaming output.
        quickExtendAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
            "TribuCast: Extend broadcast by 15 minutes"));
        if (quickExtendAction) {
            quickExtendAction->setEnabled(false);
            connect(quickExtendAction.data(), &QAction::triggered, this, [this] {
                extendAndReport(15);
            });
        }
        extendAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction(
            "TribuCast: Extend broadcast..."));
        if (extendAction) {
            extendAction->setEnabled(false);
            connect(extendAction.data(), &QAction::triggered, this, [this] {
                bool ok = false;
                const int minutes = QInputDialog::getInt(
                    static_cast<QWidget *>(obs_frontend_get_main_window()),
                    tr("Extend TribuCast broadcast"),
                    tr("Minutes to add to the scheduled stop time:"),
                    15, 1, 1440, 1, &ok);
                if (ok)
                    extendAndReport(minutes);
            });
        }
        poll.start();
    }

public:
    // Owned by the application, not the temporary Settings dialog.
    static Scheduler &instance()
    {
        static auto *scheduler = new Scheduler(QCoreApplication::instance());
        return *scheduler;
    }

    void setSettingsDialog(QWidget *dialog) { settingsDialog = dialog; }

    bool armed() const { return state != State::Idle; }

    bool canArm() const
    {
        return !exiting && state != State::Starting && state != State::Running &&
               state != State::Stopping && !streamBusy &&
               !obs_frontend_streaming_active();
    }

    bool canExtend() const
    {
        return !exiting && state == State::Running &&
               obs_frontend_streaming_active() &&
               QDateTime::currentDateTimeUtc() < stopAt;
    }

    QDateTime scheduledStop() const { return stopAt; }

    QString status() const
    {
        if (exiting)
            return message;
        return message + QStringLiteral("\n") +
               (obs_frontend_streaming_active() ? tr("OBS: streaming") : tr("OBS: not streaming"));
    }

    // The timer, output, encoder and destination remain untouched. Only the
    // deadline changes. This runs on the same GUI thread as tick().
    QString extendByMinutes(int minutes)
    {
        if (exiting || state != State::Running || !obs_frontend_streaming_active())
            return tr("There is no active scheduled TribuCast broadcast to extend.");
        if (minutes < 1 || minutes > 1440)
            return tr("Enter between 1 and 1440 minutes.");
        if (currentDestination() != destination)
            return tr("The saved streaming destination changed. Check OBS manually.");
        if (QDateTime::currentDateTimeUtc() >= stopAt)
            return tr("The scheduled stop deadline has already arrived. Check OBS manually.");

        const auto extended = stopAt.addSecs(static_cast<qint64>(minutes) * 60);
        if (!extended.isValid())
            return tr("The requested stop time is invalid.");

        // Apply to the live schedule FIRST. A disk error must not cut off a
        // broadcast whose operator has successfully extended the deadline.
        stopAt = extended;
        setMessage(runningMessage());
        if (config_t *cfg = obs_frontend_get_profile_config()) {
            config_set_int(cfg, "TribuCastScheduler", "StopUtc", stopAt.toSecsSinceEpoch());
            if (config_save_safe(cfg, "tmp", nullptr) == CONFIG_SUCCESS)
                return {};
        }
        setMessage(runningMessage() +
                   tr(" Extension is active, but the new time could not be saved to the profile."));
        return {};
    }

    void extendAndReport(int minutes)
    {
        const auto error = extendByMinutes(minutes);
        auto *parent = static_cast<QWidget *>(obs_frontend_get_main_window());
        if (!error.isEmpty())
            QMessageBox::warning(parent, tr("TribuCast schedule"), error);
        else
            QMessageBox::information(parent, tr("TribuCast schedule"), status());
    }

    void cancel()
    {
        // Never stop the stream just because its schedule is canceled.
        if (state == State::Starting || state == State::Stopping)
            finish(tr("Schedule canceled. A command already sent may still finish; check OBS manually."));
        else
            finish(tr("Schedule canceled. Use OBS controls to start or stop manually."));
    }

    QString arm(const QDateTime &start, const QDateTime &stop,
                const QString &server, const QString &code)
    {
        if (!canArm())
            return tr("Stop the current broadcast before activating another schedule.");
        if (!validCode(code) || !validServer(server))
            return tr("Select a TribuCast server and enter a valid Gipfy- code.");
        const auto now = QDateTime::currentDateTimeUtc();
        if (!start.isValid() || !stop.isValid() || start.toUTC() <= now ||
            stop.toUTC() <= start.toUTC())
            return tr("Start must be in the future and stop must be after start.");
        const auto expected = digest(server, code);
        if (currentDestination() != expected)
            return tr("Click Apply to save the selected server and Gipfy, then activate the schedule.");

        // Save dates only, as a draft in the current OBS profile. An OBS restart
        // deliberately does not rearm the schedule; an operator must confirm it.
        config_t *cfg = obs_frontend_get_profile_config();
        if (!cfg)
            return tr("No OBS profile is available.");
        config_set_int(cfg, "TribuCastScheduler", "StartUtc", start.toSecsSinceEpoch());
        config_set_int(cfg, "TribuCastScheduler", "StopUtc", stop.toSecsSinceEpoch());
        if (config_save_safe(cfg, "tmp", nullptr) != CONFIG_SUCCESS)
            return tr("Could not save schedule to the OBS profile.");

        destination = expected;
        startAt = start.toUTC();
        stopAt = stop.toUTC();
        state = State::Armed;
        setMessage(tr("Activated for %1 - %2. Close Settings and keep OBS awake.")
                       .arg(start.toLocalTime().toString("MMM d yyyy, h:mm AP"),
                            stop.toLocalTime().toString("MMM d yyyy, h:mm AP")));
        return {};
    }
};

// Temporarily retain just the scheduler's widget ancestry. Disabling a parent
// widget would disable the scheduler too; disabling its sibling branches
// leaves the destination and all other stream settings locked while live.
inline void setStreamPageLiveAccess(QWidget *page, QWidget *panel,
                                    bool streamActive, bool isTribuCast)
{
    if (!page)
        return;
    // Undo only locks that we applied, not pre-existing OBS widget states.
    for (auto *widget : page->findChildren<QWidget *>()) {
        if (widget->property("tribucastLiveLocked").toBool()) {
            widget->setProperty("tribucastLiveLocked", false);
            widget->setEnabled(true);
        }
    }

    if (!streamActive) {
        page->setEnabled(true);
        return;
    }
    if (!isTribuCast || !panel || !page->isAncestorOf(panel)) {
        page->setEnabled(false);
        return;
    }
    page->setEnabled(true);
    for (auto *branch = panel; branch != page; branch = branch->parentWidget()) {
        auto *parent = branch->parentWidget();
        if (!parent) {
            page->setEnabled(false);
            return;
        }
        auto *scrollArea = qobject_cast<QAbstractScrollArea *>(parent);
        for (auto *sibling : parent->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
            if (sibling == branch || sibling->isWindow())
                continue;
            // Keep the scroll area's bars usable to reach the scheduler.
            if (scrollArea &&
                (sibling == scrollArea->horizontalScrollBar() ||
                 sibling == scrollArea->verticalScrollBar() ||
                 sibling->isAncestorOf(scrollArea->horizontalScrollBar()) ||
                 sibling->isAncestorOf(scrollArea->verticalScrollBar())))
                continue;
            if (!sibling->testAttribute(Qt::WA_ForceDisabled)) {
                sibling->setProperty("tribucastLiveLocked", true);
                sibling->setEnabled(false);
            }
        }
    }
    // Fail closed if a different OBS widget hierarchy still blocks the panel.
    if (!panel->isEnabled())
        page->setEnabled(false);
}

inline QGroupBox *makePanel(QWidget *parent, QComboBox *server, QLineEdit *key)
{
    auto &scheduler = Scheduler::instance();
    scheduler.setSettingsDialog(parent);
    auto *group = new QGroupBox(tr("TribuCast broadcast scheduler"), parent);
    group->setObjectName("tribucastScheduler");
    auto *layout = new QVBoxLayout(group);
    auto *form = new QFormLayout;
    auto *start = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(300), group);
    auto *stop = new QDateTimeEdit(QDateTime::currentDateTime().addSecs(3900), group);
    for (auto *edit : {start, stop}) {
        edit->setLocale(QLocale(QLocale::English, QLocale::UnitedStates));
        edit->setDisplayFormat("MMM d, yyyy  hh:mm AP");
        edit->setCalendarPopup(true);
        auto time = edit->dateTime();
        time.setTime(QTime(time.time().hour(), time.time().minute()));
        edit->setDateTime(time);
    }
    if (config_t *cfg = obs_frontend_get_profile_config()) {
        const auto savedStart = config_get_int(cfg, "TribuCastScheduler", "StartUtc");
        const auto savedStop = config_get_int(cfg, "TribuCastScheduler", "StopUtc");
        if (savedStart > 0 && savedStop > savedStart) {
            start->setDateTime(QDateTime::fromSecsSinceEpoch(savedStart, QTimeZone::utc()).toLocalTime());
            stop->setDateTime(QDateTime::fromSecsSinceEpoch(savedStop, QTimeZone::utc()).toLocalTime());
        }
    }
    form->addRow(tr("Start (local time)"), start);
    form->addRow(tr("Stop (local time)"), stop);
    layout->addLayout(form);
    auto *hint = new QLabel(tr("Verify the Gipfy for this service, click Apply, then activate the schedule. "
                               "Keep OBS open and the computer awake. While live, add time here or use Tools > TribuCast. "
                               "Use OBS's normal controls for manual broadcasts."),
                            group);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *status = new QLabel(scheduler.status(), group);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    layout->addWidget(status);
    auto *buttons = new QHBoxLayout;
    auto *arm = new QPushButton(tr("Activate schedule"), group);
    auto *cancel = new QPushButton(tr("Cancel schedule"), group);
    buttons->addWidget(arm);
    buttons->addWidget(cancel);
    layout->addLayout(buttons);

    // No changes to the output configuration are needed to extend a broadcast.
    // The input always represents minutes ADDED to the current stop deadline.
    auto *extensionRow = new QWidget(group);
    auto *extensionLayout = new QHBoxLayout(extensionRow);
    extensionLayout->setContentsMargins(0, 0, 0, 0);
    auto *extensionLabel = new QLabel(tr("Add time"), extensionRow);
    auto *extensionMinutes = new QSpinBox(extensionRow);
    extensionMinutes->setRange(1, 1440);
    extensionMinutes->setValue(15);
    extensionMinutes->setSuffix(tr(" min"));
    extensionLabel->setBuddy(extensionMinutes);
    auto *extend = new QPushButton(tr("Extend broadcast"), extensionRow);
    extensionLayout->addWidget(extensionLabel);
    extensionLayout->addWidget(extensionMinutes);
    extensionLayout->addWidget(extend, 1);
    layout->addWidget(extensionRow);

    // Synchronize the date/time display when an extension succeeds in either
    // this panel or the Tools menu. Live controls never re-arm the scheduler.
    auto refreshControls = [=, &scheduler] {
        const bool canArm = scheduler.canArm();
        const bool canExtend = scheduler.canExtend();
        start->setEnabled(canArm);
        stop->setEnabled(canArm);
        arm->setEnabled(canArm);
        cancel->setEnabled(scheduler.armed());
        extensionRow->setEnabled(canExtend);
        if (canExtend && scheduler.scheduledStop().isValid())
            stop->setDateTime(scheduler.scheduledStop().toLocalTime());
        status->setText(scheduler.status());
    };
    QObject::connect(extend, &QPushButton::clicked, group, [=, &scheduler] {
        const auto error = scheduler.extendByMinutes(extensionMinutes->value());
        if (!error.isEmpty())
            QMessageBox::warning(group, tr("TribuCast schedule"), error);
        refreshControls();
    });
    refreshControls();

    QObject::connect(arm, &QPushButton::clicked, group, [=, &scheduler] {
        auto error = scheduler.arm(start->dateTime(), stop->dateTime(),
                                   server->currentData().toString(), key->text());
        if (!error.isEmpty())
            QMessageBox::warning(group, tr("TribuCast schedule"), error);
        status->setText(scheduler.status());
    });
    QObject::connect(cancel, &QPushButton::clicked, group, [=, &scheduler] {
        scheduler.cancel();
        status->setText(scheduler.status());
    });
    auto *refresh = new QTimer(group);
    QObject::connect(refresh, &QTimer::timeout, group, refreshControls);
    refresh->start(500);
    group->hide();
    return group;
}

} // namespace tribucast
