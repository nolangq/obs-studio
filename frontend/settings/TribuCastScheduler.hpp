// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "TribuCastDisclosure.hpp"
#include <obs.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <QApplication>
#include <QCryptographicHash>
#include <QDateTimeEdit>
#include <QFormLayout>
#include <QGroupBox>
#include <QAbstractScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QLabel>
#include <QList>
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
#include <QWheelEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <type_traits>
#include <utility>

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
    QPointer<QWidget> settingsDialog;
    bool streamBusy = false;
    bool exiting = false;

    void setMessage(const QString &text)
    {
        message = text;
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
            return tr("Select a TribuCast server and enter a valid Stream Security Code (Gipfy-).");
        const auto now = QDateTime::currentDateTimeUtc();
        if (!start.isValid() || !stop.isValid() || start.toUTC() <= now ||
            stop.toUTC() <= start.toUTC())
            return tr("Start must be in the future and stop must be after start.");
        const auto expected = digest(server, code);
        if (currentDestination() != expected)
            return tr("Click Apply to save the selected server and Stream Security Code, then select Activate Schedule.");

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

// Preserve the native Stream page lock except for the TribuCast-only
// scheduler, read-only guide and priority controls. Each control still checks
// its own live-state eligibility; never unlock the destination fields.
inline void setStreamPageLiveAccess(QWidget *page, QWidget *panel,
                                    bool streamActive, bool isTribuCast)
{
    if (!page)
        return;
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
    QList<QWidget *> allowed{panel};
    for (const auto *name : {"tribucastQuickGuide", "tribucastPriorityRow"}) {
        if (auto *w = page->findChild<QWidget *>(QString::fromLatin1(name)))
            allowed.append(w);
    }
    page->setEnabled(true);
    // Keep each permitted panel and the ancestors needed to reach it enabled.
    // All other widget branches remain locked, including native destination
    // controls. Never enable a widget already disabled by OBS itself.
    for (auto *permitted : allowed) {
        for (auto *branch = permitted; branch != page; branch = branch->parentWidget()) {
            auto *parent = branch->parentWidget();
            if (!parent) {
                page->setEnabled(false);
                return;
            }
            auto *scrollArea = qobject_cast<QAbstractScrollArea *>(parent);
            for (auto *sibling : parent->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly)) {
                if (sibling == branch || sibling->isWindow()) continue;
                bool keep = false;
                for (auto *w : allowed) {
                    if (sibling == w || sibling->isAncestorOf(w)) {
                        keep = true;
                        break;
                    }
                }
                if (keep) continue;
                if (scrollArea &&
                    (sibling == scrollArea->horizontalScrollBar() ||
                     sibling == scrollArea->verticalScrollBar() ||
                     sibling->isAncestorOf(scrollArea->horizontalScrollBar()) ||
                     sibling->isAncestorOf(scrollArea->verticalScrollBar()))) continue;
                if (!sibling->testAttribute(Qt::WA_ForceDisabled)) {
                    sibling->setProperty("tribucastLiveLocked", true);
                    sibling->setEnabled(false);
                }
            }
        }
    }
    if (!panel->isEnabled())
        page->setEnabled(false);
}

