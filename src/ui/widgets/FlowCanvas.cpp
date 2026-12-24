#include "FlowCanvas.h"

#include "PluginDragPayload.h"
#include "core/common/ModuleIconProvider.h"
#include "core/engine/RunEngine.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"

#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QDebug>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QGraphicsSceneHoverEvent>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsTextItem>
#include <QHBoxLayout>
#include <QHash>
#include <QMenu>
#include <QMetaMethod>
#include <QMimeData>
#include <QPainter>
#include <QPainterPathStroker>
#include <QPolygonF>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QToolButton>
#include <QToolTip>
#include <QWheelEvent>
#include <cmath>
#include <limits>

namespace DeepLux {
namespace {

QColor connectionColor(const QGraphicsScene* scene, int alpha = 255) {
    QColor color = scene && scene->backgroundBrush().color().lightness() <= 128 ? QColor("#94A3B8") : QColor("#64748B");
    color.setAlpha(alpha);
    return color;
}

QPainterPath connectionPath(const QPointF& start, const QPointF& end) {
    QPainterPath path(start);
    const qreal dx = end.x() - start.x();
    const qreal dy = end.y() - start.y();
    if (qAbs(dy) >= qAbs(dx)) {
        const qreal offset = qMax<qreal>(32.0, qAbs(dy) / 2.0);
        const qreal direction = dy >= 0.0 ? 1.0 : -1.0;
        path.cubicTo(start.x(), start.y() + direction * offset, end.x(), end.y() - direction * offset, end.x(),
                     end.y());
    } else {
        const qreal offset = qMax<qreal>(32.0, qAbs(dx) / 2.0);
        const qreal direction = dx >= 0.0 ? 1.0 : -1.0;
        path.cubicTo(start.x() + direction * offset, start.y(), end.x() - direction * offset, end.y(), end.x(),
                     end.y());
    }
    return path;
}

bool horizontallyOverlaps(const FlowNodeItem* first, const FlowNodeItem* second) {
    if (!first || !second)
        return false;
    // 用已保存的手工 X 与节点真实宽度判断同 rank 是否水平重叠。
    const qreal firstX = first->pos().x();
    const qreal secondX = second->pos().x();
    const qreal firstWidth = first->sceneBoundingRect().width();
    const qreal secondWidth = second->sceneBoundingRect().width();
    return firstX < secondX + secondWidth && secondX < firstX + firstWidth;
}

void drawConnectionArrow(QPainter* painter, const QPainterPath& path, const QColor& color) {
    if (!painter || path.isEmpty()) {
        return;
    }
    const QPointF tip = path.pointAtPercent(0.56);
    const QPointF tail = path.pointAtPercent(0.44);
    const qreal angle = std::atan2(tip.y() - tail.y(), tip.x() - tail.x());
    const qreal size = 8.0;
    QPolygonF arrow;
    arrow << tip << tip - QPointF(std::cos(angle - 0.55) * size, std::sin(angle - 0.55) * size)
          << tip - QPointF(std::cos(angle + 0.55) * size, std::sin(angle + 0.55) * size);
    painter->setPen(Qt::NoPen);
    painter->setBrush(color);
    painter->drawPolygon(arrow);
}

/// B5.1：用规范键判断一条画布连线是否属于当前计划的循环回边。
bool isLoopBackConnection(const QSet<QString>& loopBackKeys, const FlowConnectionItem* item) {
    if (!item || loopBackKeys.isEmpty())
        return false;
    ModuleConnection connection;
    connection.fromModuleId = item->fromNodeId();
    connection.toModuleId = item->toNodeId();
    connection.fromPort = item->fromPortId();
    connection.toPort = item->toPortId();
    return loopBackKeys.contains(FlowCanvas::connectionKey(connection));
}

} // namespace

bool FlowCanvas::quantizeNodePosition(const QPointF& position, QPoint* quantized) {
    if (!quantized)
        return false;
    const double intMin = static_cast<double>(std::numeric_limits<qint32>::min());
    const double intMax = static_cast<double>(std::numeric_limits<qint32>::max());
    if (!std::isfinite(position.x()) || !std::isfinite(position.y()) || position.x() < intMin ||
        position.x() > intMax || position.y() < intMin || position.y() > intMax)
        return false;
    const qint64 x = static_cast<qint64>(std::floor(position.x() + 0.5));
    const qint64 y = static_cast<qint64>(std::floor(position.y() + 0.5));
    if (x < std::numeric_limits<qint32>::min() || x > std::numeric_limits<qint32>::max() ||
        y < std::numeric_limits<qint32>::min() || y > std::numeric_limits<qint32>::max())
        return false;
    *quantized = QPoint(static_cast<int>(x), static_cast<int>(y));
    return true;
}

// ========== FlowCanvas ==========

FlowCanvas::FlowCanvas(QWidget* parent) : QGraphicsView(parent), m_scene(new QGraphicsScene(this)) {
    setScene(m_scene);
    setRenderHint(QPainter::Antialiasing);
    setDragMode(QGraphicsView::RubberBandDrag);
    setAcceptDrops(true);

    QPalette pal = viewport()->palette();
    bool isDark = pal.color(QPalette::Window).lightness() <= 128;
    m_isDarkTheme = isDark;
    const QColor background = isDark ? QColor("#1e1e1e") : QColor("#f5f5f5");
    setBackgroundBrush(background);
    m_scene->setBackgroundBrush(background);

    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    setResizeAnchor(QGraphicsView::AnchorViewCenter);

    m_overlayToolbar = new QWidget(viewport());
    m_overlayToolbar->setObjectName(QStringLiteral("FlowCanvasOverlayToolbar"));
    m_overlayToolbar->setAttribute(Qt::WA_StyledBackground, true);
    auto* tbLayout = new QHBoxLayout(m_overlayToolbar);
    tbLayout->setContentsMargins(4, 3, 4, 3);
    tbLayout->setSpacing(4);

    m_fitViewBtn = new QToolButton(m_overlayToolbar);
    m_fitViewBtn->setObjectName(QStringLiteral("FlowCanvasFitViewBtn"));
    m_fitViewBtn->setText(tr("适应"));
    m_fitViewBtn->setToolTip(tr("缩放并居中显示全部流程节点"));
    m_fitViewBtn->setAutoRaise(true);
    connect(m_fitViewBtn, &QToolButton::clicked, this, &FlowCanvas::fitCanvasToView);

    m_expandBtn = new QToolButton(m_overlayToolbar);
    m_expandBtn->setObjectName(QStringLiteral("FlowCanvasExpandBtn"));
    m_expandBtn->setCheckable(true);
    m_expandBtn->setText(tr("展开画布"));
    m_expandBtn->setToolTip(tr("加宽/还原流程画布编辑区域"));
    m_expandBtn->setAutoRaise(true);
    connect(m_expandBtn, &QToolButton::toggled, this, [this](bool checked) {
        m_canvasExpanded = checked;
        if (m_expandBtn) {
            m_expandBtn->setText(checked ? tr("收起画布") : tr("展开画布"));
        }
        emit expandToggled(checked);
    });

    // 弹出独立窗口（Phase 4）：与「适应」「展开画布」并列；文案随弹出状态切换。
    m_popOutBtn = new QToolButton(m_overlayToolbar);
    m_popOutBtn->setObjectName(QStringLiteral("FlowCanvasPopOutBtn"));
    m_popOutBtn->setText(tr("独立窗口"));
    m_popOutBtn->setToolTip(tr("把流程画布弹出为独立窗口（可拖到副显示器）"));
    m_popOutBtn->setAutoRaise(true);
    connect(m_popOutBtn, &QToolButton::clicked, this, &FlowCanvas::popOutClicked);

    tbLayout->addWidget(m_fitViewBtn);
    tbLayout->addWidget(m_expandBtn);
    tbLayout->addWidget(m_popOutBtn);
    m_overlayToolbar->adjustSize();
    applyTheme(isDark);
    repositionOverlayToolbar();
}

FlowCanvas::~FlowCanvas() {
    clearConnections();
    clearNodes();
}

void FlowCanvas::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    const QColor background = isDark ? QColor("#1e1e1e") : QColor("#f5f5f5");
    setBackgroundBrush(background);
    m_scene->setBackgroundBrush(background);
    if (m_overlayToolbar) {
        const QString bg =
            isDark ? QStringLiteral("rgba(30, 41, 59, 220)") : QStringLiteral("rgba(255, 255, 255, 232)");
        const QString border = isDark ? QStringLiteral("#475569") : QStringLiteral("#CBD5E1");
        const QString fg = isDark ? QStringLiteral("#E2E8F0") : QStringLiteral("#1E293B");
        const QString hoverBg = isDark ? QStringLiteral("#334155") : QStringLiteral("#E2E8F0");
        const QString checkedBg = isDark ? QStringLiteral("#1D4ED8") : QStringLiteral("#DBEAFE");
        m_overlayToolbar->setStyleSheet(
            QStringLiteral(
                "QWidget#FlowCanvasOverlayToolbar { background: %1; border: 1px solid %2; border-radius: 6px; }"
                "QToolButton { color: %3; background: transparent; border: none; border-radius: 4px; "
                "padding: 2px 6px; font-size: 11px; }"
                "QToolButton:hover { background: %4; }"
                "QToolButton:checked { background: %5; font-weight: 600; }")
                .arg(bg, border, fg, hoverBg, checkedBg));
    }
    viewport()->update();
}

