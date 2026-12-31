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
    // Plain instructions are escaped before applying limited, local emphasis.
    // Highlight only the control names from the operator guide.
    auto emphasized = instruction.toHtmlEscaped();
    const char *const controls[] = {
        "Get My Stream Security Code", "Process Priority", "Apply",
        "Start Streaming", "Stop Streaming", "Activate Schedule",
        "Extend Broadcast", "Cancel Schedule"
    };
    for (const auto *control : controls) {
        const auto name = QString::fromLatin1(control);
        emphasized.replace(name, QStringLiteral("<b>") + name + QStringLiteral("</b>"));
    }
    emphasized.replace(QStringLiteral("\n"), QStringLiteral("<br>"));
    body->setTextFormat(Qt::RichText);
    body->setText(emphasized);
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

    addScenario(detailsLayout, details, QStringLiteral("System Requirements"),
        QStringLiteral("• 16 GB of system memory or more.\n"
                       "• Wired internet connection with at least 10 Mbps upload speed recommended.\n"
                       "• Close unnecessary applications to maximize computer performance."));
    addScenario(detailsLayout, details, QStringLiteral("Before Each Broadcast"),
        QStringLiteral("Select Server A or B and enter the Stream Security Code for the current service. "
                       "If needed, click Get My Stream Security Code. If not already set to High, "
                       "set Process Priority to High and click Apply.\n\n"
                       "Test your camera, sound and internet connection. "
                       "Keep OBS open and the computer awake throughout the broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("Starting and Stopping a Broadcast"),
        QStringLiteral("Close Settings and select Start Streaming or Stop Streaming in the main OBS window. "
                       "Always confirm the broadcast status."));
    addScenario(detailsLayout, details, QStringLiteral("Optional: Automatic Broadcast Scheduler"),
        QStringLiteral("The scheduler is an optional convenience that allows you to automatically start "
                       "and stop a broadcast at designated times.\n\n"
                       "To use it, open the scheduler in Stream Settings, enter the desired start and stop times, "
                       "select Activate Schedule, and close Settings."));
    addScenario(detailsLayout, details, QStringLiteral("Extending a Scheduled Broadcast"),
        QStringLiteral("If a service is running longer than expected, open the scheduler, select the "
                       "additional minutes needed and click Extend Broadcast before the scheduled stop time. "
                       "Confirm the updated stop time."));
    addScenario(detailsLayout, details, QStringLiteral("Ending a Scheduled Broadcast Early"),
        QStringLiteral("If a service ends earlier than expected, simply click Stop Streaming in the main "
                       "OBS window. There is no need to wait until the scheduled stop time."));
    addScenario(detailsLayout, details, QStringLiteral("Canceling a Schedule"),
        QStringLiteral("To cancel an automatic schedule, open the scheduler and select Cancel Schedule. "
                       "Canceling a schedule does not stop an active broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("Internet Interruption"),
        QStringLiteral("Keep OBS open and allow it to reconnect automatically. If the connection does not "
                       "recover, contact your TribuCast monitor. Do not start a second broadcast."));
    addScenario(detailsLayout, details, QStringLiteral("After the Service"),
        QStringLiteral("Confirm that the broadcast has stopped."));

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
