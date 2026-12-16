#pragma once

#include "../engine/RunSnapshot.h"
#include "../platform/Platform.h"

#include <QJsonObject>
#include <QMetaType>
#include <QSet>
#include <QString>

namespace DeepLux {

/**
 * @brief 视口显示源绑定模式
 */
enum class ViewportSourceMode {
    FollowSelection, // 跟随当前选中模块
    PinnedNode,      // 固定绑定指定流/节点（或区域）
    FlowOverview     // 流概览模式：共享底图/底云，同屏叠加所有区域结果
};

/**
 * @brief 工作区视口分屏布局预设
 */
enum class ViewportLayoutPreset {
    Single = 1, // 1x1 单视口
    Split2 = 2, // 1x2 双分屏
    Grid4 = 4   // 2x2 四分屏
};

/**
 * @brief 声明式视口投影绑定配置（可随工程持久化）
 */
struct DEEPLUX_API ViewportBinding {
    QString viewportId;
    QString flowId = QStringLiteral("main");
    ViewportSourceMode sourceMode = ViewportSourceMode::FollowSelection;
    QString pinnedNodeId;
    QString pinnedRegionId;
    QSet<SceneLayer> visibleLayers; // 为空表示全部图层可见
    bool desaturateBaseMediaInOverview = true;
    bool shareHeatmapColorScale = true;

    QJsonObject toJson() const;
    static ViewportBinding fromJson(const QJsonObject& json);
};

} // namespace DeepLux

Q_DECLARE_METATYPE(DeepLux::ViewportSourceMode)
Q_DECLARE_METATYPE(DeepLux::ViewportLayoutPreset)
Q_DECLARE_METATYPE(DeepLux::ViewportBinding)