void FlowCanvas::repositionOverlayToolbar() {
    if (!m_overlayToolbar || !viewport()) {
        return;
    }
    m_overlayToolbar->adjustSize();
    const int margin = 8;
    const int x = qMax(margin, viewport()->width() - m_overlayToolbar->width() - margin);
    m_overlayToolbar->move(x, margin);
    m_overlayToolbar->raise();
}

void FlowCanvas::fitCanvasToView() {
    if (m_nodes.isEmpty()) {
        resetTransform();
        return;
    }
    QRectF bounds;
    for (FlowNodeItem* item : m_nodes) {
        if (item) {
            bounds = bounds.isNull() ? item->sceneBoundingRect() : bounds.united(item->sceneBoundingRect());
        }
    }
    if (bounds.isNull()) {
        resetTransform();
        return;
    }
    resetTransform();
    fitInView(bounds.adjusted(-40, -40, 40, 40), Qt::KeepAspectRatio);
    const qreal currentScale = transform().m11();
    if (currentScale > 1.25) {
        const qreal fix = 1.0 / currentScale;
        scale(fix, fix);
    }
}

void FlowCanvas::setCanvasExpanded(bool expanded) {
    if (m_canvasExpanded == expanded) {
        return;
    }
    m_canvasExpanded = expanded;
    if (m_expandBtn) {
        const QSignalBlocker blocker(m_expandBtn);
        m_expandBtn->setChecked(expanded);
        m_expandBtn->setText(expanded ? tr("收起画布") : tr("展开画布"));
    }
}

void FlowCanvas::setPopOutActive(bool active) {
    if (!m_popOutBtn) {
        return;
    }
    m_popOutBtn->setText(active ? tr("归位") : tr("独立窗口"));
    m_popOutBtn->setToolTip(active ? tr("把流程画布归位回主窗口") : tr("把流程画布弹出为独立窗口（可拖到副显示器）"));
}

void FlowCanvas::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    repositionOverlayToolbar();
}

void FlowCanvas::wheelEvent(QWheelEvent* event) {
    if (event->modifiers() & Qt::ControlModifier) {
        const int delta = event->angleDelta().y();
        if (delta != 0) {
            const qreal step = delta > 0 ? 1.12 : (1.0 / 1.12);
            const qreal nextScale = transform().m11() * step;
            if (nextScale >= 0.35 && nextScale <= 2.2) {
                scale(step, step);
            }
        }
        event->accept();
        return;
    }
    QGraphicsView::wheelEvent(event);
}

bool FlowCanvas::portsCompatible(const PortSpec& fromPort, const PortSpec& toPort) {
    if (fromPort.control != toPort.control)
        return false;
    // 与引擎/Agent 共用连接级类型兼容（Image2D~HeightMap2D 互为兼容，Any 通配，其余精确匹配）。
    return dataTypesCompatible(fromPort.type, toPort.type);
}

bool FlowCanvas::dataEdgeWouldCreateCycle(const QList<ModuleConnection>& connections, const QString& fromId,
                                          const QString& toId) {
    if (fromId == toId)
        return true; // 自环
    // 从 toId 沿现有「数据边」出发看能否到达 fromId；能到达则新增 from→to 会闭合数据环。
    // 控制边（含合法循环回边）不参与数据环判定，避免误拒合法替换。
    QSet<QString> visited;
    QList<QString> stack;
    stack.append(toId);
    while (!stack.isEmpty()) {
        const QString cur = stack.takeLast();
        if (cur == fromId)
            return true;
        if (visited.contains(cur))
            continue;
        visited.insert(cur);
        for (const ModuleConnection& c : connections) {
            if (c.edgeType == QLatin1String("control"))
                continue;
            if (c.fromModuleId == cur)
                stack.append(c.toModuleId);
        }
    }
    return false;
}

QString FlowCanvas::connectionKey(const ModuleConnection& connection) {
    // 规范键：与 FlowGraphAnalyzer.cpp / RunEngine.cpp 生成 FlowOrderPlan::loopBackEdges
    // 的规则逐字节一致（字段顺序 from → to → fromPort → toPort）。
    return connection.fromModuleId + QLatin1Char('\x1f') + connection.toModuleId + QLatin1Char('\x1f') +
           connection.fromPort + QLatin1Char('\x1f') + connection.toPort;
}

QString FlowCanvas::connectionKey(const QString& fromId, const QString& fromPort, const QString& toId,
                                  const QString& toPort) {
    // 4 元组形式只做转发，保证画布去重与回边判定共用唯一一条拼接规则。
    ModuleConnection connection;
    connection.fromModuleId = fromId;
    connection.toModuleId = toId;
    connection.fromPort = fromPort;
    connection.toPort = toPort;
    return connectionKey(connection);
}

QString FlowCanvas::addNode(const QString& moduleId, const QString& name, const QPointF& pos,
                            const QString& instanceId) {
    QString nodeId = instanceId.isEmpty() ? QString("node_%1").arg(++m_nodeCounter) : instanceId;
    if (m_nodes.contains(nodeId)) {
        return nodeId;
    }

    FlowNodeItem* item = new FlowNodeItem(nodeId, name, moduleId);
    m_scene->addItem(item);
    item->setPos(pos);
    m_nodes[nodeId] = item;

    // 从 PluginManager 加载端口声明
    PluginInfo info = PluginManager::instance().pluginInfo(moduleId);
    if (!info.id.isEmpty()) {
        item->setPortSpecs(info.inputPorts, info.outputPorts);
    }

    if (!m_loadingProject) {
        Project* project = ProjectManager::instance().currentProject();
        if (project && !project->findModule(nodeId)) {
            ModuleInstance inst;
            inst.id = nodeId;
            inst.moduleId = moduleId;
            inst.name = name;
            inst.posX = static_cast<int>(pos.x());
            inst.posY = static_cast<int>(pos.y());
            project->addModule(inst);
        }
    }

    emit nodeAdded(nodeId);
    return nodeId;
}

void FlowCanvas::removeNode(const QString& nodeId) {
    if (!m_nodes.contains(nodeId)) {
        return;
    }

    FlowNodeItem* item = m_nodes.take(nodeId);

    removeConnectionsForNode(nodeId);

    m_scene->removeItem(item);
    delete item;

    if (!m_loadingProject) {
        Project* project = ProjectManager::instance().currentProject();
        if (project) {
            project->removeModule(nodeId);
        }
    }

    emit nodeRemoved(nodeId);
}

void FlowCanvas::removeConnectionsForNode(const QString& nodeId) {
    struct RemovedEdge {
        QString fromId;
        QString toId;
    };
    QList<RemovedEdge> removed;
    QSet<QString> survivors;

    for (int i = m_connections.size() - 1; i >= 0; i--) {
        FlowConnectionItem* conn = m_connections[i];
        if (conn->fromNodeId() == nodeId || conn->toNodeId() == nodeId) {
            const QString fromId = conn->fromNodeId();
            const QString toId = conn->toNodeId();
            m_connectionKeys.remove(connectionKey(fromId, conn->fromPortId(), toId, conn->toPortId()));
            m_scene->removeItem(conn);
            m_connections.removeAt(i);
            delete conn;
            removed.append({fromId, toId});
            const QString survivorId = (fromId == nodeId) ? toId : fromId;
            if (!survivorId.isEmpty() && survivorId != nodeId)
                survivors.insert(survivorId);
        }
    }

    // 删除节点导致其连线被清时，存活的另一端若有“已连接 secondary”会重新收起，
    // 统一刷新其尺寸与连线端点，避免空白高度、命中区错位或残留锚点。
    for (const QString& survivorId : survivors) {
        if (FlowNodeItem* survivor = m_nodes.value(survivorId)) {
            survivor->refreshAfterConnectionChange();
            updateConnectionsForNode(survivorId);
        }
    }

    if (!m_loadingProject) {
        Project* project = ProjectManager::instance().currentProject();
        for (const RemovedEdge& edge : removed) {
            if (project) {
                project->removeConnection(edge.fromId, edge.toId);
            }
            emit connectionRemoved(edge.fromId, edge.toId);
        }
    }
}

void FlowCanvas::clearNodes() {
    clearConnections();

    for (auto* item : m_nodes) {
        m_scene->removeItem(item);
        delete item;
    }
    m_nodes.clear();
}

void FlowCanvas::addConnection(const QString& fromNodeId, const QString& fromPortId, const QString& toNodeId,
                               const QString& toPortId, const QString& edgeType) {
    if (!m_nodes.contains(fromNodeId) || !m_nodes.contains(toNodeId)) {
        return;
    }

    // 按完整 4 元组去重（O(1) 哈希查找，允许同节点对不同端口的多连接）
    const QString key = connectionKey(fromNodeId, fromPortId, toNodeId, toPortId);
    if (m_connectionKeys.contains(key)) {
        return;
    }

    FlowNodeItem* fromItem = m_nodes[fromNodeId];
    FlowNodeItem* toItem = m_nodes[toNodeId];

    FlowConnectionItem* conn = new FlowConnectionItem(fromItem, fromPortId, toItem, toPortId, edgeType);
    m_scene->addItem(conn);
    m_connections.append(conn);
    m_connectionKeys.insert(key);
    // B5.1：计划应用后新增的连线也要继承同一份回边视觉，避免 loadFromProject 重建后丢失标记。
    conn->setLoopBackEdge(isLoopBackConnection(m_loopBackEdgeKeys, conn));

    // loadFromProject 批量建边结束后再统一重算端口几何与路径，避免 O(E^2)
    if (!m_loadingProject) {
        fromItem->refreshAfterConnectionChange();
        toItem->refreshAfterConnectionChange();
        updateConnectionsForNode(fromNodeId);
        updateConnectionsForNode(toNodeId);
    }

    if (!m_loadingProject && !m_syncingFromProject) {
        Project* project = ProjectManager::instance().currentProject();
        if (project) {
            ModuleConnection projectConn;
            projectConn.fromModuleId = fromNodeId;
            projectConn.toModuleId = toNodeId;
            projectConn.fromPort = fromPortId;
            projectConn.toPort = toPortId;
            projectConn.edgeType = edgeType;
            projectConn.fromOutput = 0;
            projectConn.toInput = 0;
            project->addConnection(projectConn);
        }
    }

    emit connectionCreated(fromNodeId, toNodeId);
}

