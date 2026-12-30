// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QSizePolicy>
#include <QString>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

namespace tribucast_disclosure {
struct Section {
    QToolButton *button;
    QWidget *body;
    QVBoxLayout *layout;
};

// Native disclosure button, not a separate window or menu. The body stays
// alive when collapsed so schedule, backup state and input values survive.
inline Section make(QWidget *host, const QString &title, const QString &objectName)
{
    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *outer = new QVBoxLayout(host);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(4);
    auto *button = new QToolButton(host);
    button->setObjectName(objectName);
    button->setText(title);
    button->setCheckable(true);
    button->setChecked(false);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setArrowType(Qt::RightArrow);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    button->setAccessibleName(QString(title).replace(QStringLiteral("&&"), QStringLiteral("&")));
    outer->addWidget(button);

    auto *body = new QWidget(host);
    body->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *layout = new QVBoxLayout(body);
    layout->setContentsMargins(8, 4, 8, 6);
    layout->setSpacing(5);
    body->hide();
    outer->addWidget(body);
    QObject::connect(button, &QToolButton::toggled, host, [button, body](bool expanded) {
        body->setVisible(expanded);
        button->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    });
    return {button, body, layout};
}

inline void collapse(QWidget *host, const QString &objectName)
{
    if (auto *button = host->findChild<QToolButton *>(objectName))
        button->setChecked(false);
}
} // namespace tribucast_disclosure
