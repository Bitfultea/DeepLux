#include "TriggerGroup.h"

#include <QJsonArray>
#include <limits>

namespace DeepLux {

namespace {

QString syncModeToString(TriggerSyncMode mode) {
    switch (mode) {
    case TriggerSyncMode::TimestampWindow:
        return QStringLiteral("timestamp_window");
    case TriggerSyncMode::SoftwareSync:
        return QStringLiteral("software_sync");
    case TriggerSyncMode::DatasetIndexPair:
    default:
        return QStringLiteral("dataset_index");
    }
}

TriggerSyncMode syncModeFromString(const QString& text) {
    if (text == QLatin1String("timestamp_window")) {
        return TriggerSyncMode::TimestampWindow;
    }
    if (text == QLatin1String("software_sync")) {
        return TriggerSyncMode::SoftwareSync;
    }
    return TriggerSyncMode::DatasetIndexPair;
}

} // namespace

QJsonObject TriggerGroupSpec::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("name"), name);
    QJsonArray sources;
    for (const QString& s : sourceIds) {
        sources.append(s);
    }
    obj.insert(QStringLiteral("sourceIds"), sources);
    obj.insert(QStringLiteral("mode"), syncModeToString(mode));
    obj.insert(QStringLiteral("maxSkewMs"), static_cast<qint64>(maxSkewMs));
    return obj;
}

TriggerGroupSpec TriggerGroupSpec::fromJson(const QJsonObject& json) {
    TriggerGroupSpec spec;
    spec.id = json.value(QStringLiteral("id")).toString();
    spec.name = json.value(QStringLiteral("name")).toString();
    for (const QJsonValue& val : json.value(QStringLiteral("sourceIds")).toArray()) {
        const QString src = val.toString();
        if (!src.isEmpty()) {
            spec.sourceIds.append(src);
        }
    }
    spec.mode = syncModeFromString(json.value(QStringLiteral("mode")).toString());
    spec.maxSkewMs = qMax<qint64>(0, static_cast<qint64>(json.value(QStringLiteral("maxSkewMs")).toDouble(50.0)));
    return spec;
}

TriggerGroupCoordinator::TriggerGroupCoordinator(const TriggerGroupSpec& spec) {
    configure(spec);
}

void TriggerGroupCoordinator::configure(const TriggerGroupSpec& spec) {
    QMutexLocker locker(&m_mutex);
    m_spec = spec;
    m_sequenceBuffers.clear();
    m_latestBySource.clear();
}

TriggerGroupSpec TriggerGroupCoordinator::spec() const {
    QMutexLocker locker(&m_mutex);
    return m_spec;
}

bool TriggerGroupCoordinator::pushFrame(const QString& sourceId, quint64 sequenceId, qint64 timestampMs,
                                        const ImageData& frame, QString* error) {
    QMutexLocker locker(&m_mutex);
    if (m_spec.sourceIds.isEmpty()) {
        if (error) {
            *error = QStringLiteral("同步组未配置任何数据源");
        }
        return false;
    }
    if (!m_spec.sourceIds.contains(sourceId)) {
        if (error) {
            *error = QStringLiteral("未知数据源：%1").arg(sourceId);
        }
        return false;
    }

    PendingEntry entry;
    entry.sequenceId = sequenceId;
    entry.timestampMs = timestampMs;
    entry.frame = frame;

    if (m_spec.mode == TriggerSyncMode::DatasetIndexPair) {
        m_sequenceBuffers[sequenceId].insert(sourceId, std::move(entry));
    } else {
        m_latestBySource.insert(sourceId, std::move(entry));
    }
    return true;
}

std::optional<TriggerFrameBundle> TriggerGroupCoordinator::tryTakeReadyBundle(QString* rejectReason) {
    QMutexLocker locker(&m_mutex);
    if (m_spec.sourceIds.isEmpty()) {
        if (rejectReason) {
            *rejectReason = QStringLiteral("同步组数据源列表为空");
        }
        return std::nullopt;
    }

    if (m_spec.mode == TriggerSyncMode::DatasetIndexPair) {
        QStringList missing;
        for (auto it = m_sequenceBuffers.begin(); it != m_sequenceBuffers.end(); ++it) {
            const QMap<QString, PendingEntry>& map = it.value();
            missing.clear();
            for (const QString& src : m_spec.sourceIds) {
                if (!map.contains(src)) {
                    missing.append(src);
                }
            }
            if (missing.isEmpty()) {
                TriggerFrameBundle bundle;
                bundle.groupId = m_spec.id;
                bundle.sequenceId = it.key();
                qint64 minTs = std::numeric_limits<qint64>::max();
                for (const QString& src : m_spec.sourceIds) {
                    const PendingEntry& entry = map.value(src);
                    bundle.frames.insert(src, entry.frame);
                    minTs = qMin(minTs, entry.timestampMs);
                }
                bundle.referenceTimestampMs = (minTs == std::numeric_limits<qint64>::max()) ? 0 : minTs;
                m_sequenceBuffers.erase(it);
                return bundle;
            }
        }
        if (rejectReason) {
            if (m_sequenceBuffers.isEmpty()) {
                *rejectReason = QStringLiteral("尚未收到任何源帧");
            } else {
                *rejectReason = QStringLiteral("序号尚未齐备，缺少数据源：%1").arg(missing.join(QStringLiteral(", ")));
            }
        }
        return std::nullopt;
    }

    // TimestampWindow / SoftwareSync
    QStringList missing;
    qint64 minTs = std::numeric_limits<qint64>::max();
    qint64 maxTs = std::numeric_limits<qint64>::min();
    quint64 refSeq = 0;
    for (const QString& src : m_spec.sourceIds) {
        if (!m_latestBySource.contains(src)) {
            missing.append(src);
            continue;
        }
        const PendingEntry& e = m_latestBySource.value(src);
        minTs = qMin(minTs, e.timestampMs);
        maxTs = qMax(maxTs, e.timestampMs);
        refSeq = qMax(refSeq, e.sequenceId);
    }
    if (!missing.isEmpty()) {
        if (rejectReason) {
            *rejectReason = QStringLiteral("同步源未齐备，缺少：%1").arg(missing.join(QStringLiteral(", ")));
        }
        return std::nullopt;
    }
    if (m_spec.mode == TriggerSyncMode::TimestampWindow && (maxTs - minTs) > m_spec.maxSkewMs) {
        if (rejectReason) {
            *rejectReason = QStringLiteral("时间戳偏差 %1 ms 超过容差 %2 ms（拒绝错配混帧）")
                                .arg(maxTs - minTs)
                                .arg(m_spec.maxSkewMs);
        }
        return std::nullopt;
    }

    TriggerFrameBundle bundle;
    bundle.groupId = m_spec.id;
    bundle.sequenceId = refSeq;
    bundle.referenceTimestampMs = minTs;
    for (const QString& src : m_spec.sourceIds) {
        bundle.frames.insert(src, m_latestBySource.value(src).frame);
    }
    m_latestBySource.clear();
    return bundle;
}

void TriggerGroupCoordinator::clear() {
    QMutexLocker locker(&m_mutex);
    m_sequenceBuffers.clear();
    m_latestBySource.clear();
}

} // namespace DeepLux