void FlowCanvas::removeConnection(const QString& fromNodeId, const QString& fromPortId, const QString& toNodeId,
                                  const QString& toPortId) {
    const QString normFromPort = fromPortId.isEmpty() ? QStringLiteral("image") : fromPortId;
    const QString normToPort = toPortId.isEmpty() ? QStringLiteral("image") : toPortId;
    const QString key = connectionKey(fromNodeId, normFromPort, toNodeId, normToPort);
    for (int i = m_connections.size() - 1; i >= 0; i--) {
        FlowConnectionItem* conn = m_connections[i];
        if (connectionKey(conn->fromNodeId(), conn->fromPortId(), conn->toNodeId(), conn->toPortId()) == key) {
            const QString matchedFromPort = conn->fromPortId();
            const QString matchedToPort = conn->toPortId();
            m_connectionKeys.remove(
                connectionKey(conn->fromNodeId(), matchedFromPort, conn->toNodeId(), matchedToPort));
            m_scene->removeItem(conn);
            m_connections.removeAt(i);
            delete conn;
            // 连线删除后 secondary 输出可能恢复收起（不再 connected），刷新两端尺寸与连线端点。
            if (FlowNodeItem* fromNode = m_nodes.value(fromNodeId))
                fromNode->refreshAfterConnectionChange();
            if (FlowNodeItem* toNode = m_nodes.value(toNodeId))
                toNode->refreshAfterConnectionChange();
            updateConnectionsForNode(fromNodeId);
            updateConnectionsForNode(toNodeId);
            if (!m_loadingProject && !m_syncingFromProject) {
                Project* project = ProjectManager::instance().currentProject();
                if (project) {
                    project->removeConnectionWithPorts(fromNodeId, matchedFromPort, toNodeId, matchedToPort);
                }
            }
            emit connectionRemoved(fromNodeId, toNodeId);
            return;
        }
    }
}

void FlowCanvas::setProject(Project* project) {
    m_project = project;
}

void FlowCanvas::loadFromProject(Project* project) {
    m_project = project;
    m_loadingProject = true;
    // B5.1：重建画布前先丢弃上一份计划的回边键，避免旧键误标到新工程的连线上；
    // 计划会在下一次 applyExecutionLayout / applyControlFlowVisuals 时重新投射。
    m_loopBackEdgeKeys.clear();
    clearConnections();
    clearNodes();

    if (project) {
        for (const ModuleInstance& inst : project->modules()) {
            addNode(inst.moduleId, inst.name, QPointF(inst.posX, inst.posY), inst.id);
        }
        for (const ModuleConnection& conn : project->connections()) {
            // 优先使用字符串端口；回退到旧整数字段
            QString fromPort = conn.fromPort.isEmpty() ? QStringLiteral("image") : conn.fromPort;
            QString toPort = conn.toPort.isEmpty() ? QStringLiteral("image") : conn.toPort;
            QString edgeType = resolveConnectionEdgeType(conn);
            addConnection(conn.fromModuleId, fromPort, conn.toModuleId, toPort, edgeType);
        }
        for (FlowNodeItem* node : m_nodes) {
            if (node)
                node->refreshAfterConnectionChange();
        }
        for (FlowConnectionItem* conn : m_connections) {
            if (conn)
                conn->updatePath();
        }
    }

    m_loadingProject = false;
}

void FlowCanvas::applyControlFlowVisuals(const FlowOrderPlan& plan) {
    // 计划无效时清空视觉状态，绝不保留上一份计划的分支/回边标记。
    m_loopBackEdgeKeys = plan.valid ? plan.loopBackEdges : QSet<QString>();

    QHash<QString, QString> branchLabels;
    if (plan.valid) {
        for (const FlowOrderNode& node : plan.nodes)
            branchLabels.insert(node.instanceId, node.branchLabel);
    }

    for (auto it = m_nodes.cbegin(); it != m_nodes.cend(); ++it) {
        if (FlowNodeItem* item = it.value())
            item->setBranchLabel(branchLabels.value(it.key()));
    }
    for (FlowConnectionItem* connection : m_connections) {
        if (connection)
            connection->setLoopBackEdge(isLoopBackConnection(m_loopBackEdgeKeys, connection));
    }
    if (m_scene)
        m_scene->update();
}

void FlowCanvas::applyExecutionLayout(const FlowOrderPlan& plan, LayoutMode mode) {
    if (!plan.valid)
        return;

    // B5.1：先投射控制流视觉，branchLabel 会扩大徽标节点的 boundingRect，
    // 之后的按行高度计算必须读到扩大后的矩形，否则徽标会压到上一行。
    applyControlFlowVisuals(plan);

    // 行高必须跟随真实节点高度（端口越多节点越高），固定 rank 间距会让相邻 rank 重叠。
    constexpr qreal kRowGap = 48.0;
    constexpr qreal kLaneSpacing = 280.0;
    constexpr qreal kLaneGap = 44.0;

    Project* project = attachedProject();

    // 先按 rank 收集节点并计算每行最大包围盒高度；QMap 保证 rank 升序。
    QMap<int, QList<FlowNodeItem*>> rows;
    qreal maxItemWidth = 0.0;
    for (const FlowOrderNode& node : plan.nodes) {
        FlowNodeItem* item = m_nodes.value(node.instanceId, nullptr);
        if (!item)
            continue;
        rows[node.rank].append(item);
        maxItemWidth = qMax(maxItemWidth, item->boundingRect().width());
    }

    QMap<int, qreal> rowTop;
    qreal nextRowY = 0.0;
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        qreal rowHeight = 0.0;
        for (FlowNodeItem* item : it.value())
            rowHeight = qMax(rowHeight, item->boundingRect().height());
        rowTop.insert(it.key(), nextRowY);
        nextRowY += rowHeight + kRowGap;
    }

    // 同一 rank 的节点按 lane 排列；lane 间距至少覆盖最宽节点的包围盒并留出间隙。
    const qreal laneSpacing = qMax(kLaneSpacing, maxItemWidth + kLaneGap);

    // Normalize：只校正 Y。同一 rank 内若手工 X 水平重叠，则该行回退到 lane X，
    // 否则保留手工 X（设计 §6.2）。
    QSet<int> overlappingRanks;
    if (mode == LayoutMode::Normalize) {
        for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
            const QList<FlowNodeItem*>& items = it.value();
            bool overlaps = false;
            for (int i = 0; i < items.size() && !overlaps; ++i) {
                for (int j = i + 1; j < items.size(); ++j) {
                    if (horizontallyOverlaps(items.at(i), items.at(j))) {
                        overlaps = true;
                        break;
                    }
                }
            }
            if (overlaps)
                overlappingRanks.insert(it.key());
        }
    }

    setUpdatesEnabled(false);
    m_applyingLayout = true;

    for (const FlowOrderNode& node : plan.nodes) {
        FlowNodeItem* item = m_nodes.value(node.instanceId, nullptr);
        if (!item)
            continue;

        qreal x = static_cast<qreal>(node.lane) * laneSpacing;
        if (mode == LayoutMode::Normalize && !overlappingRanks.contains(node.rank)) {
            const qreal currentX = item->pos().x();
            if (std::isfinite(currentX))
                x = currentX;
        }
        const qreal y = rowTop.value(node.rank, 0.0);
        item->setPos(x, y);
        updateConnectionsForNode(node.instanceId);

        if (project) {
            project->setModulePosition(node.instanceId, qRound(x), qRound(y));
        }
    }

    m_applyingLayout = false;
    setUpdatesEnabled(true);
    if (viewport()) {
        viewport()->update();
    }
}

void FlowCanvas::notifyNodePositionChanged(const QString& nodeId, const QPointF& pos) {
    emit nodePositionChanged(nodeId, pos);
    if (m_loadingProject || m_syncingFromProject || m_applyingLayout)
        return;

    Project* project = attachedProject();
    if (!project || !project->findModule(nodeId))
        return;
    project->setModulePosition(nodeId, qRound(pos.x()), qRound(pos.y()));
}

bool FlowCanvas::hasMoveFinishedHandler() const {
    return isSignalConnected(QMetaMethod::fromSignal(&FlowCanvas::nodeMoveFinished));
}

QString FlowCanvas::resolveConnectionEdgeType(const ModuleConnection& connection) const {
    if (!connection.edgeType.isEmpty())
        return connection.edgeType;

    const FlowNodeItem* source = nodeItem(connection.fromModuleId);
    const FlowNodeItem* target = nodeItem(connection.toModuleId);
    const QList<PortSpec> sourceOutputs = source ? source->outputPortSpecs() : QList<PortSpec>{};
    const QList<PortSpec> targetInputs = target ? target->inputPortSpecs() : QList<PortSpec>{};
    return RunEngine::inferEdgeType(connection, sourceOutputs, targetInputs);
}

