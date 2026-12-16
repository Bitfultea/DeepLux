#include "DisplayManager.h"

#include "../../core/display/DisplayData.h"
#include "../../core/display/IDisplayPort.h"
#include "../widgets/ViewportWidget.h"

#include <QDebug>
#include <QGridLayout>
#include <QTimer>

namespace DeepLux {

DisplayManager::DisplayManager(QObject* parent) : QObject(parent), m_centralWidget(new QWidget()) {
    // Central widget uses a grid layout to support 1/2/4 split viewport presets
    auto* layout = new QGridLayout(m_centralWidget);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);
    m_centralWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_centralWidget->setMinimumSize(0, 0);

    // Create default viewport
    createViewport(tr("主视图"));
}

DisplayManager::~DisplayManager() {
    // Delete all viewports
    qDeleteAll(m_viewports);
    m_viewports.clear();

    // Delete central widget
    delete m_centralWidget;
}

QString DisplayManager::createViewport(const QString& title) {
    QString id = generateViewportId();
    QString viewportTitle = title.isEmpty() ? QString("Viewport %1").arg(m_viewportCounter) : title;

    ViewportWidget* viewport = new ViewportWidget(id);
    viewport->setTitle(viewportTitle);
    viewport->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    viewport->setMinimumSize(0, 0);

    // Add to internal map and deterministic order list
    m_viewports[id] = viewport;
    m_viewportOrder.append(id);
    if (!m_bindings.contains(id)) {
        ViewportBinding def;
        def.viewportId = id;
        m_bindings.insert(id, def);
    }

    relayoutViewports();

    emit viewportCreated(id, viewport);
    return id;
}

void DisplayManager::destroyViewport(const QString& id) {
    if (!m_viewports.contains(id)) {
        return;
    }

    ViewportWidget* viewport = m_viewports.take(id);
    m_viewportOrder.removeAll(id);
    m_bindings.remove(id);

    // Remove from layout
    if (QGridLayout* layout = qobject_cast<QGridLayout*>(m_centralWidget->layout())) {
        layout->removeWidget(viewport);
    }

    // Delete viewport
    delete viewport;
    relayoutViewports();

    emit viewportDestroyed(id);
}

void DisplayManager::setLayoutPreset(ViewportLayoutPreset preset) {
    m_presetControlled = true;
    const int targetCount = static_cast<int>(preset);
    while (m_viewportOrder.size() < targetCount) {
        createViewport(QStringLiteral("视图 %1").arg(m_viewportOrder.size() + 1));
    }
    const bool changed = (m_layoutPreset != preset);
    m_layoutPreset = preset;
    relayoutViewports();
    if (changed) {
        emit layoutPresetChanged(preset);
    }
}

void DisplayManager::setViewportBinding(const ViewportBinding& binding) {
    if (binding.viewportId.isEmpty()) {
        return;
    }
    m_bindings.insert(binding.viewportId, binding);
    emit viewportBindingChanged(binding);
}

ViewportBinding DisplayManager::viewportBinding(const QString& viewportId) const {
    if (m_bindings.contains(viewportId)) {
        return m_bindings.value(viewportId);
    }
    ViewportBinding def;
    def.viewportId = viewportId;
    return def;
}

QList<ViewportBinding> DisplayManager::allViewportBindings() const {
    QList<ViewportBinding> list;
    list.reserve(m_viewportOrder.size());
    for (const QString& id : m_viewportOrder) {
        list.append(viewportBinding(id));
    }
    return list;
}

void DisplayManager::applyViewportBindings(ViewportLayoutPreset preset, const QList<ViewportBinding>& bindings) {
    for (const ViewportBinding& b : bindings) {
        if (b.viewportId.isEmpty()) {
            continue;
        }
        while (!m_viewports.contains(b.viewportId) && m_viewportOrder.size() < 4) {
            createViewport(QStringLiteral("视图 %1").arg(m_viewportOrder.size() + 1));
        }
        m_bindings.insert(b.viewportId, b);
        emit viewportBindingChanged(b);
    }
    if (preset == ViewportLayoutPreset::Single && bindings.isEmpty() && m_viewportOrder.size() <= 1) {
        const bool changed = (m_layoutPreset != preset);
        m_presetControlled = false;
        m_layoutPreset = preset;
        relayoutViewports();
        if (changed) {
            emit layoutPresetChanged(preset);
        }
        return;
    }
    setLayoutPreset(preset);
}

void DisplayManager::relayoutViewports() {
    auto* layout = qobject_cast<QGridLayout*>(m_centralWidget->layout());
    if (!layout) {
        return;
    }

    while (layout->count() > 0) {
        layout->takeAt(0);
    }

    // 多于预设窗口数量且仍由调用方显式创建的视图：若处于 Single 预设但手动 createViewport 超过 1 个，
    // 为兼容既有 createViewport() 测试默认全部堆叠可见，除非通过 setLayoutPreset 切换或 Single 只有 1 个。
    const int limit = static_cast<int>(m_layoutPreset);
    int visibleIndex = 0;
    for (int i = 0; i < m_viewportOrder.size(); ++i) {
        ViewportWidget* vp = m_viewports.value(m_viewportOrder.at(i), nullptr);
        if (!vp) {
            continue;
        }
        const bool showInGrid = m_presetControlled ? (i < limit) : true;
        vp->setVisible(showInGrid);
        if (!showInGrid) {
            continue;
        }
        if (m_layoutPreset == ViewportLayoutPreset::Grid4) {
            layout->addWidget(vp, visibleIndex / 2, visibleIndex % 2);
        } else if (m_layoutPreset == ViewportLayoutPreset::Split2) {
            layout->addWidget(vp, 0, visibleIndex);
        } else {
            layout->addWidget(vp, visibleIndex, 0);
        }
        ++visibleIndex;
    }
}

