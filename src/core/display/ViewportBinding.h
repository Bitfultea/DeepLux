#pragma once

#include "../engine/RunSnapshot.h"
#include "../platform/Platform.h"

#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QPair>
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
 * @brief 视口来源菜单条目（Phase 2）
 *
 * ViewportWidget 的「固定模块/区域」动态菜单由 MainWindow 按当前工程提供：
 * 每个模块实例一条；多区域模块（如 CropImage 的 regionSpecs）附带区域子项。
 */
struct DEEPLUX_API ViewportSourceEntry {
    QString nodeId;                         // 模块实例 ID
    QString nodeLabel;                      // 模块显示名（空则回退 nodeId）
    QList<QPair<QString, QString>> regions; // (regionId, regionLabel)；空 = 无动态区域
};

/**
 * @brief 工作区视口分屏布局预设
 */
enum class ViewportLayoutPreset {
    Single = 1, // 1x1 单视口
    Split2 = 2, // 1x2 双分屏
    Split3 = 3, // 1+2 非对称三分屏：左侧大图跨两行 + 右侧上下两小图（列宽 3:2）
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