void FlowCanvas::clearConnections() {
    for (auto* conn : m_connections) {
        if (conn) {
            m_scene->removeItem(conn);
            delete conn;
        }
    }
    m_connections.clear();
    m_connectionKeys.clear();
    // 单独清空连线后，因已连接而强制展开的 secondary 输出应恢复收起并刷新几何。
    for (FlowNodeItem* node : m_nodes) {
        if (node)
            node->refreshAfterConnectionChange();
    }
}

QStringList FlowCanvas::nodeIds() const {
    return m_nodes.keys();
}

FlowNodeItem* FlowCanvas::nodeItem(const QString& nodeId) const {
    return m_nodes.value(nodeId, nullptr);
}

void FlowCanvas::refreshNodePorts(const QString& nodeId, const QList<PortSpec>& inputs,
                                  const QList<PortSpec>& outputs) {
    FlowNodeItem* item = m_nodes.value(nodeId, nullptr);
    if (!item) {
        return;
    }
    item->setPortSpecs(inputs, outputs);
    item->refreshAfterConnectionChange();
    updateConnectionsForNode(nodeId);
}

void FlowCanvas::selectNode(const QString& nodeId) {
    FlowNodeItem* item = m_nodes.value(nodeId, nullptr);
    if (!item) {
        return;
    }
    m_scene->clearSelection();
    item->setSelected(true);
}

void FlowCanvas::setNodeExecutionState(const QString& nodeId, const QString& status, const QString& timeText) {
    if (FlowNodeItem* item = m_nodes.value(nodeId, nullptr)) {
        item->setExecutionState(status, timeText);
    }
}

QList<FlowNodeItem*> FlowCanvas::getOrderedModules() const {
    if (m_nodes.isEmpty()) {
        return {};
    }

    QMap<QString, int> inDegree;
    QMap<QString, QStringList> adj;
    for (const QString& nodeId : m_nodes.keys()) {
        inDegree[nodeId] = 0;
    }

    for (FlowConnectionItem* conn : m_connections) {
        QString fromId = conn->fromNodeId();
        QString toId = conn->toNodeId();
        if (m_nodes.contains(fromId) && m_nodes.contains(toId)) {
            adj[fromId].append(toId);
            inDegree[toId]++;
        }
    }

    QList<FlowNodeItem*> ordered;
    QStringList queue;

    for (const QString& nodeId : inDegree.keys()) {
        if (inDegree[nodeId] == 0) {
            queue.append(nodeId);
        }
    }

    while (!queue.isEmpty()) {
        QString nodeId = queue.takeFirst();
        if (m_nodes.contains(nodeId)) {
            ordered.append(m_nodes[nodeId]);
        }
        for (const QString& nextId : adj.value(nodeId)) {
            inDegree[nextId]--;
            if (inDegree[nextId] == 0) {
                queue.append(nextId);
            }
        }
    }

    if (ordered.size() != m_nodes.size()) {
        QSet<QString> visited;
        for (FlowNodeItem* item : ordered) {
            visited.insert(item->nodeId());
        }
        for (FlowNodeItem* item : m_nodes) {
            if (!visited.contains(item->nodeId())) {
                ordered.append(item);
            }
        }
    }

    return ordered;
}

void FlowCanvas::updateConnectionsForNode(const QString& nodeId) {
    bool updated = false;
    for (FlowConnectionItem* conn : m_connections) {
        if (conn && (conn->fromNodeId() == nodeId || conn->toNodeId() == nodeId)) {
            conn->updatePath();
            updated = true;
        }
    }
    if (!updated && m_scene) {
        m_scene->update();
    }
}

void FlowCanvas::showDragLine(const QPointF& start, const QPointF& end) {
    if (!m_dragLine) {
        m_dragLine = new QGraphicsPathItem();
        m_dragLine->setZValue(5);
        m_scene->addItem(m_dragLine);
    }
    QPainterPath path = connectionPath(start, end);
    m_dragLine->setPath(path);
    QPen pen(QColor("#3B82F6"), 2, Qt::DashLine, Qt::RoundCap);
    m_dragLine->setPen(pen);
    m_dragLine->show();
}

void FlowCanvas::hideDragLine() {
    if (m_dragLine) {
        m_dragLine->hide();
    }
}

void FlowCanvas::dragEnterEvent(QDragEnterEvent* event) {
    if (!PluginDragPayload::pluginId(event->mimeData()).isEmpty())
        event->acceptProposedAction();
    else
        event->ignore();
}

void FlowCanvas::dragMoveEvent(QDragMoveEvent* event) {
    if (!PluginDragPayload::pluginId(event->mimeData()).isEmpty())
        event->acceptProposedAction();
    else
        event->ignore();
}

void FlowCanvas::dropEvent(QDropEvent* event) {
    if (RunEngine::instance().isBusy()) {
        emit editRejected(tr("运行或维护期间不能向画布添加节点"));
        event->ignore();
        return;
    }
    const QString pluginId = PluginDragPayload::pluginId(event->mimeData());
    if (!pluginId.isEmpty()) {
        emit pluginDropRequested(pluginId, mapToScene(event->pos()));
        event->acceptProposedAction();
        return;
    }
    event->ignore();
}