ViewportWidget* DisplayManager::viewport(const QString& id) const {
    return m_viewports.value(id, nullptr);
}

QVector<ViewportWidget*> DisplayManager::allViewports() const {
    return m_viewports.values().toVector();
}

void DisplayManager::displayData(const DisplayData& data, int delayMs, bool preserveView) {
    QString targetId = data.viewportId();
    qDebug() << "[DM::displayData] targetId=" << targetId << "viewports=" << m_viewports.size();

    ViewportWidget* target = findAvailableViewport(targetId);
    if (!target) {
        qWarning() << "DisplayManager: No available viewport for display data";
        return;
    }
    qDebug() << "[DM::displayData] found viewport:" << target->viewportId();

    // Display the data (with optional delay)
    if (data.imageData()) {
        const auto display = [this, target, data, preserveView]() {
            target->displayData(data, preserveView);
            emit dataDisplayed(target->viewportId());
        };
        if (delayMs > 0) {
            QTimer::singleShot(delayMs, target, display);
        } else {
            display();
        }
    } else if (data.pointCloudData()) {
        qDebug() << "[DisplayManager] Routing PointCloudData to ViewportWidget, points="
                 << data.pointCloudData()->size();
        target->displayData(data);
        emit dataDisplayed(target->viewportId());
    } else {
        qWarning() << "[DisplayManager] Unknown data type, ignored";
    }
}

void DisplayManager::displayImage(const QImage& image, const QString& viewportId, bool preserveView,
                                  const ImageCoordinateProvenance& provenance) {
    ViewportWidget* target = findAvailableViewport(viewportId);
    if (!target) {
        qWarning() << "DisplayManager: No available viewport for image";
        return;
    }
    target->displayImage(image, preserveView, provenance);
    emit dataDisplayed(target->viewportId());
}

void DisplayManager::displayDualData(const QImage& image, const DisplayData& cloudData, int delayMs,
                                     bool preserveView) {
    ViewportWidget* target = findAvailableViewport(cloudData.viewportId());
    if (!target) {
        qWarning() << "DisplayManager: No available viewport for dual image and point cloud";
        return;
    }
    const auto display = [this, target, image, cloudData, preserveView]() {
        target->setDualData(image, cloudData, ViewportWidget::DisplayMode::Auto3D, preserveView);
        emit dataDisplayed(target->viewportId());
    };
    if (delayMs > 0)
        QTimer::singleShot(delayMs, target, display);
    else
        display();
}

void DisplayManager::displayData(IDisplayPort* source, int delayMs) {
    if (!source || !source->hasDisplayOutput()) {
        return;
    }

    DisplayData data = source->getDisplayData();

    // Check if source has its own delay in metadata
    int sourceDelay = data.metadata().value("delay").toInt();
    if (sourceDelay > 0) {
        delayMs = sourceDelay;
    }

    QString preferredId = source->preferredViewport();

    if (!preferredId.isEmpty() && m_viewports.contains(preferredId)) {
        displayToViewport(data, preferredId, delayMs);
    } else {
        displayData(data, delayMs);
    }
}

void DisplayManager::displayToViewport(const DisplayData& data, const QString& viewportId, int delayMs,
                                       bool preserveView) {
    ViewportWidget* target = m_viewports.value(viewportId, nullptr);
    if (!target) {
        qWarning() << "DisplayManager: Viewport not found:" << viewportId;
        return;
    }

    if (data.imageData()) {
        const auto display = [this, target, data, viewportId, preserveView]() {
            target->displayData(data, preserveView);
            emit dataDisplayed(viewportId);
        };
        if (delayMs > 0) {
            QTimer::singleShot(delayMs, target, display);
        } else {
            display();
        }
    }
}

void DisplayManager::clearAll() {
    for (ViewportWidget* viewport : m_viewports) {
        viewport->clearDisplay();
    }
}

QString DisplayManager::generateViewportId() {
    return QString("viewport_%1").arg(++m_viewportCounter);
}

ViewportWidget* DisplayManager::findAvailableViewport(const QString& preferredId) const {
    // If preferred ID exists, use it
    if (!preferredId.isEmpty() && m_viewports.contains(preferredId)) {
        return m_viewports[preferredId];
    }

    // Otherwise, return first available in creation order
    for (const QString& id : m_viewportOrder) {
        if (ViewportWidget* vp = m_viewports.value(id, nullptr)) {
            return vp;
        }
    }
    if (!m_viewports.isEmpty()) {
        return m_viewports.values().first();
    }

    return nullptr;
}

void DisplayManager::applyTheme(bool isDark) {
    for (ViewportWidget* viewport : m_viewports) {
        if (viewport) {
            viewport->applyTheme(isDark);
        }
    }
}

} // namespace DeepLux
