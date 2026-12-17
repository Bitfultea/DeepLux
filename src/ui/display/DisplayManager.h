#pragma once

#include "../../core/display/ViewportBinding.h"
#include "../../core/model/ImageData.h"

#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QGridLayout;

namespace DeepLux {

struct DisplayData;
class ViewportWidget;
class IDisplayPort;

/**
 * @brief DisplayManager - Manages viewports and routes display data
 *
 * Owned by MainWindow (dependency injection - NOT a singleton).
 * Manages the lifecycle of viewports and routes DisplayData to them.
 *
 * Key responsibilities:
 * - Create/destroy viewports
 * - Route DisplayData to appropriate viewport based on:
 *   1. viewport ID stored in DisplayData
 *   2. preferredViewport() from IDisplayPort
 *   3. Default: first available viewport
 */
class DisplayManager : public QObject {
    Q_OBJECT

public:
    explicit DisplayManager(QObject* parent = nullptr);
    ~DisplayManager() override;

    // Viewport management
    QString createViewport(const QString& title = QString());
    void destroyViewport(const QString& id);
    ViewportWidget* viewport(const QString& id) const;
    QVector<ViewportWidget*> allViewports() const;
    QStringList viewportOrder() const {
        return m_viewportOrder;
    }

    // 持久化分屏与声明式绑定
    void setLayoutPreset(ViewportLayoutPreset preset);
    ViewportLayoutPreset layoutPreset() const {
        return m_layoutPreset;
    }
    void setViewportBinding(const ViewportBinding& binding);
    ViewportBinding viewportBinding(const QString& viewportId) const;
    QList<ViewportBinding> allViewportBindings() const;
    void applyViewportBindings(ViewportLayoutPreset preset, const QList<ViewportBinding>& bindings);

    // 临时单格放大（Phase 3）：再次对同一视口 toggle 或传入空 id 即恢复分屏。
    // 不改动持久化预设（m_layoutPreset / Project::viewportLayout 保持不变）。
    void toggleSoloViewport(const QString& viewportId);
    QString soloViewportId() const {
        return m_soloViewportId;
    }

    // 弹出/归位（Phase 4）：把视口取出网格（调用方负责 reparent 到宿主窗口），
    // 原位放轻量占位卡片；m_viewports/m_bindings 引用保持不变，刷新/叠加/主题无缝继续。
    void popOutViewport(const QString& viewportId);
    void reattachViewport(const QString& viewportId);
    bool isViewportPoppedOut(const QString& viewportId) const;
    QStringList poppedOutViewportIds() const;
    QWidget* placeholderFor(const QString& viewportId) const;

    // Display data routing (delayMs = 0 means display immediately)
    // preserveView：后台/周期刷新保留用户视图；首次显示与显式操作传 false（设计 §7.4）。
    void displayData(const DisplayData& data, int delayMs = 0, bool preserveView = false);
    void displayData(IDisplayPort* source, int delayMs = 0);

    // Connect to a specific viewport（显式路由：视口不存在时告警并丢弃，不回退其它视口）
    void displayToViewport(const DisplayData& data, const QString& viewportId, int delayMs = 0,
                           bool preserveView = false);

    // 直接显示已解码的 QImage（执行线程显示帧的深拷贝，经合并器调度后进入；仅转换一次）。
    void displayImage(const QImage& image, const QString& viewportId, bool preserveView = true,
                      const ImageCoordinateProvenance& provenance = ImageCoordinateProvenance());
    void displayDualData(const QImage& image, const DisplayData& cloudData, int delayMs = 0, bool preserveView = false);
    // 多视口绑定路由（Phase 1）：显式指定目标视口的 2D+3D 双数据投递；视口不存在时告警并丢弃。
    void displayDualDataToViewport(const QImage& image, const DisplayData& cloudData, const QString& viewportId,
                                   int delayMs = 0, bool preserveView = false);

    // Access the central display widget containing all viewports
    QWidget* centralDisplay() const {
        return m_centralWidget;
    }

    // Clear all displays
    void clearAll();

    // Get number of viewports
    int viewportCount() const {
        return m_viewports.size();
    }

    // Apply theme to all viewports
    void applyTheme(bool isDark);

signals:
    void viewportCreated(const QString& viewportId, ViewportWidget* viewport);
    void viewportDestroyed(const QString& viewportId);
    void dataDisplayed(const QString& viewportId);
    void layoutPresetChanged(ViewportLayoutPreset preset);
    void viewportBindingChanged(const ViewportBinding& binding);
    // 临时单格放大状态变化（Phase 3）：参数为当前 solo 视口 id，空 = 已恢复分屏。
    void soloViewportChanged(const QString& viewportId);
    // 弹出/归位（Phase 4）：视口已交给宿主窗口 / 已回到网格 / 占位卡片被点击。
    void viewportPoppedOut(const QString& viewportId, ViewportWidget* viewport);
    void viewportReattached(const QString& viewportId);
    void placeholderReattachClicked(const QString& viewportId);

private:
    QString generateViewportId();
    ViewportWidget* findAvailableViewport(const QString& preferredId) const;
    void relayoutViewports();
    void applyLayoutStretches(QGridLayout& layout, bool soloActive, int maxRow, int maxCol);
    QWidget* createPlaceholder(const QString& viewportId);

    QMap<QString, ViewportWidget*> m_viewports;
    QStringList m_viewportOrder;
    QMap<QString, ViewportBinding> m_bindings;
    ViewportLayoutPreset m_layoutPreset = ViewportLayoutPreset::Single;
    bool m_presetControlled = false;
    QString m_soloViewportId; // 临时单格放大的目标视口；空 = 非 solo 态
    // 弹出状态（Phase 4）：视口 widget 在宿主窗口中，网格里是占位卡片。
    QSet<QString> m_poppedOutViewports;
    QHash<QString, QPointer<QWidget>> m_viewportPlaceholders;
    QWidget* m_centralWidget; // Container widget with QGridLayout
    int m_viewportCounter = 0;
};

} // namespace DeepLux
