// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs.h>
#include <util/config-file.h>
#include <QByteArray>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <initializer_list>

// SCI pilot, not an upstream service extension. This intentionally limits the
// first rollout to OBS Simple output mode. Never rewrite Advanced stream/record
// encoder JSON or change the base canvas or audio channel/mixer configuration.
namespace tribucast_optimized {

inline constexpr const char *Section = "TribuCastOptimized";
inline constexpr const char *Snapshot = "OriginalSettings";

struct Field {
    const char *section;
    const char *key;
    const char *preferred;
};

// Store ONLY the fields we touch; no credentials, scene or audio source data.
inline constexpr Field Fields[] = {
    {"Video", "OutputCX", "1280"},
    {"Video", "OutputCY", "720"},
    {"Video", "FPSType", "1"}, // integer FPS, not the common-list index
    {"Video", "FPSInt", "20"},
    {"Video", "ScaleType", "bicubic"},
    {"SimpleOutput", "StreamEncoder", "x264"}, // replaced using OBS's detected UI list
    {"SimpleOutput", "StreamAudioEncoder", "aac"},
    {"SimpleOutput", "VBitrate", "1000"},
    {"SimpleOutput", "ABitrate", "96"},
    {"SimpleOutput", "UseAdvanced", "true"},
    {"SimpleOutput", "Preset", "superfast"},
    {"SimpleOutput", "x264Settings", ""},
    {"SimpleOutput", "QSVPreset", "balanced"},
    {"SimpleOutput", "NVENCPreset2", "p4"},
    {"SimpleOutput", "AMDPreset", "balanced"},
    {"Output", "Reconnect", "true"},
    {"Output", "RetryDelay", "2"},
    {"Output", "MaxRetries", "60"},
    {"Output", "DynamicBitrate", "true"},
    {"Stream1", "IgnoreRecommended", "false"},
    {"Stream1", "EnableMultitrackVideo", "false"},
};

inline QString fieldName(const Field &f)
{
    return QString::fromLatin1(f.section) + QLatin1Char('/') + QString::fromLatin1(f.key);
}

inline QJsonObject capture(config_t *cfg)
{
    QJsonObject result;
    for (const auto &f : Fields) {
        QJsonObject entry;
        entry.insert(QStringLiteral("user"), config_has_user_value(cfg, f.section, f.key));
        entry.insert(QStringLiteral("value"),
                     QString::fromUtf8(config_get_string(cfg, f.section, f.key)));
        result.insert(fieldName(f), entry);
    }
    return result;
}

inline bool validSnapshot(const QJsonObject &values)
{
    int expected = 0;
    for (const auto &f : Fields) {
        ++expected;
        const auto v = values.value(fieldName(f));
        if (!v.isObject())
            return false;
        const auto o = v.toObject();
        if (!o.value(QStringLiteral("user")).isBool() ||
            !o.value(QStringLiteral("value")).isString())
            return false;
    }
    return values.size() == expected;
}

inline void restore(config_t *cfg, const QJsonObject &values)
{
    for (const auto &f : Fields) {
        const auto entry = values.value(fieldName(f)).toObject();
        if (entry.value(QStringLiteral("user")).toBool()) {
            const auto val = entry.value(QStringLiteral("value")).toString().toUtf8();
            config_set_string(cfg, f.section, f.key, val.constData());
        } else {
            config_remove_value(cfg, f.section, f.key);
        }
    }
}

inline QByteArray encodeSnapshot(const QJsonObject &values)
{
    QJsonObject doc;
    doc.insert(QStringLiteral("version"), 1);
    doc.insert(QStringLiteral("values"), values);
    return QJsonDocument(doc).toJson(QJsonDocument::Compact);
}

inline bool decodeSnapshot(const QByteArray &text, QJsonObject &values)
{
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(text, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const auto o = doc.object();
    if (o.value(QStringLiteral("version")).toInt(-1) != 1)
        return false;
    values = o.value(QStringLiteral("values")).toObject();
    return validSnapshot(values);
}

inline bool isTribuCast(obs_service_t *service)
{
    if (!service)
        return false;
    obs_data_t *data = obs_service_get_settings(service);
    if (!data)
        return false;
    const bool match = QString::fromUtf8(obs_data_get_string(data, "service")) ==
                       QStringLiteral("TribuCast");
    obs_data_release(data);
    return match;
}

inline QString selectEncoder(QComboBox *detected, config_t *cfg)
{
    if (!detected)
        return {};
    // The normal OBS Settings encoder list has already filtered by the service
    // and registered encoder support. Presence is not proof of driver success.
    const auto forced = QString::fromUtf8(config_get_string(cfg, Section, "TrialForceSoftware"));
    if (forced != QStringLiteral("true")) {
        for (const char *id : {"qsv", "nvenc", "amd"}) {
            const auto choice = QString::fromLatin1(id);
            if (detected->findData(choice) >= 0)
                return choice;
        }
    }
    if (detected->findData(QStringLiteral("x264")) >= 0)
        return QStringLiteral("x264");
    return {};
}

struct Transition {
    bool changed = false;
    bool selected = false;
    bool hadSnapshot = false;
    QByteArray priorSnapshot;
    QJsonObject previous;
    QString encoder;
    QString message;
};

// Rollback current settings and the saved original snapshot together.
inline void rollback(config_t *cfg, const Transition &transaction)
{
    if (!transaction.changed || !validSnapshot(transaction.previous))
        return;
    restore(cfg, transaction.previous);
    if (transaction.hadSnapshot)
        config_set_string(cfg, Section, Snapshot, transaction.priorSnapshot.constData());
    else
        config_remove_value(cfg, Section, Snapshot);
}

// Apply after the regular Settings save (so OBS's own selected service and
// output options are known), snapshot BEFORE the normal save changes anything.
inline Transition transition(config_t *cfg, const QJsonObject &beforeSave,
                             bool selected, bool active, QComboBox *detected)
{
    Transition t;
    t.selected = selected;
    t.hadSnapshot = config_has_user_value(cfg, Section, Snapshot);
    t.priorSnapshot = QByteArray(config_get_string(cfg, Section, Snapshot));
    if (!selected && !t.hadSnapshot)
        return t;
    if (active) {
        // Opening/extending a live schedule is not a reason to modify encoders.
        if ((selected && !t.hadSnapshot) || (!selected && t.hadSnapshot))
            t.message = QStringLiteral("TribuCast optimization requires all OBS outputs to be inactive. Apply again after stopping them.");
        return t;
    }
    QJsonObject original;
    if (t.hadSnapshot && !decodeSnapshot(t.priorSnapshot, original)) {
        t.message = QStringLiteral("The saved TribuCast optimization snapshot is invalid. No automatic profile changes were made. Contact SCI.");
        return t;
    }
    t.previous = capture(cfg);
    if (!selected) {
        restore(cfg, original);
        config_remove_value(cfg, Section, Snapshot);
    } else {
        // Refuse to alter advanced profiles or a non-16:9 base canvas in this
        // initial pilot. In particular, do not silently reroute audio tracks.
        const QString mode = QString::fromUtf8(config_get_string(cfg, "Output", "Mode"));
        const quint64 width = config_get_uint(cfg, "Video", "BaseCX");
        const quint64 height = config_get_uint(cfg, "Video", "BaseCY");
        const auto channels = QString::fromUtf8(config_get_string(cfg, "Audio", "ChannelSetup"));
        const bool standardAudio = channels == QStringLiteral("Stereo") || channels == QStringLiteral("Mono");
        if (mode != QStringLiteral("Simple") || !height || width * 9 != height * 16 || !standardAudio) {
            // If a prior overlay exists, restore it before leaving the pilot.
            if (t.hadSnapshot) {
                restore(cfg, original);
                config_remove_value(cfg, Section, Snapshot);
            }
            t.message = QStringLiteral("Automatic TribuCast optimization is currently qualified for Simple output mode, a 16:9 canvas, and mono/stereo audio only. Other configurations need SCI review.");
        } else {
            t.encoder = selectEncoder(detected, cfg);
            if (t.encoder.isEmpty()) {
                t.message = QStringLiteral("No compatible H.264 encoder was detected. No automatic changes were made.");
                return t;
            }
            if (!t.hadSnapshot) {
                if (!validSnapshot(beforeSave)) {
                    t.message = QStringLiteral("Could not capture the previous profile settings. No automatic changes were made.");
                    return t;
                }
                const auto snapshot = encodeSnapshot(beforeSave);
                config_set_string(cfg, Section, Snapshot, snapshot.constData());
            }
            // Optional engineer-only trial FPS (20/25/30) and force-software
            // override may be configured in the TEST profile when OBS is closed.
            const auto trial = config_get_int(cfg, Section, "TrialFPS");
            const QByteArray fps = QByteArray::number(static_cast<qlonglong>(trial == 25 || trial == 30 ? trial : 20));
            const auto encoder = t.encoder.toUtf8();
            for (const auto &field : Fields) {
                const auto name = fieldName(field);
                const char *value = field.preferred;
                if (name == QStringLiteral("Video/FPSInt"))
                    value = fps.constData();
                else if (name == QStringLiteral("SimpleOutput/StreamEncoder"))
                    value = encoder.constData();
                config_set_string(cfg, field.section, field.key, value);
            }
        }
    }
    t.changed = capture(cfg) != t.previous ||
        config_has_user_value(cfg, Section, Snapshot) != t.hadSnapshot ||
        QByteArray(config_get_string(cfg, Section, Snapshot)) != t.priorSnapshot;
    if (t.changed && config_save_safe(cfg, "tmp", nullptr) != CONFIG_SUCCESS) {
        rollback(cfg, t);
        t.changed = false;
        t.message = QStringLiteral("Cannot save the TribuCast settings snapshot. No optimization was applied.");
    }
    return t;
}

} // namespace tribucast_optimized
