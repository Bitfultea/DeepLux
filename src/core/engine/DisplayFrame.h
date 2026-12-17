#pragma once

#include "RunSnapshot.h"
#include "model/ImageData.h"
#include "platform/Platform.h"

#include <QImage>
#include <QMap>
#include <QMetaType>
#include <QString>
#include <QVariantMap>

namespace DeepLux {

/**
 * @brief 执行线程发布的显示帧快照（后台执行设计 §7.1）
 *
 * - `jobId`：FlowExecutionService 的 job 代号（单调递增，跨 Cycle 轮稳定）；无 Service job 时为 0。
 * - `runId`：RunEngine 每轮唯一的 runId（Cycle 每轮不同）。
 * - `frameId`：该 run 内的帧序号（不复用全局 frameId 作为唯一键）。
 * - `moduleId`：产生该图像的模块运行名。
 * - `image`：执行线程内完成深拷贝的 QImage，脱离工作线程的共享缓冲。
 * - `moduleDataSnapshot`：该轮各模块 allData() 的不可变副本（不含大图）；仅 run 结束时填充。
 * - `viewportId`：目标视口（当前实现仅主视口 "main"）。
 */
struct DEEPLUX_API DisplayFrame {
    QString flowId = QStringLiteral("main");
    quint64 jobId = 0;
    QString runId;
    quint64 frameId = 0;
    QString moduleId;
    QString viewportId;
    int delayMs = 0;
    QImage image;
    ImageCoordinateProvenance coordinateProvenance;
    QMap<QString, QVariantMap> moduleDataSnapshot;
    RunSnapshot runSnapshot;

    bool hasImage() const {
        return !image.isNull();
    }
    // 中间帧只带图像；带快照的帧（run 结束帧）才允许绘制测量叠加（设计 §7.3）。
    bool hasSnapshot() const {
        return !moduleDataSnapshot.isEmpty() || !runSnapshot.isEmpty();
    }
    // 帧身份是否匹配给定 (jobId, runId)：旧 job/旧轮的迟到帧必须丢弃（设计 §7.3）。
    bool matchesIdentity(quint64 expectedJobId, const QString& expectedRunId) const {
        return jobId == expectedJobId && runId == expectedRunId;
    }
};

/**
 * @brief 按模块（或模块::区域）索引的可展示媒体记录（多视口绑定路由）
 *
 * 执行线程在模块成功结束时写入：media 为引用计数共享缓冲的 ImageData 拷贝
 * （与 m_moduleOutputs 同一保证级别——模块输出后缓冲不再被原地修改），
 * 并携带 (jobId, runId, frameId) 身份戳。UI 线程在轮末按视口绑定
 * （FollowSelection / PinnedNode / FlowOverview）取用并渲染时转 QImage；
 * 身份失配的旧轮条目一律丢弃，避免"旧图配新叠加"。
 *
 * 键格式见 RunEngine::displayMediaKey()：主输出为 moduleId，
 * CropImage 等多区域模块的 region:* 端口输出为 "moduleId::regionId"。
 */
struct DEEPLUX_API DisplayMediaEntry {
    ImageData media;
    ImageCoordinateProvenance coordinateProvenance;
    quint64 jobId = 0;
    QString runId;
    quint64 frameId = 0;

    bool hasImage() const {
        return media.isValid();
    }
    bool matchesIdentity(quint64 expectedJobId, const QString& expectedRunId) const {
        return jobId == expectedJobId && runId == expectedRunId;
    }
};

} // namespace DeepLux

Q_DECLARE_METATYPE(DeepLux::DisplayFrame)
Q_DECLARE_METATYPE(DeepLux::DisplayMediaEntry)
