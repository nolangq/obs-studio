// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <optional>

namespace tribucast_backup_policy {
inline constexpr std::uint64_t GB = 1000000000ULL;
struct Policy {
    bool allowed = false;
    std::uint64_t warn = 20 * GB;
    std::uint64_t start = 10 * GB;
    std::uint64_t stop = 5 * GB;
    unsigned retentionDays = 30; // informational, deletion disabled
    bool valid() const {
        return stop > 0 && stop < start && start < warn &&
            retentionDays > 0 && retentionDays <= 3650;
    }
};
enum class Begin { Disabled, LowOrUnknown, Warn, Record };
enum class Continue { StopBackupOnly, Warn, Record };
using Bytes = std::optional<std::uint64_t>;
inline Bytes restrictForTest(Bytes actual, Bytes simulated) {
    if (actual && simulated && *simulated < *actual)
        return simulated;
    return actual; // never bypass actual space, including unknown
}
inline Begin before(const Policy &p, bool optedIn, Bytes bytes) {
    if (!p.valid() || !p.allowed || !optedIn) return Begin::Disabled;
    if (!bytes || *bytes < p.start) return Begin::LowOrUnknown;
    return *bytes < p.warn ? Begin::Warn : Begin::Record;
}
inline Continue during(const Policy &p, Bytes bytes, bool writeFailed) {
    if (!p.valid() || !p.allowed || !bytes || *bytes < p.stop || writeFailed)
        return Continue::StopBackupOnly;
    return *bytes < p.warn ? Continue::Warn : Continue::Record;
}
struct Completion {
    bool streamStopConfirmed = false;
    bool streamStopSuccess = false;
    bool recordingStopConfirmed = false;
    bool recordingStopSuccess = false;
    bool nonemptyFile = false;
    bool interruption = false;
    bool manualProtect = false;
    bool backupFault = false;
    bool complete() const {
        return streamStopConfirmed && streamStopSuccess && recordingStopConfirmed &&
            recordingStopSuccess && nonemptyFile && !backupFault;
    }
    bool protectedRecording() const {
        return !complete() || interruption || manualProtect;
    }
};
// No deletion mechanism is present in this pilot.
}
