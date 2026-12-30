// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace tribucast_retention_policy {
inline constexpr std::int64_t Day = 86400;
enum class Mode { Preview, FixtureDelete, ProductionDelete };
enum class Decision { KeepUnverified, KeepProtected, KeepNotDue, KeepWrongMode, Preview, Delete };
struct Policy {
    Mode mode = Mode::Preview;
    unsigned days = 30;
    bool adminAuthorized = false;
    bool testRoot = false;
    bool currentProcessCannotWritePolicy = false;
    bool valid() const { return days >= 1 && days <= 3650; }
};
struct Evidence {
    bool owned = false; // authenticated manifest, root, directory and exact file identity
    bool complete = false;
    bool held = true;
    bool fixture = false;
    bool exclusive = false;
    std::int64_t completed = 0;
};
inline Decision evaluate(const Policy &p, const Evidence &e, std::int64_t now,
                         bool forcePreview = false) {
    if (!p.valid() || !e.owned || !e.complete || !e.exclusive ||
        e.completed <= 0 || now < e.completed)
        return Decision::KeepUnverified;
    if (e.held) return Decision::KeepProtected;
    if (now - e.completed < static_cast<std::int64_t>(p.days) * Day)
        return Decision::KeepNotDue;
    if (p.mode == Mode::FixtureDelete && (!p.testRoot || !e.fixture))
        return Decision::KeepWrongMode;
    if (p.mode == Mode::ProductionDelete && (p.testRoot || e.fixture))
        return Decision::KeepWrongMode;
    if (forcePreview || p.mode == Mode::Preview || !p.adminAuthorized ||
        !p.currentProcessCannotWritePolicy)
        return Decision::Preview;
    return Decision::Delete;
}
}
