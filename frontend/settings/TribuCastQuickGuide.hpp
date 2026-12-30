// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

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
    guide->setFrameShape(QFrame::StyledPanel);
    guide->setFrameShadow(QFrame::Plain);
    guide->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

    auto *layout = new QVBoxLayout(guide);
    layout->setContentsMargins(9, 6, 9, 7);
    layout->setSpacing(4);

    auto *headingRow = new QHBoxLayout;
    headingRow->setContentsMargins(0, 0, 0, 0);
    headingRow->setSpacing(6);
    headingRow->addWidget(text(guide, QStringLiteral("TribuCast quick guide"), true), 1);

    auto *toggle = new QToolButton(guide);
    toggle->setObjectName(QStringLiteral("tribucastGuideDetailsToggle"));
    toggle->setCheckable(true);
    toggle->setChecked(false);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    toggle->setText(QStringLiteral("Show scenarios"));
    toggle->setAccessibleName(QStringLiteral("Show broadcast scenarios"));
    toggle->setToolTip(QStringLiteral("Expand or collapse the TribuCast help"));
    headingRow->addWidget(toggle);
    layout->addLayout(headingRow);

    // Keep the everyday workflow visible even when scenarios are collapsed.
    // Use plain text and native Qt styling; no credentials or dynamic data.
    auto *summary = text(guide,
        QStringLiteral("Before each broadcast: Verify Server A/B and the Stream Security Code. "
                       "Set High priority, check that automatic backup is enabled, and click Apply. "
                       "Set start/stop times, Activate schedule, then close Settings. "
                       "If recovery is needed, protect the backup here."));
    layout->addWidget(summary);

    auto *details = new QWidget(guide);
    details->setObjectName(QStringLiteral("tribucastQuickGuideDetails"));
    details->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *detailsLayout = new QVBoxLayout(details);
    detailsLayout->setContentsMargins(0, 3, 0, 1);
    detailsLayout->setSpacing(4);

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
        QStringLiteral("In Stream Settings, choose the additional minutes and click Extend broadcast "
                       "before the scheduled stop time. Confirm the updated stop time; do not stop and restart streaming."));
    addScenario(detailsLayout, details, QStringLiteral("Internet interruption"),
        QStringLiteral("Keep OBS open and allow automatic reconnect. Check the stream status and notify "
                       "your TribuCast monitor if it does not recover. An active local backup may continue; "
                       "verify its status. Do not start a second broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("Low storage or backup warning"),
        QStringLiteral("The livestream may continue even if the automatic backup cannot start or is stopped. "
                       "Notify your TribuCast monitor or IT. Do not manually delete or move an active backup."));
    addScenario(detailsLayout, details, QStringLiteral("After the service"),
        QStringLiteral("Confirm the livestream has stopped and any local backup has finalized. "
                       "If recovery may be needed, select Protect current / last backup in the automatic backup section "
                       "and notify your monitor."));
    addScenario(detailsLayout, details, QStringLiteral("Local backup retention"),
        QStringLiteral("With IT-authorized cleanup enabled, routine verified backups are kept for 30 days by default. "
                       "Protected, interrupted or uncertain backups are kept. Use Protect saved backup to preserve an earlier recording before activating a new schedule. "
                       "Only release protection when your monitor or IT confirms recovery is no longer needed. "
                       "If automatic cleanup is disabled, backups remain until IT manages them."));

    details->hide();
    layout->addWidget(details);
    QObject::connect(toggle, &QToolButton::toggled, guide,
                     [toggle, details](bool expanded) {
        details->setVisible(expanded);
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
        toggle->setText(expanded ? QStringLiteral("Hide scenarios")
                                 : QStringLiteral("Show scenarios"));
        toggle->setAccessibleName(expanded ? QStringLiteral("Hide broadcast scenarios")
                                          : QStringLiteral("Show broadcast scenarios"));
    });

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
