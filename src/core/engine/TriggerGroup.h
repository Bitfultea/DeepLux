#pragma once

#include "../model/ImageData.h"
#include "../platform/Platform.h"

#include <QJsonObject>
#include <QMap>
#include <QMetaType>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <optional>

namespace DeepLux {

/**
 * @brief 多输入源同步模式
 */
enum class TriggerSyncMode {
    DatasetIndexPair, // 离线数据集/软序号按同一 sequenceId 精确配对
    TimestampWindow,  // 在 maxSkewMs 窗口内按到达最新帧对齐
    SoftwareSync      // 软触发同轮全源齐备校验
};

/**
 * @brief 多源同步组配置（可持久化）
 */
struct DEEPLUX_API TriggerGroupSpec {
    QString id;
    QString name;
    QStringList sourceIds;
    TriggerSyncMode mode = TriggerSyncMode::DatasetIndexPair;
    qint64 maxSkewMs = 50;

    QJsonObject toJson() const;
    static TriggerGroupSpec fromJson(const QJsonObject& json);
};

/**
 * @brief 同步交付的多源帧包
 */
struct DEEPLUX_API TriggerFrameBundle {
    QString groupId;
    quint64 sequenceId = 0;
    qint64 referenceTimestampMs = 0;
    QMap<QString, ImageData> frames;
};

/**
 * @brief 多输入源同步协调器
 *
 * 禁止高低速源或离线双目录跨序号/超时间窗错配混帧；必须按同步组声明规则
 * 齐帧后才一次性交付 TriggerFrameBundle。
 */
class DEEPLUX_API TriggerGroupCoordinator {
public:
    TriggerGroupCoordinator() = default;
    explicit TriggerGroupCoordinator(const TriggerGroupSpec& spec);

    void configure(const TriggerGroupSpec& spec);
    TriggerGroupSpec spec() const;

    bool pushFrame(const QString& sourceId, quint64 sequenceId, qint64 timestampMs, const ImageData& frame,
                   QString* error = nullptr);
    std::optional<TriggerFrameBundle> tryTakeReadyBundle(QString* rejectReason = nullptr);
    void clear();

private:
    struct PendingEntry {
        quint64 sequenceId = 0;
        qint64 timestampMs = 0;
        ImageData frame;
    };

    TriggerGroupSpec m_spec;
    mutable QMutex m_mutex;
    QMap<quint64, QMap<QString, PendingEntry>> m_sequenceBuffers;
    QMap<QString, PendingEntry> m_latestBySource;
};

} // namespace DeepLux

Q_DECLARE_METATYPE(DeepLux::TriggerSyncMode)
Q_DECLARE_METATYPE(DeepLux::TriggerGroupSpec)
Q_DECLARE_METATYPE(DeepLux::TriggerFrameBundle)
