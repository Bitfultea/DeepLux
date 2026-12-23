#include "DisplayManager.h"

#include "../../core/display/DisplayData.h"
#include "../../core/display/IDisplayPort.h"
#include "../widgets/ViewportWidget.h"

#include <QDebug>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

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

    // solo 目标被销毁：先清 solo 态再走删除流程，避免悬空引用。
    if (m_soloViewportId == id) {
        m_soloViewportId.clear();
        emit soloViewportChanged(QString());
    }
    // 弹出态被销毁：占位卡片一并移除，避免网格残留孤儿占位。
    if (m_poppedOutViewports.remove(id)) {
        if (QWidget* placeholder = m_viewportPlaceholders.take(id)) {
            placeholder->deleteLater();
        }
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
    const bool clearingSolo = !m_soloViewportId.isEmpty();
    if (clearingSolo) {
        m_soloViewportId.clear();
    }
    const bool changed = (m_layoutPreset != preset);
    m_layoutPreset = preset;
    relayoutViewports();
    if (clearingSolo) {
        emit soloViewportChanged(QString());
    }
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
        const bool clearingSolo = !m_soloViewportId.isEmpty();
        if (clearingSolo) {
            m_soloViewportId.clear();
        }
        const bool changed = (m_layoutPreset != preset);
        m_presetControlled = false;
        m_layoutPreset = preset;
        relayoutViewports();
        if (clearingSolo) {
            emit soloViewportChanged(QString());
        }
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

    // takeAt 把 item 所有权移交给调用方（Qt 文档契约）——必须 delete，否则每个
    // 被换下的 QWidgetItem 泄漏 88B（ASan/LSan 实测：每视口 88B、每轮重排累积）。
    // delete item 不会删除被包裹的 widget（widget 归 m_centralWidget 父子链所有）。
    while (layout->count() > 0) {
        delete layout->takeAt(0);
    }

    // 临时单格放大（Phase 3）：只摆放 solo 视口并占满整个网格；其余格子隐藏。
    const bool soloActive = !m_soloViewportId.isEmpty() && m_viewports.contains(m_soloViewportId);
    // 多于预设窗口数量且仍由调用方显式创建的视图：若处于 Single 预设但手动 createViewport 超过 1 个，
    // 为兼容既有 createViewport() 测试默认全部堆叠可见，除非通过 setLayoutPreset 切换或 Single 只有 1 个。
    const int limit = static_cast<int>(m_layoutPreset);
    int visibleIndex = 0;
    // 实际占用的最大行/列：非预设模式（手动 createViewport 堆叠）可能超出预设行列数，
    // 拉伸必须覆盖全部已用行列，否则尾部行/列拿不到额外空间被等分挤压。
    int maxRow = 0;
    int maxCol = 0;
    // 按预设摆放下一个可见格子（视口或弹出占位卡片），并跟踪实际行列占用。
    auto placeItem = [&](QWidget* item) {
        if (soloActive) {
            layout->addWidget(item, 0, 0);
            return;
        }
        if (m_layoutPreset == ViewportLayoutPreset::Grid4) {
            const int row = visibleIndex / 2;
            const int col = visibleIndex % 2;
            layout->addWidget(item, row, col);
            maxRow = qMax(maxRow, row);
            maxCol = qMax(maxCol, col);
        } else if (m_layoutPreset == ViewportLayoutPreset::Split2) {
            layout->addWidget(item, 0, visibleIndex);
            maxCol = qMax(maxCol, visibleIndex);
        } else if (m_layoutPreset == ViewportLayoutPreset::Split3) {
            // 1+2 非对称三分屏：首格左侧大图跨两行，其余两格在右列上下排列。
            if (visibleIndex == 0) {
                layout->addWidget(item, 0, 0, 2, 1);
                maxRow = qMax(maxRow, 1);
            } else {
                const int row = visibleIndex - 1;
                layout->addWidget(item, row, 1);
                maxRow = qMax(maxRow, row);
                maxCol = qMax(maxCol, 1);
            }
        } else {
            layout->addWidget(item, visibleIndex, 0);
            maxRow = qMax(maxRow, visibleIndex);
        }
        ++visibleIndex;
    };
    for (int i = 0; i < m_viewportOrder.size(); ++i) {
        const QString id = m_viewportOrder.at(i);
        ViewportWidget* vp = m_viewports.value(id, nullptr);
        if (!vp) {
            continue;
        }
        const bool showInGrid = soloActive ? (id == m_soloViewportId) : (m_presetControlled ? (i < limit) : true);
        if (m_poppedOutViewports.contains(id)) {
            // 弹出态（Phase 4）：视口 widget 在宿主窗口中，可见性由宿主管理；
            // 占位卡片接管原网格位置。
            if (!showInGrid) {
                continue;
            }
            if (QWidget* placeholder = m_viewportPlaceholders.value(id).data()) {
                placeItem(placeholder);
            }
            continue;
        }
        vp->setVisible(showInGrid);
        if (!showInGrid) {
            continue;
        }
        placeItem(vp);
    }
    applyLayoutStretches(*layout, soloActive, maxRow, maxCol);
}