void FlowCanvas::drawBackground(QPainter* painter, const QRectF& rect) {
    QGraphicsView::drawBackground(painter, rect);
    if (!painter || !m_connections.isEmpty() || m_nodes.size() < 2) {
        return;
    }

    QList<FlowNodeItem*> ordered;
    QSet<QString> added;
    if (Project* project = ProjectManager::instance().currentProject()) {
        for (const ModuleInstance& inst : project->modules()) {
            FlowNodeItem* item = m_nodes.value(inst.id, nullptr);
            if (item) {
                ordered.append(item);
                added.insert(inst.id);
            }
        }
    }
    for (auto it = m_nodes.cbegin(); it != m_nodes.cend(); ++it) {
        if (!added.contains(it.key())) {
            ordered.append(it.value());
        }
    }
    if (ordered.size() < 2) {
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QColor lineColor = connectionColor(m_scene, 170);
    painter->setPen(QPen(lineColor, 2, Qt::DashLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    for (int i = 0; i < ordered.size() - 1; ++i) {
        FlowNodeItem* from = ordered[i];
        FlowNodeItem* to = ordered[i + 1];
        if (!from || !to) {
            continue;
        }
        const QPointF start = from->scenePos() + from->outputPortPos(0);
        const QPointF end = to->scenePos() + to->inputPortPos(0);
        const QPainterPath path = connectionPath(start, end);
        painter->drawPath(path);
        drawConnectionArrow(painter, path, lineColor);
    }

    const bool isDark = m_scene->backgroundBrush().color().lightness() <= 128;
    QColor legendColor = isDark ? QColor("#94A3B8") : QColor("#64748B");
    legendColor.setAlpha(120);
    painter->setPen(QPen(legendColor, 1, Qt::DashLine));
    QFont legendFont = painter->font();
    legendFont.setPointSize(8);
    painter->setFont(legendFont);
    const QString legendText = tr("虚线 = 执行顺序");
    const QRectF legendRect =
        mapToScene(10, 10).x() >= 0 ? QRectF(mapToScene(10, 10), QSizeF(140, 18)) : QRectF(10, 10, 140, 18);
    painter->drawText(legendRect, Qt::AlignLeft | Qt::AlignVCenter, legendText);

    painter->restore();
}

void FlowCanvas::keyPressEvent(QKeyEvent* event) {
    // Delete/Backspace 删除当前选中的连线（节点删除仍由流程树等入口处理）。
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        struct EdgeRef {
            QString fromId;
            QString fromPort;
            QString toId;
            QString toPort;
        };
        QList<EdgeRef> selectedConns;
        for (QGraphicsItem* item : m_scene->selectedItems()) {
            if (FlowConnectionItem* conn = dynamic_cast<FlowConnectionItem*>(item)) {
                selectedConns.append({conn->fromNodeId(), conn->fromPortId(), conn->toNodeId(), conn->toPortId()});
            }
        }
        if (!selectedConns.isEmpty()) {
            if (RunEngine::instance().isBusy()) {
                emit editRejected(tr("流程运行中，无法删除连线"));
                event->accept();
                return;
            }
            // 按值快照逐条删除，避免信号槽级联改动画布导致指针悬空。
            for (const EdgeRef& edge : selectedConns) {
                removeConnection(edge.fromId, edge.fromPort, edge.toId, edge.toPort);
            }
            event->accept();
            return;
        }
    }
    QGraphicsView::keyPressEvent(event);
}

void FlowCanvas::contextMenuEvent(QContextMenuEvent* event) {
    // 右键连线弹出删除菜单（命中依赖 shape() 的加粗命中区）。
    QGraphicsItem* item = itemAt(event->pos());
    FlowConnectionItem* conn = item ? dynamic_cast<FlowConnectionItem*>(item) : nullptr;
    if (conn) {
        if (RunEngine::instance().isBusy()) {
            emit editRejected(tr("流程运行中，无法删除连线"));
            return;
        }
        // 选中当前命中的连线并在菜单中展示端点，避免交叉连线误删。
        m_scene->clearSelection();
        conn->setSelected(true);
        // 捕获端点字符串（而非 conn 指针）：菜单 exec 期间 conn 可能已被删除。
        const QString from = conn->fromNodeId();
        const QString fromPort = conn->fromPortId();
        const QString to = conn->toNodeId();
        const QString toPort = conn->toPortId();
        QMenu menu(this);
        QAction* deleteAction = menu.addAction(tr("删除连线 (%1.%2 → %3.%4)").arg(from, fromPort, to, toPort));
        connect(deleteAction, &QAction::triggered, this, [this, from, fromPort, to, toPort]() {
            if (RunEngine::instance().isBusy()) {
                emit editRejected(tr("流程运行中，无法删除连线"));
                return;
            }
            removeConnection(from, fromPort, to, toPort);
        });
        menu.exec(event->globalPos());
        return;
    }
    QGraphicsView::contextMenuEvent(event);
}

// ========== FlowNodeItem ==========

FlowNodeItem::FlowNodeItem(const QString& nodeId, const QString& name, const QString& moduleId, QGraphicsItem* parent)
    : QGraphicsItem(parent), m_nodeId(nodeId), m_moduleId(moduleId), m_name(name) {
    setFlag(QGraphicsItem::ItemIsMovable);
    setFlag(QGraphicsItem::ItemIsSelectable);
    setFlag(QGraphicsItem::ItemSendsGeometryChanges);
    setZValue(1);
    setAcceptHoverEvents(true);
}

void FlowNodeItem::setPortSpecs(const QList<PortSpec>& inputs, const QList<PortSpec>& outputs) {
    prepareGeometryChange(); // P2-fix: 几何变更前通知场景
    m_inputPortSpecs = inputs;
    m_outputPortSpecs = outputs;
    m_outputPortCacheDirty = true;
    recalcGeometry(); // 按可见端口数重算卡片宽高（收起时 secondary 不占位）
    update();
}

void FlowNodeItem::setName(const QString& name) {
    m_name = name;
    update();
}

void FlowNodeItem::alignToProjectPosition() {
    Project* project = ProjectManager::instance().currentProject();
    const std::optional<ModuleInstance> instance = project ? project->moduleById(m_nodeId) : std::nullopt;
    if (instance)
        setPos(instance->posX, instance->posY);
}

void FlowNodeItem::setExecutionState(const QString& status, const QString& timeText) {
    m_status = status;
    m_timeText = timeText;
    update();
}

void FlowNodeItem::setBranchLabel(const QString& label) {
    if (m_branchLabel == label)
        return;
    // 徽标会改变 boundingRect，必须先通知场景，否则留下未刷新的残影。
    prepareGeometryChange();
    m_branchLabel = label;
    update();
}

QRectF FlowNodeItem::boundingRect() const {
    // P1-fix: 覆盖端口标签（上下 ±14）和高亮外环（±3）。
    // B5.1：有分支徽标时额外向上扩展 18px；无徽标时与旧版本逐像素相同。
    const qreal extraTop = m_branchLabel.isEmpty() ? 0.0 : 18.0;
    return QRectF(-8, -16 - extraTop, m_width + 16, m_height + 32 + extraTop);
}

QPainterPath FlowNodeItem::shape() const {
    // B5.1：命中区域恒为「节点 + 端口标签」的原始矩形，分支徽标画在其上方，
    // 不参与鼠标命中、选择与碰撞，保证新增视觉不影响交互。
    QPainterPath path;
    path.addRect(QRectF(-8, -16, m_width + 16, m_height + 32));
    return path;
}

namespace {

qreal portSpacingForCount(int count) {
    if (count <= 1) {
        return 20.0;
    }
    if (count <= 5) {
        return 48.0;
    }
    return 38.0;
}

} // namespace

QPointF FlowNodeItem::inputPortPos(int index) const {
    const int count = qMax(1, m_inputPortSpecs.size());
    const qreal spacing = portSpacingForCount(count);
    const qreal x = m_width / 2 + (index - (count - 1) / 2.0) * spacing;
    return QPointF(x, 0);
}

QPointF FlowNodeItem::outputPortPos(int index) const {
    // item 3：按可见输出端口排布（收起时 secondary 结果不占位）
    const int count = qMax(1, visibleOutputSpecs().size());
    const qreal spacing = portSpacingForCount(count);
    const qreal x = m_width / 2 + (index - (count - 1) / 2.0) * spacing;
    return QPointF(x, m_height);
}

QPointF FlowNodeItem::inputPortPos(const QString& portId) const {
    for (int i = 0; i < m_inputPortSpecs.size(); ++i) {
        if (m_inputPortSpecs[i].id == portId)
            return inputPortPos(i);
    }
    return inputPortPos(0);
}

QPointF FlowNodeItem::outputPortPos(const QString& portId) const {
    const QList<PortSpec> vis = visibleOutputSpecs();
    for (int i = 0; i < vis.size(); ++i) {
        if (vis[i].id == portId)
            return outputPortPos(i);
    }
    // 不可见的 secondary（理论上不会出现：有连接的 secondary 强制可见）——回退到底边中心。
    return QPointF(m_width / 2, m_height);
}

QString FlowNodeItem::inputPortAt(const QPointF& pos) const {
    // 将 pos 转换为节点本地坐标
    const QPointF local = mapFromScene(pos);
    for (int i = 0; i < m_inputPortSpecs.size(); ++i) {
        const QPointF portPos = inputPortPos(i);
        const qreal dx = local.x() - portPos.x();
        const qreal dy = local.y() - portPos.y();
        if (dx * dx + dy * dy <= 36.0) // 6px radius
            return m_inputPortSpecs[i].id;
    }
    return QString();
}

QString FlowNodeItem::outputPortAt(const QPointF& pos) const {
    const QPointF local = mapFromScene(pos);
    const QList<PortSpec> vis = visibleOutputSpecs();
    for (int i = 0; i < vis.size(); ++i) {
        const QPointF portPos = outputPortPos(i);
        const qreal dx = local.x() - portPos.x();
        const qreal dy = local.y() - portPos.y();
        if (dx * dx + dy * dy <= 36.0)
            return vis[i].id;
    }
    return QString();
}

// ==================== 结果分组辅助 ====================

bool FlowNodeItem::isOutputPortConnected(const QString& portId) const {
    QGraphicsScene* sc = scene();
    FlowCanvas* canvas = sc ? qobject_cast<FlowCanvas*>(sc->parent()) : nullptr;
    if (!canvas)
        return false;
    for (FlowConnectionItem* conn : canvas->m_connections) {
        if (conn && conn->fromNodeId() == m_nodeId && conn->fromPortId() == portId)
            return true;
    }
    return false;
}

void FlowNodeItem::ensureOutputPortCache() const {
    if (!m_outputPortCacheDirty)
        return;

    QSet<QString> connectedPorts;
    QGraphicsScene* sc = scene();
    FlowCanvas* canvas = sc ? qobject_cast<FlowCanvas*>(sc->parent()) : nullptr;
    if (canvas) {
        for (FlowConnectionItem* conn : canvas->m_connections) {
            if (conn && conn->fromNodeId() == m_nodeId)
                connectedPorts.insert(conn->fromPortId());
        }
    }

    QList<PortSpec> vis;
    int unconnectedSec = 0;
    for (const PortSpec& s : m_outputPortSpecs) {
        const bool isSec = (s.role == PortRole::Secondary);
        const bool connected = isSec && connectedPorts.contains(s.id);
        if (!isSec || connected)
            vis.append(s);
        if (isSec && !connected)
            ++unconnectedSec;
    }
    m_cachedVisibleOutputSpecs = std::move(vis);
    m_cachedUnconnectedSecondaryCount = unconnectedSec;
    if (canvas)
        m_outputPortCacheDirty = false;
}

QList<PortSpec> FlowNodeItem::visibleOutputSpecs() const {
    if (m_resultsExpanded)
        return m_outputPortSpecs;
    ensureOutputPortCache();
    return m_cachedVisibleOutputSpecs;
}

int FlowNodeItem::unconnectedSecondaryCount() const {
    ensureOutputPortCache();
    return m_cachedUnconnectedSecondaryCount;
}

int FlowNodeItem::collapsedSecondaryCount() const {
    return m_resultsExpanded ? 0 : unconnectedSecondaryCount();
}

bool FlowNodeItem::hasResultsExpander() const {
    // 仅当存在未连接的 secondary 输出（即确有可展开/可收起的端口）时显示入口。
    return unconnectedSecondaryCount() > 0;
}

void FlowNodeItem::recalcGeometry() {
    const int inCount = m_inputPortSpecs.size();
    const int outCount = visibleOutputSpecs().size();
    const int maxPorts = qMax(inCount, outCount);
    const qreal spanIn = (inCount > 1) ? ((inCount - 1) * portSpacingForCount(inCount) + 64.0) : 0.0;
    const qreal spanOut = (outCount > 1) ? ((outCount - 1) * portSpacingForCount(outCount) + 64.0) : 0.0;
    // 多端口按真实中文标签间距放宽节点卡片，单端口维持紧凑 220px 宽度。
    m_width = qMax<qreal>(220.0, qMax(qMax(spanIn, spanOut), maxPorts * 20.0 + 40.0));
    // 有结果分组入口时保证最低高度 76px，使入口矩形与副标题（y<=49）及底边端口命中区（y>=m_height-6）均无重叠。
    const qreal minHeight = hasResultsExpander() ? 76.0 : 64.0;
    m_height = qMax<qreal>(minHeight, 32 + maxPorts * 18.0);
}

QRectF FlowNodeItem::resultsExpanderRect() const {
    // 「+N ▸ / 收起」入口：位于卡片内部右下角，底边距底缘 8px，避开 6px 半径的输出端口命中圆。
    return QRectF(m_width - 62, m_height - 23, 56, 15);
}

QString FlowNodeItem::resultsExpanderAt(const QPointF& pos) const {
    if (!hasResultsExpander())
        return QString();
    const QPointF local = mapFromScene(pos);
    if (resultsExpanderRect().contains(local))
        return QStringLiteral("++results-expander");
    return QString();
}

void FlowNodeItem::setResultsExpanded(bool expanded) {
    if (m_resultsExpanded == expanded)
        return;
    prepareGeometryChange(); // 宽高随展开状态变化
    m_resultsExpanded = expanded;
    m_outputPortCacheDirty = true;
    recalcGeometry();
    update();
    // 切换后端口位置随尺寸变化，刷新本节点连线端点，避免错位。
    if (QGraphicsScene* sc = scene()) {
        if (FlowCanvas* canvas = qobject_cast<FlowCanvas*>(sc->parent()))
            canvas->updateConnectionsForNode(m_nodeId);
    }
}

void FlowNodeItem::refreshAfterConnectionChange() {
    // 连线增删后按当前连通性重算尺寸（已连接的 secondary 强制可见会改变可见端口数）。
    m_outputPortCacheDirty = true;
    prepareGeometryChange();
    recalcGeometry();
    update();
}

void FlowNodeItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) {
    Q_UNUSED(option)
    Q_UNUSED(widget)

    bool isDark = scene() && scene()->backgroundBrush().color().lightness() <= 128;

    // 视觉状态优先级：Selected > Running > Disabled > Breakpoint > Normal
    QColor bgColor, borderColor, textColor, secondaryTextColor;
    if (isDark) {
        bgColor = QColor(45, 45, 48);
        borderColor = QColor("#3b4148");
        textColor = QColor("#ffffff");
        secondaryTextColor = QColor("#94A3B8");
    } else {
        bgColor = QColor(255, 255, 255);
        borderColor = QColor("#dce2e8");
        textColor = QColor("#212121");
        secondaryTextColor = QColor("#64748B");
    }

    // 禁用：灰化
    if (m_disabledVisual) {
        bgColor = isDark ? QColor(35, 35, 38) : QColor(240, 240, 240);
        textColor = textColor.darker(150);
        secondaryTextColor = secondaryTextColor.darker(150);
    }

    // 选中：蓝色高亮
    if (isSelected()) {
        bgColor = QColor(0, 120, 212);
        borderColor = isDark ? QColor("#06B6D4") : QColor("#0078d7");
        textColor = QColor("#ffffff");
        secondaryTextColor = QColor("#E0F2FE");
    }

    // 运行中：蓝色边框
    if (m_status == QStringLiteral("running")) {
        borderColor = QColor("#3B82F6");
    }

    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(bgColor);
    painter->setPen(QPen(borderColor, isSelected() ? 2.0 : 1.5));
    painter->drawRoundedRect(0, 0, m_width, m_height, 6, 6);

    // P2-fix: 兼容目标高亮（绿色外环）
    if (m_highlightCompatible) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(QColor("#22C55E"), 2, Qt::DashLine));
        painter->drawRoundedRect(-3, -3, m_width + 6, m_height + 6, 8, 8);
    }

    // 断点标记（左上角红色小圆点）
    if (m_breakpointVisual) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor("#EF4444"));
        painter->drawEllipse(QPointF(6, 6), 4, 4);
    }

    // 标题
    painter->setPen(textColor);
    QFont font = painter->font();
    font.setBold(true);
    font.setPointSize(9);
    painter->setFont(font);
    ModuleIconProvider::instance().iconFor(m_moduleId, QString()).paint(painter, QRect(8, 6, 20, 20));
    const qreal statusWidth = m_status.isEmpty() ? 8.0 : 72.0;
    const QRectF titleRect(34, 4, m_width - 42 - statusWidth, 24);
    painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                      painter->fontMetrics().elidedText(m_name, Qt::ElideRight, qRound(titleRect.width())));

    font.setBold(false);
    font.setPointSize(8);
    painter->setFont(font);
    painter->setPen(secondaryTextColor);
    const QRectF subtitleRect(34, 29, m_width - 42, 20);
    const QString subtitle = m_nodeId != m_name ? m_nodeId : m_moduleId;
    painter->drawText(subtitleRect, Qt::AlignLeft | Qt::AlignVCenter,
                      painter->fontMetrics().elidedText(subtitle, Qt::ElideRight, qRound(subtitleRect.width())));

    // 执行状态色点
    QColor statusColor;
    if (m_status == QStringLiteral("running"))
        statusColor = QColor("#3B82F6");
    else if (m_status == QStringLiteral("success"))
        statusColor = QColor("#22C55E");
    else if (m_status == QStringLiteral("failure"))
        statusColor = QColor("#EF4444");
    else if (m_status == QStringLiteral("dirty"))
        statusColor = QColor("#F59E0B");
    else if (m_status == QStringLiteral("paused"))
        statusColor = QColor("#D97706");
    else if (m_status == QStringLiteral("skipped"))
        statusColor = QColor("#9CA3AF");
    if (statusColor.isValid()) {
        painter->setPen(Qt::NoPen);
        painter->setBrush(statusColor);
        painter->drawEllipse(QPointF(m_width - 62, 16), 4, 4);
        painter->setPen(textColor);
        const QString elapsed = painter->fontMetrics().elidedText(m_timeText, Qt::ElideRight, 48);
        painter->drawText(QRectF(m_width - 54, 5, 48, 22), Qt::AlignRight | Qt::AlignVCenter, elapsed);
    }

    // 端口绘制
    const QColor portColor = connectionColor(scene());
    const QColor controlPortColor = portColor.lighter(120);
    painter->setPen(QPen(portColor.darker(120), 1));

    // 输入端口
    for (int i = 0; i < m_inputPortSpecs.size(); i++) {
        const QPointF pos = inputPortPos(i);
        const PortSpec& spec = m_inputPortSpecs[i];
        const QColor& pc = spec.control ? controlPortColor : portColor;
        painter->setBrush(pc);
        painter->setPen(QPen(pc.darker(120), 1));
        painter->drawEllipse(pos, 5, 5);
        // 必需端口标记
        if (spec.required) {
            painter->setPen(QPen(pc.darker(150), 1));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(pos, 7, 7);
        }
    }
    // 如果没有声明端口，画一个默认端口
    if (m_inputPortSpecs.isEmpty()) {
        painter->setBrush(portColor);
        painter->setPen(QPen(portColor.darker(120), 1));
        painter->drawEllipse(QPointF(m_width / 2, 0), 5, 5);
    }

    // 输出端口（只画可见端口；收起时未连接的 secondary 结果进「+N ▸」入口）
    const QList<PortSpec> visOut = visibleOutputSpecs();
    for (int i = 0; i < visOut.size(); i++) {
        const QPointF pos = outputPortPos(i);
        const PortSpec& spec = visOut[i];
        const QColor& pc = spec.control ? controlPortColor : portColor;
        painter->setBrush(pc);
        painter->setPen(QPen(pc.darker(120), 1));
        painter->drawEllipse(pos, 5, 5);
    }
    // 仅在节点完全未声明输出端口时绘制默认圆点；全 secondary 收起时不画假端口。
    if (m_outputPortSpecs.isEmpty()) {
        painter->setBrush(portColor);
        painter->setPen(QPen(portColor.darker(120), 1));
        painter->drawEllipse(QPointF(m_width / 2, m_height), 5, 5);
    }
    // 结果分组入口：收起时显示「+N ▸」（可展开），展开时显示「收起」（可恢复紧凑）。
    if (hasResultsExpander()) {
        const QRectF expanderRect = resultsExpanderRect();
        painter->setPen(QPen(portColor.darker(110), 1));
        painter->setBrush(isDark ? QColor(60, 60, 66) : QColor(235, 240, 245));
        painter->drawRoundedRect(expanderRect, 4, 4);
        QFont expanderFont = painter->font();
        expanderFont.setPointSize(7);
        painter->setFont(expanderFont);
        painter->setPen(secondaryTextColor);
        const QString expanderLabel = m_resultsExpanded
                                          ? QStringLiteral("收起")
                                          : QStringLiteral("+%1 \xE2\x96\xB8").arg(collapsedSecondaryCount());
        painter->drawText(expanderRect, Qt::AlignCenter, expanderLabel);
    }

    // P2-fix: 端口名称标签（优先显示可读中文 displayName，避免 region:rect_* 被截成 regio…）
    font.setPointSize(7);
    painter->setFont(font);
    painter->setPen(secondaryTextColor);
    const qreal inSlotWidth = qMax<qreal>(44.0, portSpacingForCount(m_inputPortSpecs.size()));
    for (int i = 0; i < m_inputPortSpecs.size(); ++i) {
        const QPointF pos = inputPortPos(i);
        const PortSpec& spec = m_inputPortSpecs[i];
        const QString rawName = spec.displayName.trimmed().isEmpty() ? spec.id : spec.displayName.trimmed();
        const QString label = painter->fontMetrics().elidedText(rawName, Qt::ElideRight, qRound(inSlotWidth));
        painter->drawText(QRectF(pos.x() - inSlotWidth / 2.0, -14, inSlotWidth, 12), Qt::AlignCenter, label);
    }
    const qreal outSlotWidth = qMax<qreal>(44.0, portSpacingForCount(visOut.size()));
    for (int i = 0; i < visOut.size(); ++i) {
        const QPointF pos = outputPortPos(i);
        const PortSpec& spec = visOut[i];
        const QString rawName = spec.displayName.trimmed().isEmpty() ? spec.id : spec.displayName.trimmed();
        const QString label = painter->fontMetrics().elidedText(rawName, Qt::ElideRight, qRound(outSlotWidth));
        painter->drawText(QRectF(pos.x() - outSlotWidth / 2.0, m_height + 2, outSlotWidth, 12), Qt::AlignCenter, label);
    }

    // B5.1：控制分支徽标（true/false/body/done/branch），绘制在节点上方，
    // 与 FlowOrderNode::branchLabel 一一对应；纯数据/主链节点不绘制。
    if (!m_branchLabel.isEmpty()) {
        QColor badgeColor(QStringLiteral("#7C3AED")); // Parallel / 其它分支
        if (m_branchLabel == QLatin1String("true"))
            badgeColor = QColor("#16A34A");
        else if (m_branchLabel == QLatin1String("false"))
            badgeColor = QColor("#DC2626");
        else if (m_branchLabel == QLatin1String("body"))
            badgeColor = QColor("#2563EB");
        else if (m_branchLabel == QLatin1String("done"))
            badgeColor = QColor("#64748B");

        QFont badgeFont = painter->font();
        badgeFont.setPointSize(7);
        badgeFont.setBold(true);
        painter->setFont(badgeFont);
        const QString badgeText = painter->fontMetrics().elidedText(m_branchLabel, Qt::ElideRight, 96);
        const qreal badgeWidth =
            qMin(m_width, static_cast<qreal>(painter->fontMetrics().horizontalAdvance(badgeText)) + 16.0);
        const QRectF badgeRect((m_width - badgeWidth) / 2.0, -30.0, badgeWidth, 18.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(badgeColor);
        painter->drawRoundedRect(badgeRect, 9.0, 9.0);
        painter->setPen(QColor("#FFFFFF"));
        painter->drawText(badgeRect, Qt::AlignCenter, badgeText);
    }
}