// Only the specific, deliberately selected field accepts wheel increments.
// StrongFocus excludes WheelFocus; hovering never acquires editing focus.
// An ignored wheel event continues to the normal parent scroll area.
template<class Spin>
class SelectedWheelEdit final : public Spin {
    bool armed = false;
public:
    template<class... Args>
    explicit SelectedWheelEdit(Args&&... args) : Spin(std::forward<Args>(args)...) {
        this->setFocusPolicy(Qt::StrongFocus);
        this->lineEdit()->setFocusPolicy(Qt::StrongFocus);
        this->lineEdit()->installEventFilter(this);
    }
protected:
    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == this->lineEdit()) {
            if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::KeyPress)
                armed = true;
            else if (event->type() == QEvent::FocusOut)
                armed = false;
        }
        return Spin::eventFilter(object, event);
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton)
            armed = true;
        Spin::mousePressEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        armed = true;
        Spin::keyPressEvent(event);
    }
    void focusInEvent(QFocusEvent *event) override {
        // Tab/Backtab is an intentional keyboard selection, not a hover.
        armed = event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason ||
                event->reason() == Qt::MouseFocusReason;
        Spin::focusInEvent(event);
    }
    void focusOutEvent(QFocusEvent *event) override {
        armed = false;
        Spin::focusOutEvent(event);
    }
    void wheelEvent(QWheelEvent *event) override {
        const auto *editor = this->lineEdit();
        bool selected = armed && (this->hasFocus() || editor->hasFocus()) &&
            editor->hasSelectedText() && this->rect().contains(event->position().toPoint());
        if constexpr (std::is_same_v<Spin, QDateTimeEdit>) {
            const auto part = this->currentSection();
            selected = selected && part != QDateTimeEdit::NoSection &&
                editor->selectedText() == this->sectionText(part);
        }
        if (!selected) {
            event->ignore();
            return;
        }
        Spin::wheelEvent(event);
    }
};

// Place a separate priority row immediately below the stream-key destination
// container, without putting it inside the collapsible scheduler or native
// destination lock. Handle a nested layout as well as a group-box widget.
inline bool layoutItemContains(QLayoutItem *item, QWidget *target) {
    if (!item || !target) return false;
    if (auto *w = item->widget())
        return w == target || w->isAncestorOf(target);
    if (auto *layout = item->layout()) {
        for (int i = 0; i < layout->count(); ++i)
            if (layoutItemContains(layout->itemAt(i), target)) return true;
    }
    return false;
}
// Keep the compact panels above the expandable page spacer instead of
// leaving a large gap between the destination and the collapsed controls.
inline void addCompactPanel(QVBoxLayout *layout, QWidget *panel) {
    int at = layout->count();
    for (int i = 0; i < at; ++i) {
        auto *item = layout->itemAt(i);
        if (item && item->spacerItem() && item->expandingDirections().testFlag(Qt::Vertical)) {
            at = i;
            break;
        }
    }
    layout->insertWidget(at, panel);
}
inline void placePriorityBelowKey(QVBoxLayout *layout, QWidget *row,
                                  QWidget *key, QWidget *scheduler) {
    for (int i = 0; i < layout->count(); ++i) {
        if (layoutItemContains(layout->itemAt(i), key)) {
            layout->insertWidget(i + 1, row);
            return;
        }
    }
    // The established sign-in help is already placed below Destination.
    int index = layout->indexOf(scheduler);
    if (index < 0) index = layout->count();
    for (int i = 0; i < index; ++i) {
        auto *item = layout->itemAt(i);
        if (auto *w = item ? item->widget() : nullptr; w &&
            w->objectName() == QStringLiteral("tribucastSignInHelp")) {
            index = i;
            break;
        }
        if (item && item->spacerItem() && item->expandingDirections().testFlag(Qt::Vertical)) {
            index = i;
            break;
        }
    }
    layout->insertWidget(index, row);
}
inline void syncPriorityVisibility(QWidget *settings, QComboBox *service) {
    if (auto *row = settings->findChild<QWidget *>(QStringLiteral("tribucastPriorityRow")))
        row->setVisible(service->currentText() == QStringLiteral("TribuCast"));
}