// ---------------------------------------------------------------------------
// 弹出独立窗口 / 归位（Phase 4）：网格占位卡片 + 引用保持
// ---------------------------------------------------------------------------

void DisplayManager::popOutViewport(const QString& viewportId) {
    ViewportWidget* viewport = m_viewports.value(viewportId, nullptr);
    if (!viewport || m_poppedOutViewports.contains(viewportId)) {
        return;
    }
    // solo 目标被弹出：清除 solo 态，避免网格无内容可摆。
    if (m_soloViewportId == viewportId) {
        m_soloViewportId.clear();
        emit soloViewportChanged(QString());
    }
    m_poppedOutViewports.insert(viewportId);
    m_viewportPlaceholders.insert(viewportId, QPointer<QWidget>(createPlaceholder(viewportId)));
    relayoutViewports(); // 视口不再进网格；占位卡片接管原位（reparent 由调用方执行）
    emit viewportPoppedOut(viewportId, viewport);
}

void DisplayManager::reattachViewport(const QString& viewportId) {
    if (!m_poppedOutViewports.contains(viewportId)) {
        return;
    }
    m_poppedOutViewports.remove(viewportId);
    if (QWidget* placeholder = m_viewportPlaceholders.take(viewportId)) {
        placeholder->deleteLater();
    }
    // relayout 的 addWidget 把视口 widget 重新挂回中央区网格（含 reparent 回主窗口）。
    relayoutViewports();
    emit viewportReattached(viewportId);
}

bool DisplayManager::isViewportPoppedOut(const QString& viewportId) const {
    return m_poppedOutViewports.contains(viewportId);
}

QStringList DisplayManager::poppedOutViewportIds() const {
    QStringList ids;
    for (const QString& id : m_viewportOrder) {
        if (m_poppedOutViewports.contains(id)) {
            ids.append(id);
        }
    }
    return ids;
}

QWidget* DisplayManager::placeholderFor(const QString& viewportId) const {
    return m_viewportPlaceholders.value(viewportId).data();
}

QWidget* DisplayManager::createPlaceholder(const QString& viewportId) {
    auto* frame = new QFrame();
    frame->setObjectName(QStringLiteral("ViewportPopOutPlaceholder_") + viewportId);
    frame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    frame->setMinimumSize(0, 0);
    auto* layout = new QVBoxLayout(frame);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);
    auto* label = new QLabel(tr("焦点已弹出至独立窗口"), frame);
    label->setObjectName(QStringLiteral("ViewportPopOutPlaceholderLabel"));
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    auto* button = new QPushButton(tr("点击归位"), frame);
    button->setObjectName(QStringLiteral("ViewportPopOutPlaceholderBtn_") + viewportId);
    layout->addStretch();
    layout->addWidget(label);
    layout->addWidget(button, 0, Qt::AlignHCenter);
    layout->addStretch();
    connect(button, &QPushButton::clicked, this, [this, viewportId]() { emit placeholderReattachClicked(viewportId); });
    return frame;
}

void DisplayManager::applyLayoutStretches(QGridLayout& layout, bool soloActive, int maxRow, int maxCol) {
    // 行列拉伸：全部已用行列均分（与无 stretch 时的默认均分等价）；
    // Split3 列宽 3:2（左侧大图占更多宽度）。solo 态只有单格，均分即可。
    for (int r = 0; r <= maxRow; ++r) {
        layout.setRowStretch(r, 1);
    }
    for (int c = 0; c <= maxCol; ++c) {
        layout.setColumnStretch(c, 1);
    }
    if (!soloActive && m_layoutPreset == ViewportLayoutPreset::Split3 && maxCol >= 1) {
        layout.setColumnStretch(0, 3);
        layout.setColumnStretch(1, 2);
    }
}

void DisplayManager::toggleSoloViewport(const QString& viewportId) {
    if (!m_viewports.contains(viewportId)) {
        return;
    }
    // 再次对同一视口 toggle = 恢复分屏；对其它视口 toggle = 切换 solo 目标。
    m_soloViewportId = (m_soloViewportId == viewportId) ? QString() : viewportId;
    relayoutViewports();
    emit soloViewportChanged(m_soloViewportId);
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
    displayDualDataToViewport(image, cloudData, target->viewportId(), delayMs, preserveView);
}

void DisplayManager::displayDualDataToViewport(const QImage& image, const DisplayData& cloudData,
                                               const QString& viewportId, int delayMs, bool preserveView) {
    ViewportWidget* target = m_viewports.value(viewportId, nullptr);
    if (!target) {
        qWarning() << "DisplayManager: Viewport not found for dual image and point cloud:" << viewportId;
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
    } else if (data.pointCloudData()) {
        // 多视口绑定路由（Phase 1）：显式路由补齐点云分支（此前仅 displayData 可投递点云）。
        const auto display = [this, target, data, viewportId, preserveView]() {
            target->displayData(data, preserveView);
            emit dataDisplayed(viewportId);
        };
        if (delayMs > 0) {
            QTimer::singleShot(delayMs, target, display);
        } else {
            display();
        }
    } else {
        qWarning() << "DisplayManager: Unknown data type in displayToViewport, ignored";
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