QVariant FlowNodeItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == ItemSceneHasChanged) {
        m_outputPortCacheDirty = true;
    } else if (change == ItemPositionHasChanged) {
        QGraphicsScene* currentScene = scene();
        FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
        if (canvas) {
            canvas->updateConnectionsForNode(m_nodeId);
        }
    }
    return QGraphicsItem::itemChange(change, value);
}

void FlowNodeItem::hoverMoveEvent(QGraphicsSceneHoverEvent* event) {
    if (!resultsExpanderAt(event->scenePos()).isEmpty()) {
        setCursor(Qt::PointingHandCursor);
        const QString tip = m_resultsExpanded ? QStringLiteral("收起次级结果端口")
                                              : QStringLiteral("展开 %1 个次级结果端口").arg(collapsedSecondaryCount());
        QToolTip::showText(event->screenPos(), tip);
        return;
    }
    unsetCursor();
    const QString inPort = inputPortAt(event->scenePos());
    if (!inPort.isEmpty()) {
        for (const PortSpec& spec : m_inputPortSpecs) {
            if (spec.id == inPort) {
                QString tip = QStringLiteral("%1 (%2)").arg(spec.displayName, dataTypeName(spec.type));
                if (spec.required)
                    tip += QStringLiteral(" [必需]");
                if (spec.multiple)
                    tip += QStringLiteral(" [多输入]");
                if (spec.control)
                    tip += QStringLiteral(" [控制]");
                QToolTip::showText(event->screenPos(), tip);
                return;
            }
        }
    }
    const QString outPort = outputPortAt(event->scenePos());
    if (!outPort.isEmpty()) {
        for (const PortSpec& spec : m_outputPortSpecs) {
            if (spec.id == outPort) {
                QString tip = QStringLiteral("%1 (%2)").arg(spec.displayName, dataTypeName(spec.type));
                if (spec.control)
                    tip += QStringLiteral(" [控制]");
                QToolTip::showText(event->screenPos(), tip);
                return;
            }
        }
    }
    QToolTip::hideText();
}

void FlowNodeItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    unsetCursor();
    QToolTip::hideText();
    QGraphicsItem::hoverLeaveEvent(event);
}

void FlowNodeItem::mousePressEvent(QGraphicsSceneMouseEvent* event) {
    // 检查是否点击在输出端口或结果分组入口上
    if (event->button() == Qt::LeftButton) {
        // 点击「+N ▸ / 收起」入口切换展开/收起（不作为端口拖拽或节点移动）
        if (!resultsExpanderAt(event->scenePos()).isEmpty()) {
            setResultsExpanded(!m_resultsExpanded);
            event->accept();
            return;
        }
        const QString portId = outputPortAt(event->scenePos());
        if (!portId.isEmpty()) {
            m_draggingConnection = true;
            m_dragFromPortId = portId;
            m_dragCurrentPos = event->scenePos();
            event->accept();
            return;
        }
    }
    m_movedDuringDrag = false;
    if (event->button() == Qt::LeftButton) {
        m_moveGestureCandidate = true;
        m_moveGestureCanceled = RunEngine::instance().isBusy();
        m_moveGestureCrossedThreshold = false;
        m_movePressScreenPos = event->screenPos();
        m_movePressScenePos = event->scenePos();
        m_movePressVisualPos = pos();
        if (m_moveGestureCanceled)
            alignToProjectPosition();
    } else {
        m_moveGestureCandidate = false;
    }
    QGraphicsItem::mousePressEvent(event);
    scene()->clearSelection();
    setSelected(true);

    QGraphicsScene* currentScene = scene();
    FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
    if (canvas) {
        emit canvas->nodeSelected(m_nodeId);
        if (m_moveGestureCandidate)
            emit canvas->nodeMoveStarted(m_nodeId, m_movePressVisualPos);
    }
}