inline QGroupBox *makePanel(QWidget *parent, QComboBox *server, QLineEdit *key)
{
    auto &scheduler = Scheduler::instance();
    scheduler.setSettingsDialog(parent);
    auto *group = new QGroupBox(parent);
    group->setObjectName("tribucastScheduler");
    group->setFlat(true);
    auto section = tribucast_disclosure::make(group, tr("TribuCast Broadcast Scheduler"),
                                               QStringLiteral("tribucastSchedulerDisclosure"));
    auto *layout = section.layout;
    auto *body = section.body;
    auto *header = section.button;
    auto *form = new QFormLayout;
    auto *start = new SelectedWheelEdit<QDateTimeEdit>(QDateTime::currentDateTime().addSecs(300), body);
    auto *stop = new SelectedWheelEdit<QDateTimeEdit>(QDateTime::currentDateTime().addSecs(3900), body);
    for (auto *edit : {start, stop}) {
        edit->setLocale(QLocale(QLocale::English, QLocale::UnitedStates));
        edit->setDisplayFormat("MMM d, yyyy  hh:mm AP");
        edit->setCalendarPopup(true);
        edit->setToolTip(tr("Select a date or time part before using the mouse wheel."));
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
    form->addRow(tr("Start (Local Time)"), start);
    form->addRow(tr("Stop (Local Time)"), stop);
    layout->addLayout(form);
    auto *hint = new QLabel(tr("Verify the Stream Security Code for this service, click Apply, then Activate Schedule. "
                               "Keep OBS open and the computer awake. While live, add time here. "
                               "Use OBS's normal controls for manual broadcasts."),
                            body);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto *status = new QLabel(scheduler.status(), body);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    layout->addWidget(status);
    auto *buttons = new QHBoxLayout;
    auto *arm = new QPushButton(tr("Activate Schedule"), body);
    auto *cancel = new QPushButton(tr("Cancel Schedule"), body);
    buttons->addWidget(arm);
    buttons->addWidget(cancel);
    layout->addLayout(buttons);

    // No changes to the output configuration are needed to extend a broadcast.
    // The input always represents minutes ADDED to the current stop deadline.
    auto *extensionRow = new QWidget(body);
    auto *extensionLayout = new QHBoxLayout(extensionRow);
    extensionLayout->setContentsMargins(0, 0, 0, 0);
    auto *extensionLabel = new QLabel(tr("Add Time"), extensionRow);
    auto *extensionMinutes = new SelectedWheelEdit<QSpinBox>(extensionRow);
    extensionMinutes->setRange(1, 1440);
    extensionMinutes->setValue(15);
    extensionMinutes->setSuffix(tr(" min"));
    extensionLabel->setBuddy(extensionMinutes);
    auto *extend = new QPushButton(tr("Extend Broadcast"), extensionRow);
    extensionLayout->addWidget(extensionLabel);
    extensionLayout->addWidget(extensionMinutes);
    extensionLayout->addWidget(extend, 1);
    layout->addWidget(extensionRow);

    // Synchronize the displayed stop time when an extension succeeds.
    // Live controls never re-arm the scheduler.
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
        const auto collapsedStatus = canExtend ? tr("TribuCast Broadcast Scheduler — Live")
            : scheduler.armed() ? tr("TribuCast Broadcast Scheduler — Activated")
            : scheduler.status().startsWith(tr("Missed scheduled start. Start manually if appropriate."))
                ? tr("TribuCast Broadcast Scheduler — Check Schedule")
                : tr("TribuCast Broadcast Scheduler");
        header->setText(collapsedStatus);
        header->setToolTip(scheduler.status());
    };
    QObject::connect(extend, &QPushButton::clicked, group, [=, &scheduler] {
        const auto error = scheduler.extendByMinutes(extensionMinutes->value());
        if (!error.isEmpty())
            QMessageBox::warning(group, tr("TribuCast Schedule"), error);
        refreshControls();
    });
    refreshControls();

    QObject::connect(arm, &QPushButton::clicked, group, [=, &scheduler] {
        auto error = scheduler.arm(start->dateTime(), stop->dateTime(),
                                   server->currentData().toString(), key->text());
        if (!error.isEmpty())
            QMessageBox::warning(group, tr("TribuCast Schedule"), error);
        refreshControls();
    });
    QObject::connect(cancel, &QPushButton::clicked, group, [=, &scheduler] {
        scheduler.cancel();
        refreshControls();
    });
    auto *refresh = new QTimer(group);
    QObject::connect(refresh, &QTimer::timeout, group, refreshControls);
    refresh->start(500);
    group->hide();
    return group;
}

} // namespace tribucast
