// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "TribuCastDisclosure.hpp"
#include <QComboBox>
#include <QFrame>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QSizePolicy>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

namespace tribucast_quickguide {

inline constexpr const char *ObjectName = "tribucastQuickGuide";

inline QLabel *text(QWidget *parent, const QString &content, bool bold = false)
{
    auto *label = new QLabel(content, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    if (bold) {
        auto font = label->font();
        font.setBold(true);
        label->setFont(font);
    }
    return label;
}

inline void addScenario(QVBoxLayout *layout, QWidget *parent,
                        const QString &title, const QString &instruction)
{
    auto *heading = text(parent, title, true);
    auto *body = text(parent, instruction);
    layout->addWidget(heading);
    layout->addWidget(body);
}

inline void setServiceVisibility(QWidget *guide, QComboBox *service)
{
    if (!guide || !service)
        return;
    const bool selected = service->currentText() == QStringLiteral("TribuCast");
    if (!selected) {
        // Do not carry the expanded help into another provider or a new selection.
        if (auto *toggle = guide->findChild<QToolButton *>(
                QStringLiteral("tribucastGuideDetailsToggle")))
            toggle->setChecked(false);
    }
    guide->setVisible(selected);
}

// Called after OBS repopulates its Service combo box with signals blocked.
inline void sync(QWidget *settings, QComboBox *service)
{
    setServiceVisibility(
        settings->findChild<QFrame *>(QString::fromLatin1(ObjectName)), service);
}

inline QFrame *makeGuide(QWidget *parent, QComboBox *service)
{
    auto *guide = new QFrame(parent);
    guide->setObjectName(QString::fromLatin1(ObjectName));
    guide->setFrameShape(QFrame::NoFrame);
    // Escape the ampersand to display it literally in a Qt button.
    auto section = tribucast_disclosure::make(guide,
        QStringLiteral("TribuCast Quick Guide && System Requirements"),
        QStringLiteral("tribucastGuideDetailsToggle"));
    auto *details = section.body;
    auto *detailsLayout = section.layout;
    details->setObjectName(QStringLiteral("tribucastQuickGuideDetails"));

    addScenario(detailsLayout, details, QStringLiteral("Before each broadcast"),
        QStringLiteral("Select Server A/B and verify the Stream Security Code. Set High priority, "
                       "check that automatic backup is enabled, and click Apply. Open the scheduler, "
                       "set start/stop times, Activate schedule, then close Settings."));
    addScenario(detailsLayout, details, QStringLiteral("System requirements"),
        QStringLiteral("16 GB system memory\n"
                       "Wired internet connection with more than 10 Mbps upload speed\n"
                       "Running additional applications simultaneously is not advised without additional memory."));
    addScenario(detailsLayout, details, QStringLiteral("Before the service"),
        QStringLiteral("Use the security code for this service, not a previous event. "
                       "If you need the code, select Get My Stream Security Code. "
                       "Check the camera and sound, use wired internet, check backup status, "
                       "and keep OBS open and the computer awake. Confirm the schedule is activated."));
    addScenario(detailsLayout, details, QStringLiteral("Start or stop manually"),
        QStringLiteral("If an automatic schedule is active, cancel it first. Close Settings, then use "
                       "Start Streaming or Stop Streaming in the main OBS window. Verify the live status. "
                       "Cancel schedule alone does not stop a live broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("Service is running longer"),
        QStringLiteral("In Stream Settings, open the broadcast scheduler, choose additional minutes and click Extend broadcast "
                       "before the scheduled stop time. Confirm the updated stop time; do not stop and restart streaming."));
    addScenario(detailsLayout, details, QStringLiteral("Internet interruption"),
        QStringLiteral("Keep OBS open and allow automatic reconnect. Check the stream status and notify "
                       "your TribuCast monitor if it does not recover. An active local backup may continue; "
                       "verify its status. Do not start a second broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("Low storage or backup warning"),
        QStringLiteral("The livestream may continue even if the automatic backup cannot start or is stopped. "
                       "Open automatic backup to check the approved location and available storage. Notify your TribuCast monitor or IT. Do not manually delete or move an active backup."));
    addScenario(detailsLayout, details, QStringLiteral("After the service"),
        QStringLiteral("Confirm the livestream has stopped and any local backup has finalized. "
                       "If recovery may be needed, select Protect current / last backup in the automatic backup section "
                       "and notify your monitor."));
    addScenario(detailsLayout, details, QStringLiteral("Local backup retention"),
        QStringLiteral("With IT-authorized cleanup enabled, routine verified backups are kept for 30 days by default. "
                       "Protected, interrupted or uncertain backups are kept. Use Protect saved backup to preserve an earlier recording before activating a new schedule. "
                       "Only release protection when your monitor or IT confirms recovery is no longer needed. "
                       "If automatic cleanup is disabled, backups remain until IT manages them."));

    // The dialog owns these widgets and the signal connection. No timer,
    // network call, configuration write, or streaming control is introduced.
    const QPointer<QComboBox> selector(service);
    QObject::connect(service, &QComboBox::currentTextChanged, guide,
                     [guide, selector](const QString &) {
        if (selector)
            setServiceVisibility(guide, selector.data());
    });
    setServiceVisibility(guide, service);
    return guide;
}

} // namespace tribucast_quickguide
