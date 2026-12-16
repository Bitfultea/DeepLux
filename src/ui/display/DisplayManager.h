#pragma once

#include "../../core/display/ViewportBinding.h"
#include "../../core/model/ImageData.h"

#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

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

    // Display data routing (delayMs = 0 means display immediately)
    // preserveView：后台/周期刷新保留用户视图；首次显示与显式操作传 false（设计 §7.4）。
    void displayData(const DisplayData& data, int delayMs = 0, bool preserveView = false);
    void displayData(IDisplayPort* source, int delayMs = 0);

    // Connect to a specific viewport
    void displayToViewport(const DisplayData& data, const QString& viewportId, int delayMs = 0,
                           bool preserveView = false);

    // 直接显示已解码的 QImage（执行线程显示帧的深拷贝，经合并器调度后进入；仅转换一次）。
    void displayImage(const QImage& image, const QString& viewportId, bool preserveView = true,
                      const ImageCoordinateProvenance& provenance = ImageCoordinateProvenance());
    void displayDualData(const QImage& image, const DisplayData& cloudData, int delayMs = 0, bool preserveView = false);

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

private:
    QString generateViewportId();
    ViewportWidget* findAvailableViewport(const QString& preferredId) const;
    void relayoutViewports();

    QMap<QString, ViewportWidget*> m_viewports;
    QStringList m_viewportOrder;
    QMap<QString, ViewportBinding> m_bindings;
    ViewportLayoutPreset m_layoutPreset = ViewportLayoutPreset::Single;
    bool m_presetControlled = false;
    QWidget* m_centralWidget; // Container widget with QGridLayout
    int m_viewportCounter = 0;
};

} // namespace DeepLux
