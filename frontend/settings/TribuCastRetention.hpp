// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "TribuCastRetentionPolicy.hpp"
#include "TribuCastRetentionWindows.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUuid>
#include <atomic>
#include <chrono>
#include <future>
#include <functional>
#include <memory>
#include <utility>

namespace tribucast_retention {
namespace rules = tribucast_retention_policy;
inline constexpr const char *FolderName = "TribuCast Backups";
inline constexpr const char *ReceiptName = "ownership.dpapi";
inline constexpr const char *ManifestName = "backup.json";
inline constexpr const char *MediaName = "recording.mkv";
inline constexpr const char *PendingHold = "protect.pending";
inline QString utc() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs); }
inline QString folder(const QString &root) { return QDir(root).filePath(QString::fromLatin1(FolderName)); }
inline QString child(const QString &dir,const char *name) { return QDir(dir).filePath(QString::fromLatin1(name)); }
inline bool validId(const QString &id) {
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return re.match(id).hasMatch();
}
struct Config {
    QString root;
    rules::Policy policy;
    bool valid=false;
    bool testMode=false;
    bool releaseAllowed=false;
};
inline Config config() {
    Config c;
#ifdef _WIN32
    QSettings reg(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\TribuCast\\OBSBackup"),QSettings::Registry64Format);
    reg.setFallbacksEnabled(false);
    const auto raw=QDir::fromNativeSeparators(reg.value(QStringLiteral("ApprovedRecordingRoot")).toString());
    const auto root=QDir::cleanPath(raw);
    bool daysOk=false, deletionOk=false, testOk=false, releaseOk=false;
    const auto days=reg.value(QStringLiteral("RetentionDays"),30).toUInt(&daysOk);
    const auto deletion=reg.value(QStringLiteral("DeletionAllowed"),0).toUInt(&deletionOk);
    const auto test=reg.value(QStringLiteral("RetentionTestMode"),0).toUInt(&testOk);
    const auto release=reg.value(QStringLiteral("ProtectionReleaseAllowed"),0).toUInt(&releaseOk);
    const auto mode=reg.value(QStringLiteral("RetentionMode"),QStringLiteral("Preview")).toString();
    c.policy.days=days;
    c.policy.testRoot=QFileInfo(root).fileName().compare(QStringLiteral("TribuCastRetentionTest"),Qt::CaseInsensitive)==0;
    c.testMode=testOk && test==1 && c.policy.testRoot;
    if (mode==QStringLiteral("FixtureDelete") && c.testMode) c.policy.mode=rules::Mode::FixtureDelete;
    if (mode==QStringLiteral("ProductionDelete") && testOk && test==0 && !c.policy.testRoot)
        c.policy.mode=rules::Mode::ProductionDelete;
    c.policy.adminAuthorized=deletionOk && deletion==1 && c.policy.mode!=rules::Mode::Preview;
    c.policy.currentProcessCannotWritePolicy=tribucast_retention_win::currentProcessCannotWritePolicy();
    c.releaseAllowed=releaseOk && release==1 && c.policy.currentProcessCannotWritePolicy;
    c.valid=daysOk && deletionOk && testOk && releaseOk && c.policy.valid() &&
        reg.status()==QSettings::NoError && !raw.isEmpty() && root.size()>3 &&
        tribucast_retention_win::normalLocalPath(root);
    if (c.valid) c.root=root;
#endif
    return c;
}
inline QString modeLabel(const Config &c) {
    if (!c.valid) return QStringLiteral("Retention unavailable: administrator policy/location required.");
    if (!c.policy.adminAuthorized || !c.policy.currentProcessCannotWritePolicy ||
        c.policy.mode==rules::Mode::Preview)
        return QStringLiteral("Retention: %1 days | preview only").arg(c.policy.days);
    if (c.policy.mode==rules::Mode::FixtureDelete)
        return QStringLiteral("Retention: %1 days | synthetic test files only").arg(c.policy.days);
    return QStringLiteral("Retention: %1 days | authorized automatic cleanup").arg(c.policy.days);
}
struct Observation {
    QString creation, rootId, folderId, directoryId;
    bool valid() const { return !creation.isEmpty() && !rootId.isEmpty() && !folderId.isEmpty() && !directoryId.isEmpty(); }
};
struct Result {
    int examined=0, due=0, deleted=0, protectedCount=0, skipped=0, failures=0;
    QString state;
    QString summary() const {
        return QStringLiteral("%1 | Examined %2, due %3, deleted %4, protected %5, kept/skipped %6, failures %7.")
            .arg(state).arg(examined).arg(due).arg(deleted).arg(protectedCount).arg(skipped).arg(failures);
    }
};

#ifdef _WIN32
namespace win = tribucast_retention_win;

inline bool validRunPath(const QString &root,const QString &dir,const QString &id) {
    return validId(id) && win::samePath(dir,QDir(folder(root)).filePath(QStringLiteral("backup-")+id)) &&
        win::normalLocalPath(dir);
}
struct Context {
    QString root, base;
    win::PinChain rootPin;
    std::unique_ptr<win::PinChain> folderPin;
    std::unique_ptr<QLockFile> lock;
    bool okay=false;
    Context(const QString &r,bool create) : root(r),base(folder(r)),rootPin(r) {
        if (!rootPin) return;
        if (win::absent(base)) {
            if (!create || !QDir(root).mkdir(QString::fromLatin1(FolderName))) return;
        }
        folderPin=std::make_unique<win::PinChain>(base);
        if (!*folderPin) return;
        const auto lp=QDir(base).filePath(QStringLiteral(".tribucast-recording.lock"));
        if (!win::absent(lp)) {
            auto h=win::open(lp,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
            if (!h) return;
        }
        lock=std::make_unique<QLockFile>(lp);
        lock->setStaleLockTime(0);
        okay=lock->tryLock(0);
    }
};
inline QJsonObject parse(const QByteArray &bytes) {
    QJsonParseError err{};
    auto doc=QJsonDocument::fromJson(bytes,&err);
    return err.error==QJsonParseError::NoError && doc.isObject() ? doc.object() : QJsonObject{};
}
inline QByteArray json(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Indented); }
inline QString digest(const QByteArray &b) {
    return QString::fromLatin1(QCryptographicHash::hash(b,QCryptographicHash::Sha256).toHex());
}
inline bool audit(const QString &base,const QString &id,const QString &action,const QString &reason) {
    // Opening with OPEN_ALWAYS and seeking to EOF; never truncate a log.
    const QString p=QDir(base).filePath(QStringLiteral("retention-audit.jsonl"));
    auto h=win::open(p,GENERIC_WRITE,FILE_SHARE_READ,false,OPEN_ALWAYS);
    if (!h) return false;
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(h.get(),zero,nullptr,FILE_END)) return false;
    const QJsonObject data{{QStringLiteral("utc"),utc()},{QStringLiteral("recordingId"),id},
        {QStringLiteral("action"),action},{QStringLiteral("reason"),reason}};
    return win::writeAll(h.get(),QJsonDocument(data).toJson(QJsonDocument::Compact)+"\n");
}
inline Observation observe(const QString &root,const QString &dir,const QString &id) {
    if (!validRunPath(root,dir,id)) return {};
    win::PinChain rp(root),fp(folder(root)),dp(dir);
    if (!rp || !fp || !dp) return {};
    const auto file=child(dir,MediaName);
    auto h=win::open(file,FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
    if (!h) return {};
    const auto f=win::fingerprint(h.get(),file);
    return {win::creationIdentity(f),rp.identity(),fp.identity(),dp.identity()};
}
inline bool completeManifest(const QJsonObject &m,const QString &id) {
    return m.value(QStringLiteral("schema")).toInt(-1)==2 &&
        m.value(QStringLiteral("createdBy")).toString()==QStringLiteral("TribuCast OBS retention pilot") &&
        m.value(QStringLiteral("recordingId")).toString()==id &&
        m.value(QStringLiteral("file")).toString()==QString::fromLatin1(MediaName) &&
        m.value(QStringLiteral("state")).toString()==QStringLiteral("complete") &&
        m.value(QStringLiteral("retentionManaged")).isBool() &&
        m.value(QStringLiteral("retentionManaged")).toBool() &&
        m.value(QStringLiteral("protected")).isBool() &&
        m.value(QStringLiteral("manualProtect")).isBool() &&
        (!m.value(QStringLiteral("manualProtect")).toBool() || m.value(QStringLiteral("protected")).toBool()) &&
        m.value(QStringLiteral("fixture")).isBool();
}
inline qint64 completionSeconds(const QJsonObject &m) {
    const auto start=QDateTime::fromString(m.value(QStringLiteral("startedUtc")).toString(),Qt::ISODateWithMs);
    const auto end=QDateTime::fromString(m.value(QStringLiteral("completedUtc")).toString(),Qt::ISODateWithMs);
    if (!start.isValid() || !end.isValid() ||
        start.timeSpec()!=Qt::UTC || end.timeSpec()!=Qt::UTC ||
        end<start || end>QDateTime::currentDateTimeUtc()) return 0;
    return end.toSecsSinceEpoch();
}
inline bool newFile(const QString &path,const QByteArray &bytes) {
    auto h=win::open(path,GENERIC_WRITE,0,false,CREATE_NEW);
    return h && win::writeAll(h.get(),bytes);
}
inline bool replaceSidecar(const QString &path,const QByteArray &bytes) {
    // The caller has pinned all directories and locked this managed root.
    // Verify this particular existing sidecar before replacing it.
    auto old=win::open(path,FILE_READ_ATTRIBUTES,0);
    if (!old || bytes.isEmpty()) return false;
    old.reset(); // QSaveFile needs rename access to replace the old sidecar
    QSaveFile f(path);
    f.setDirectWriteFallback(false);
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (f.write(bytes)!=bytes.size()) { f.cancelWriting(); return false; }
    return f.commit();
}
inline QJsonObject proofObject(const QString &id,const QString &rootId,const QString &folderId,
                               const QString &dirId,const QJsonObject &finger,const QByteArray &manifest) {
    return {
        {QStringLiteral("version"),1},{QStringLiteral("recordingId"),id},
        {QStringLiteral("rootId"),rootId},{QStringLiteral("folderId"),folderId},
        {QStringLiteral("directoryId"),dirId},{QStringLiteral("file"),finger},
        {QStringLiteral("manifestSha256"),digest(manifest)}
    };
}
// Called only by the recorder after its own clean finalization while it holds
// the root recording lock; or by the explicit synthetic fixture generator.
inline bool seal(const QString &root,const QString &dir,const QString &id,const Observation &initial) {
    if (!initial.valid() || !validRunPath(root,dir,id)) return false;
    win::PinChain rp(root),fp(folder(root)),dp(dir);
    if (!rp || !fp || !dp || rp.identity()!=initial.rootId ||
        fp.identity()!=initial.folderId || dp.identity()!=initial.directoryId) return false;
    const auto mediaPath=child(dir,MediaName);
    auto media=win::open(mediaPath,FILE_READ_ATTRIBUTES,0);
    auto manifest=win::open(child(dir,ManifestName),GENERIC_READ,0);
    if (!media || !manifest || !win::absent(child(dir,ReceiptName))) return false;
    const auto finger=win::fingerprint(media.get(),mediaPath);
    const auto bytes=win::readBounded(manifest.get());
    const auto object=parse(bytes);
    if (win::creationIdentity(finger)!=initial.creation || !completeManifest(object,id) || completionSeconds(object)<=0)
        return false;
    const auto proof=proofObject(id,rp.identity(),fp.identity(),dp.identity(),finger,bytes);
    const auto receipt=win::dpapi(json(proof),true);
    return !receipt.isEmpty() && newFile(child(dir,ReceiptName),receipt);
}

struct Candidate {
    win::Handle media, manifest, receipt;
    QJsonObject m, proof;
    rules::Evidence evidence;
    QString why;
};
inline Candidate inspect(const Context &ctx,const QString &dir,const QString &id,
                         const win::PinChain &dirPin,bool deleting) {
    Candidate c;
    c.why=QStringLiteral("unverified, legacy, incomplete, changed or locked");
    if (!ctx.okay || !dirPin || !validRunPath(ctx.root,dir,id) ||
        !win::absent(child(dir,PendingHold))) return c;
    const auto path=child(dir,MediaName);
    // Exclusive media handle verifies inactivity and remains open through
    // deletion. For deletion request DELETE access on that exact handle.
    c.media=win::open(path,FILE_READ_ATTRIBUTES|(deleting?DELETE:0),0);
    c.manifest=win::open(child(dir,ManifestName),GENERIC_READ,0);
    c.receipt=win::open(child(dir,ReceiptName),GENERIC_READ,0);
    if (!c.media || !c.manifest || !c.receipt) return c;
    const auto mbytes=win::readBounded(c.manifest.get());
    c.m=parse(mbytes);
    const auto encrypted=win::readBounded(c.receipt.get());
    c.proof=parse(win::dpapi(encrypted,false));
    const auto finger=win::fingerprint(c.media.get(),path);
    if (finger.isEmpty() || !completeManifest(c.m,id) || completionSeconds(c.m)<=0 ||
        c.proof!=proofObject(id,ctx.rootPin.identity(),ctx.folderPin->identity(),dirPin.identity(),finger,mbytes))
        return c;
    c.evidence.owned=true; c.evidence.complete=true; c.evidence.exclusive=true;
    c.evidence.held=c.m.value(QStringLiteral("protected")).toBool();
    c.evidence.fixture=c.m.value(QStringLiteral("fixture")).toBool();
    c.evidence.completed=completionSeconds(c.m);
    c.why=QStringLiteral("verified");
    return c;
}
inline bool sameConfig(const Config &a,const Config &b) {
    return b.valid && win::samePath(a.root,b.root) &&
        a.policy.mode==b.policy.mode && a.policy.days==b.policy.days &&
        a.policy.adminAuthorized==b.policy.adminAuthorized &&
        a.policy.currentProcessCannotWritePolicy==b.policy.currentProcessCannotWritePolicy &&
        a.testMode==b.testMode && a.policy.testRoot==b.policy.testRoot;
}

inline Result scan(const Config &cfg,bool forcePreview,const std::atomic<bool> &cancel) {
    Result r;
    r.state=forcePreview?QStringLiteral("Cleanup preview"):modeLabel(cfg);
    if (!cfg.valid) { r.state=QStringLiteral("No valid retention policy; kept all files"); return r; }
    if (win::absent(folder(cfg.root))) { r.state=QStringLiteral("No backup directory yet"); return r; }
    Context ctx(cfg.root,false);
    if (!ctx.okay) { r.state=QStringLiteral("Backup directory locked or unsafe; kept all files"); return r; }
    const bool possibleDelete=!forcePreview && cfg.policy.adminAuthorized &&
        cfg.policy.currentProcessCannotWritePolicy && cfg.policy.mode!=rules::Mode::Preview;
    QElapsedTimer budget; budget.start();
    QDirIterator it(ctx.base,QStringList{QStringLiteral("backup-*")},
                    QDir::Dirs|QDir::NoDotAndDotDot|QDir::Hidden|QDir::System,QDirIterator::NoIteratorFlags);
    while (it.hasNext()) {
        // Keep cleanup bounded; never crawl arbitrary paths or compete with a
        // recording. A later startup/broadcast can process another batch.
        if (cancel.load() || budget.elapsed()>4000 || r.examined>=1000 || r.deleted>=20) {
            r.state+=QStringLiteral(" (bounded batch; remaining kept)"); break;
        }
        const auto path=it.next();
        const auto id=QFileInfo(path).fileName().mid(7);
        ++r.examined;
        if (!validRunPath(ctx.root,path,id)) { ++r.skipped; continue; }
        win::PinChain pin(path);
        auto c=inspect(ctx,path,id,pin,possibleDelete);
        const auto d=rules::evaluate(cfg.policy,c.evidence,QDateTime::currentSecsSinceEpoch(),forcePreview);
        if (d==rules::Decision::KeepProtected) { ++r.protectedCount; continue; }
        if (d==rules::Decision::KeepUnverified || d==rules::Decision::KeepNotDue ||
            d==rules::Decision::KeepWrongMode) { ++r.skipped; continue; }
        ++r.due;
        if (d==rules::Decision::Preview) {
            if (!audit(ctx.base,id,QStringLiteral("preview"),QStringLiteral("Eligible by age; no removal"))) ++r.failures;
            continue;
        }
        // Authorization is rechecked immediately before each destructive action.
        // A failed durable pre-delete audit or a changed policy aborts the pass.
        if (cancel.load() || !sameConfig(cfg,config()) ||
            !audit(ctx.base,id,QStringLiteral("delete-attempt"),QStringLiteral("Verified complete, aged, unprotected and exclusively opened"))) {
            ++r.failures; r.state+=QStringLiteral(" (stopped: policy, cancellation or audit)"); break;
        }
        if (cancel.load() || !sameConfig(cfg,config()) ||
            !win::absent(child(path,PendingHold)) ||
            win::fingerprint(c.media.get(),child(path,MediaName))!=c.proof.value(QStringLiteral("file")).toObject()) {
            audit(ctx.base,id,QStringLiteral("delete-aborted"),QStringLiteral("Policy or cancellation changed"));
            break;
        }
        // Same validated HANDLE; no DeleteFile(path), wildcard or recursive removal.
        // Metadata handles and pinned directories remain held. Receipt/journal
        // remain on disk as tombstones even after removal of the MKV.
        const bool marked=win::deleteVerifiedHandle(c.media);
        c.media.reset();
        if (!marked) {
            ++r.failures;
            audit(ctx.base,id,QStringLiteral("delete-failed"),QStringLiteral("Windows refused disposition"));
        } else if (win::absent(child(path,MediaName))) {
            ++r.deleted;
            if (!audit(ctx.base,id,QStringLiteral("deleted"),QStringLiteral("Exact video handle closed; media path absent"))) {
                ++r.failures; r.state+=QStringLiteral(" (stopped: result audit failed)"); break;
            }
        } else {
            ++r.failures;
            audit(ctx.base,id,QStringLiteral("delete-uncertain"),QStringLiteral("Disposition accepted; path not confirmed absent"));
            break;
        }
    }
    audit(ctx.base,QString{},QStringLiteral("scan-summary"),r.summary());
    return r;
}

inline QString changeProtection(const Config &cfg,const QString &selected,bool release) {
    if (!cfg.valid || (release && !cfg.releaseAllowed))
        return QStringLiteral("Protection release requires administrator authorization; no change.");
    const auto file=QDir::fromNativeSeparators(selected);
    const auto dir=QFileInfo(file).absolutePath();
    const auto id=QFileInfo(dir).fileName().mid(7);
    if (!win::samePath(file,child(dir,MediaName)) || !validRunPath(cfg.root,dir,id))
        return QStringLiteral("Choose the recording.mkv inside an owned backup folder under the approved root.");
    Context ctx(cfg.root,false);
    if (!ctx.okay) return QStringLiteral("Backup directory is locked, active or unsafe; no change.");
    win::PinChain pin(dir);
    auto c=inspect(ctx,dir,id,pin,false);
    if (!c.evidence.owned || !c.evidence.complete)
        return QStringLiteral("Legacy, incomplete or unverified recording is already excluded from deletion. No release is possible.");
    if (release && (!config().releaseAllowed || !sameConfig(cfg,config())))
        return QStringLiteral("Administrator policy changed; no release.");
    if (c.evidence.held==!release)
        return release?QStringLiteral("Recording is already unprotected."):QStringLiteral("Recording is already protected.");
    const bool logged=audit(ctx.base,id,release?QStringLiteral("release-attempt"):QStringLiteral("protect-attempt"),
                            QStringLiteral("Explicit operator action"));
    if (release && !logged) return QStringLiteral("Audit unavailable; release refused.");
    c.m.insert(QStringLiteral("protected"),!release);
    c.m.insert(QStringLiteral("manualProtect"),!release);
    c.m.insert(QStringLiteral("reason"),release?QStringLiteral("Protection explicitly released"):QStringLiteral("Protected by operator"));
    const auto bytes=json(c.m);
    c.proof.insert(QStringLiteral("manifestSha256"),digest(bytes));
    const auto proof=win::dpapi(json(c.proof),true);
    if (proof.isEmpty()) {
        if (!release && newFile(child(dir,PendingHold),QByteArray("Protection requested; authentication failed. Keep.\n")))
            return QStringLiteral("Protection held conservatively; SCI must review the pending marker.");
        return QStringLiteral("Cannot authenticate protection change. Disable deletion and preserve manually; notify SCI.");
    }
    // In case of crash between the two replacements, the hash will disagree
    // and the entry is permanently ineligible unless investigated by SCI.
    c.manifest.reset(); c.receipt.reset();
    if (!replaceSidecar(child(dir,ReceiptName),proof) || !replaceSidecar(child(dir,ManifestName),bytes)) {
        if (!release) newFile(child(dir,PendingHold),QByteArray("Protection requested; transaction failed. Keep.\n"));
        audit(ctx.base,id,QStringLiteral("protection-change-failed"),QStringLiteral("Metadata transaction incomplete; keep"));
        return QStringLiteral("Protection update did not complete. Disable deletion, preserve the recording and notify SCI.");
    }
    audit(ctx.base,id,release?QStringLiteral("released"):QStringLiteral("protected"),QStringLiteral("Explicit operator action"));
    return release?QStringLiteral("Protection released. Normal retention may apply on a future authorized cleanup.")
                  :QStringLiteral("Recording protected. Automatic cleanup will keep it.");
}

// Synthetic fixtures never use, rename, backdate or modify an existing video.
// Only allowed by administrator policy in a dedicated test root, in preview.
inline QString fixtures(const Config &cfg) {
    if (!cfg.valid || !cfg.testMode || cfg.policy.mode!=rules::Mode::Preview ||
        !cfg.policy.currentProcessCannotWritePolicy)
        return QStringLiteral("Fixture generation requires administrator-enabled test root and preview mode.");
    Context ctx(cfg.root,true);
    if (!ctx.okay) return QStringLiteral("Cannot lock the dedicated test directory.");
    int made=0;
    const auto now=QDateTime::currentDateTimeUtc();
    for (int i=0;i<4;++i) {
        const bool held=i==1 || i==3;
        const bool incomplete=i==3;
        const auto id=QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto name=QStringLiteral("backup-")+id;
        const auto dir=QDir(ctx.base).filePath(name);
        const auto end=i==2?now:now.addDays(-int(cfg.policy.days)-1);
        if (!QDir(ctx.base).mkdir(name)) continue;
        win::PinChain pin(dir);
        if (!pin) continue;
        if (!newFile(child(dir,MediaName),QByteArray("TRIBUCAST SYNTHETIC TEST ONLY; NOT VIDEO.\n"))) continue;
        const QJsonObject manifest{
            {QStringLiteral("schema"),2},{QStringLiteral("createdBy"),QStringLiteral("TribuCast OBS retention pilot")},
            {QStringLiteral("recordingId"),id},{QStringLiteral("file"),QString::fromLatin1(MediaName)},
            {QStringLiteral("state"),incomplete?QStringLiteral("interrupted_or_uncertain"):QStringLiteral("complete")},
            {QStringLiteral("startedUtc"),end.addSecs(-60).toString(Qt::ISODateWithMs)},
            {QStringLiteral("completedUtc"),end.toString(Qt::ISODateWithMs)},
            {QStringLiteral("protected"),held},{QStringLiteral("manualProtect"),held},
            {QStringLiteral("retentionManaged"),!incomplete},{QStringLiteral("fixture"),true},
            {QStringLiteral("reason"),QStringLiteral("Synthetic test fixture; not a service")}
        };
        if (!newFile(child(dir,ManifestName),json(manifest))) continue;
        if (!incomplete && !seal(ctx.root,dir,id,observe(ctx.root,dir,id))) continue;
        audit(ctx.base,id,QStringLiteral("fixture-created"),QStringLiteral("Synthetic data only"));
        ++made;
    }
    const auto unrelated=QDir(ctx.base).filePath(QStringLiteral("unrelated-")+QUuid::createUuid().toString(QUuid::WithoutBraces)+QStringLiteral(".txt"));
    newFile(unrelated,QByteArray("Unrelated synthetic sentinel. Must remain.\n"));
    return QStringLiteral("Created %1 of 4 synthetic cases (aged, protected, fresh, incomplete) and attempted an unrelated sentinel. Preview before deletion.").arg(made);
}
#else
inline Observation observe(const QString &,const QString &,const QString &) { return {}; }
inline bool seal(const QString &,const QString &,const QString &,const Observation &) { return false; }
inline Result scan(const Config &,bool,const std::atomic<bool> &) { Result r; r.state=QStringLiteral("Windows NTFS retention only; kept all files."); return r; }
inline QString changeProtection(const Config &,const QString &,bool) { return QStringLiteral("Windows-only pilot."); }
inline QString fixtures(const Config &) { return QStringLiteral("Windows-only pilot."); }
#endif

// Worker performs a bounded scan off the GUI thread, with no OBS API calls.
// No future is abandoned. The controller cancels, then joins on OBS exit.
class Worker {
    std::future<Result> task;
    std::atomic<bool> cancelFlag{false};
    QTimer poll;
    QString latest=QStringLiteral("No retention scan yet.");
    std::function<void(const QString &)> reporter;
public:
    Worker() {
        poll.setInterval(200);
        QObject::connect(&poll,&QTimer::timeout,&poll,[this] { finish(); });
    }
    bool running() const { return task.valid(); }
    const QString &message() const { return latest; }
    void setReporter(std::function<void(const QString &)> f) { reporter=std::move(f); }
    void finish() {
        if (!task.valid() || task.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready) return;
        try { latest=task.get().summary(); }
        catch (...) { latest=QStringLiteral("Retention scan failed; unverified recordings kept. Check audit."); }
        poll.stop();
        if (reporter) reporter(latest);
    }
    void start(bool preview) {
        if (running()) return;
        auto cfg=config();
        try {
            cancelFlag.store(false);
            task=std::async(std::launch::async,[this,cfg,preview] { return scan(cfg,preview,cancelFlag); });
            poll.start();
            latest=QStringLiteral("Checking retention in background...");
        } catch (...) { latest=QStringLiteral("Retention worker unavailable; kept backups."); }
    }
    void cancel() { cancelFlag.store(true); }
    void shutdown() {
        cancel();
        poll.stop();
        if (task.valid()) { try { task.get(); } catch (...) {} }
    }
};
inline Worker &worker() { static Worker *w=new Worker; return *w; }

} // namespace tribucast_retention