void FlowNodeItem::mouseMoveEvent(QGraphicsSceneMouseEvent* event) {
    if (m_draggingConnection) {
        m_dragCurrentPos = event->scenePos();
        // P1-fix: 使用场景级临时连线（不被节点边界裁剪）
        QGraphicsScene* currentScene = scene();
        FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
        if (canvas) {
            const QPointF start = scenePos() + outputPortPos(m_dragFromPortId);
            canvas->showDragLine(start, m_dragCurrentPos);
        }
        // 先按 ID 安全清除旧高亮（同时兼容 canvas 管理与直接加入 scene 的节点），避免悬空指针
        if (!m_highlightedTargetId.isEmpty() && currentScene) {
            FlowNodeItem* prevTarget = canvas ? canvas->nodeItem(m_highlightedTargetId) : nullptr;
            if (!prevTarget) {
                for (QGraphicsItem* item : currentScene->items()) {
                    if (FlowNodeItem* node = dynamic_cast<FlowNodeItem*>(item)) {
                        if (node->nodeId() == m_highlightedTargetId) {
                            prevTarget = node;
                            break;
                        }
                    }
                }
            }
            if (prevTarget)
                prevTarget->setHighlightCompatible(false);
        }
        m_highlightedTargetId.clear();
        if (currentScene) {
            for (QGraphicsItem* item : currentScene->items(event->scenePos())) {
                FlowNodeItem* targetNode = dynamic_cast<FlowNodeItem*>(item);
                if (targetNode && targetNode != this) {
                    QString targetPort = targetNode->inputPortAt(event->scenePos());
                    bool compatible = false;
                    if (!targetPort.isEmpty()) {
                        for (const PortSpec& outSpec : m_outputPortSpecs) {
                            if (outSpec.id == m_dragFromPortId) {
                                for (const PortSpec& inSpec : targetNode->m_inputPortSpecs) {
                                    if (inSpec.id == targetPort) {
                                        compatible = FlowCanvas::portsCompatible(outSpec, inSpec);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    targetNode->setHighlightCompatible(compatible);
                    m_highlightedTargetId = targetNode->nodeId();
                    break;
                }
            }
        }
        event->accept();
        return;
    }
    if (event->buttons() & Qt::LeftButton) {
        m_movedDuringDrag = true;
    }
    if (m_moveGestureCandidate) {
        if (RunEngine::instance().isBusy()) {
            m_moveGestureCanceled = true;
            alignToProjectPosition();
            event->accept();
            return;
        }
        const QPoint screenDelta = event->screenPos() - m_movePressScreenPos;
        const double distance = std::hypot(static_cast<double>(screenDelta.x()), static_cast<double>(screenDelta.y()));
        if (!m_moveGestureCrossedThreshold && distance < QApplication::startDragDistance()) {
            event->accept();
            return;
        }
        m_moveGestureCrossedThreshold = true;
    }
    QGraphicsItem::mouseMoveEvent(event);
}

void FlowNodeItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event) {
    if (m_draggingConnection) {
        m_draggingConnection = false;
        const QString fromId = nodeId();
        const QString fromPort = m_dragFromPortId;
        m_dragFromPortId.clear();
        m_movedDuringDrag = false;

        QGraphicsScene* currentScene = scene();
        FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
        // P1-fix: 隐藏场景级临时连线
        if (canvas)
            canvas->hideDragLine();
        // 清除高亮
        if (!m_highlightedTargetId.isEmpty() && currentScene) {
            FlowNodeItem* prevTarget = canvas ? canvas->nodeItem(m_highlightedTargetId) : nullptr;
            if (!prevTarget) {
                for (QGraphicsItem* item : currentScene->items()) {
                    if (FlowNodeItem* node = dynamic_cast<FlowNodeItem*>(item)) {
                        if (node->nodeId() == m_highlightedTargetId) {
                            prevTarget = node;
                            break;
                        }
                    }
                }
            }
            if (prevTarget)
                prevTarget->setHighlightCompatible(false);
        }
        m_highlightedTargetId.clear();

        QString requestToId;
        QString requestToPort;
        if (currentScene) {
            for (QGraphicsItem* item : currentScene->items(event->scenePos())) {
                FlowNodeItem* targetNode = dynamic_cast<FlowNodeItem*>(item);
                if (targetNode && targetNode != this) {
                    const QString targetPort = targetNode->inputPortAt(event->scenePos());
                    if (!targetPort.isEmpty()) {
                        bool compatible = false;
                        for (const PortSpec& outSpec : m_outputPortSpecs) {
                            if (outSpec.id == fromPort) {
                                for (const PortSpec& inSpec : targetNode->m_inputPortSpecs) {
                                    if (inSpec.id == targetPort) {
                                        compatible = FlowCanvas::portsCompatible(outSpec, inSpec);
                                        break;
                                    }
                                }
                            }
                        }
                        if (compatible) {
                            requestToId = targetNode->nodeId();
                            requestToPort = targetPort;
                        }
                    }
                    break;
                }
            }
        }
        // 在发射 connectionRequest 前完成自身状态清理与重绘：槽内可能弹出模态框并触发画布重载删除 this。
        update();
        event->accept();
        if (!requestToId.isEmpty() && canvas) {
            emit canvas->connectionRequest(fromId, fromPort, requestToId, requestToPort);
        }
        return;
    }
    if (m_moveGestureCandidate) {
        if (RunEngine::instance().isBusy())
            m_moveGestureCanceled = true;
        const QPoint screenDelta = event->screenPos() - m_movePressScreenPos;
        const double releaseDistance =
            std::hypot(static_cast<double>(screenDelta.x()), static_cast<double>(screenDelta.y()));
        const bool releaseCrossedThreshold = releaseDistance >= QApplication::startDragDistance();
        if (!m_moveGestureCrossedThreshold && releaseCrossedThreshold) {
            m_moveGestureCrossedThreshold = true;
            if (!m_moveGestureCanceled)
                setPos(m_movePressVisualPos + event->scenePos() - m_movePressScenePos);
        }
        if (m_moveGestureCanceled)
            alignToProjectPosition();
        else if (!m_moveGestureCrossedThreshold)
            setPos(m_movePressVisualPos);
        QGraphicsItem::mouseReleaseEvent(event);
        QGraphicsScene* currentScene = scene();
        FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
        if (canvas) {
            if (canvas->hasMoveFinishedHandler()) {
                emit canvas->nodeMoveFinished(m_nodeId, m_movePressVisualPos, pos(), m_moveGestureCrossedThreshold,
                                              m_moveGestureCanceled);
            } else if (m_moveGestureCrossedThreshold && !m_moveGestureCanceled) {
                canvas->notifyNodePositionChanged(m_nodeId, pos());
            }
        }
        m_moveGestureCandidate = false;
        m_moveGestureCanceled = false;
        m_moveGestureCrossedThreshold = false;
        event->accept();
        return;
    }
    QGraphicsItem::mouseReleaseEvent(event);
    if (m_movedDuringDrag) {
        m_movedDuringDrag = false;
        QGraphicsScene* currentScene = scene();
        FlowCanvas* canvas = currentScene ? qobject_cast<FlowCanvas*>(currentScene->parent()) : nullptr;
        if (canvas) {
            canvas->notifyNodePositionChanged(m_nodeId, pos());
        }
    }
}

// ========== FlowConnectionItem ==========

FlowConnectionItem::FlowConnectionItem(FlowNodeItem* fromNode, const QString& fromPortId, FlowNodeItem* toNode,
                                       const QString& toPortId, const QString& edgeType, QGraphicsItem* parent)
    : QGraphicsItem(parent), m_fromNode(fromNode), m_toNode(toNode), m_fromPortId(fromPortId), m_toPortId(toPortId),
      m_edgeType(edgeType) {
    setZValue(0);
    // 连线可被点选（配合 shape() 加粗命中区 + Delete/右键删除）。
    setFlag(QGraphicsItem::ItemIsSelectable, true);
    setAcceptHoverEvents(true);
    setToolTip(QStringLiteral("%1.%2 → %3.%4 (%5)")
                   .arg(fromNode ? fromNode->nodeId() : QString(), fromPortId, toNode ? toNode->nodeId() : QString(),
                        toPortId, edgeType));
    updatePath();
}

FlowConnectionItem::~FlowConnectionItem() = default;

QString FlowConnectionItem::fromNodeId() const {
    return m_fromNode ? m_fromNode->nodeId() : QString();
}

QString FlowConnectionItem::toNodeId() const {
    return m_toNode ? m_toNode->nodeId() : QString();
}

bool FlowConnectionItem::isValid() const {
    return m_fromNode && m_toNode && m_fromNode->scene() == scene() && m_toNode->scene() == scene();
}

void FlowConnectionItem::setLoopBackEdge(bool loopBack) {
    if (m_loopBackEdge == loopBack)
        return;
    // 循环标记会扩大 boundingRect，先通知场景。
    prepareGeometryChange();
    m_loopBackEdge = loopBack;
    update();
}

Qt::PenStyle FlowConnectionItem::strokeStyle() const {
    // 数据边实线；控制边与循环回边一律虚线（回边另加颜色与循环标记）。
    return (isControlEdge() || m_loopBackEdge) ? Qt::DashLine : Qt::SolidLine;
}

QString FlowConnectionItem::loopBackMarkerText() {
    return QStringLiteral("LOOP");
}

QRectF FlowConnectionItem::boundingRect() const {
    if (m_path.isEmpty()) {
        return QRectF();
    }
    // B5.1：回边的循环徽标绘制在中点上方，需额外留出上下左右空间。
    const qreal margin = m_loopBackEdge ? 34.0 : 10.0;
    return m_path.boundingRect().adjusted(-margin, -margin, margin, margin);
}

QPainterPath FlowConnectionItem::shape() const {
    if (m_path.isEmpty()) {
        return QPainterPath();
    }
    // 沿连线路径加粗命中区（12px），让细连线更易被点中选中/删除。
    QPainterPathStroker stroker;
    stroker.setWidth(12.0);
    stroker.setCapStyle(Qt::RoundCap);
    stroker.setJoinStyle(Qt::RoundJoin);
    return stroker.createStroke(m_path);
}

void FlowConnectionItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) {
    Q_UNUSED(option)
    Q_UNUSED(widget)

    const bool isDark = scene() && scene()->backgroundBrush().color().lightness() <= 128;
    QColor strokeColor = connectionColor(scene());
    if (m_loopBackEdge)
        strokeColor = isDark ? QColor("#FBBF24") : QColor("#B45309");

    // 选中连线的视觉反馈：加粗并使用高对比强调色（浅色/深色主题均保持清晰辨识）。
    const bool selected = isSelected();
    const qreal penWidth = selected ? 3.5 : 2.0;
    if (selected) {
        if (m_loopBackEdge)
            strokeColor = isDark ? QColor("#FDE047") : QColor("#92400E");
        else
            strokeColor = isDark ? QColor("#38BDF8") : QColor("#0078D7");
    }

    painter->setPen(QPen(strokeColor, penWidth, strokeStyle(), Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(m_path);
    drawConnectionArrow(painter, m_path, strokeColor);

    // B5.1：循环回边 = 虚线 + 箭头 + 循环标记徽标。
    if (m_loopBackEdge && !m_path.isEmpty()) {
        const QPointF midPoint = m_path.pointAtPercent(0.5);
        QFont badgeFont = painter->font();
        badgeFont.setPointSize(8);
        badgeFont.setBold(true);
        painter->setFont(badgeFont);
        const QString marker = loopBackMarkerText();
        const qreal badgeWidth = static_cast<qreal>(painter->fontMetrics().horizontalAdvance(marker)) + 16.0;
        const QRectF badgeRect(midPoint.x() - badgeWidth / 2.0, midPoint.y() - 24.0, badgeWidth, 18.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(strokeColor);
        painter->drawRoundedRect(badgeRect, 9.0, 9.0);
        painter->setPen(QColor("#FFFFFF"));
        painter->drawText(badgeRect, Qt::AlignCenter, marker);
    }
}

void FlowConnectionItem::updatePath() {
    QPainterPath newPath;

    if (m_fromNode && m_toNode) {
        QGraphicsScene* nodeScene = m_fromNode->scene();
        const bool nodesShareScene = nodeScene && nodeScene == m_toNode->scene();
        const bool itemSceneMatches = !scene() || scene() == nodeScene;
        if (nodesShareScene && itemSceneMatches) {
            QPointF start = m_fromNode->scenePos() + m_fromNode->outputPortPos(m_fromPortId);
            QPointF end = m_toNode->scenePos() + m_toNode->inputPortPos(m_toPortId);
            newPath = connectionPath(start, end);
        }
    }

    prepareGeometryChange();
    m_path = newPath;
    update();
}

} // namespace DeepLux
