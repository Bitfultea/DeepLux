#pragma once

#include "core/engine/FlowGraphAnalyzer.h"
#include "core/manager/PluginManager.h"
#include "deeplux/DataContract.h"

#include <QContextMenuEvent>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QKeyEvent>
#include <QMap>
#include <QMutex>
#include <QObject>
#include <QPainterPath>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QSet>
#include <QWidget>

class QToolButton;
class QResizeEvent;
class QWheelEvent;

namespace DeepLux {

class FlowNodeItem;
class FlowConnectionItem;
class Project;
struct ModuleConnection;

/**
 * @brief 流程画布
 *
 * 显示和编辑模块流程图。端口使用字符串 ID（来自 PortSpec），
 * 连接按完整 4 元组（源/源端口/目标/目标端口）管理。
 */
class FlowCanvas : public QGraphicsView {
    Q_OBJECT

public:
    enum class LayoutMode {
        Full,      // 重新计算 X（lane）与 Y（rank）
        Normalize, // 仅按 rank 对齐 Y，保留有效 X
    };

    explicit FlowCanvas(QWidget* parent = nullptr);
    ~FlowCanvas() override;

    // 节点操作
    QString addNode(const QString& moduleId, const QString& name, const QPointF& pos,
                    const QString& instanceId = QString());
    void removeNode(const QString& nodeId);
    void clearNodes();
    void loadFromProject(Project* project);
    // 绑定/解绑写回目标工程；不存在全局回退。
    void setProject(Project* project);
    Project* attachedProject() const {
        return m_project.data();
    }

    // 按执行计划布局（只移动现有节点，不重建、不改变选择）
    void applyExecutionLayout(const FlowOrderPlan& plan, LayoutMode mode);
    /// B5.1：把计划里的控制流元数据（branchLabel / loopBackEdges）投射到画布项。
    /// 只改变绘制状态，不新建/删除节点或连线，也不改变命中区域。
    void applyControlFlowVisuals(const FlowOrderPlan& plan);
    // 节点拖动结束后的写回入口（FlowNodeItem 调用）
    void notifyNodePositionChanged(const QString& nodeId, const QPointF& pos);

    // 连接操作（字符串端口 ID）
    void addConnection(const QString& fromNodeId, const QString& fromPortId, const QString& toNodeId,
                       const QString& toPortId, const QString& edgeType = QStringLiteral("data"));
    void removeConnection(const QString& fromNodeId, const QString& fromPortId, const QString& toNodeId,
                          const QString& toPortId);
    void clearConnections();
    QString resolveConnectionEdgeType(const ModuleConnection& connection) const;

    // 查询
    QStringList nodeIds() const;
    FlowNodeItem* nodeItem(const QString& nodeId) const;
    QList<FlowNodeItem*> getOrderedModules() const;
    void refreshNodePorts(const QString& nodeId, const QList<PortSpec>& inputs, const QList<PortSpec>& outputs);

    // 按 ID 选择节点（程序化调用）
    void selectNode(const QString& nodeId);
    void setNodeExecutionState(const QString& nodeId, const QString& status, const QString& timeText);
    void fitCanvasToView();
    void setCanvasExpanded(bool expanded);
    bool isCanvasExpanded() const {
        return m_canvasExpanded;
    }
    // 弹出独立窗口（Phase 4）：浮动工具条按钮文案随状态切换（独立窗口 ⇄ 归位）。
    void setPopOutActive(bool active);

    // 端口兼容性检查
    static bool portsCompatible(const PortSpec& fromPort, const PortSpec& toPort);
    /// 判断新增 from→to 数据边是否会形成数据环（to 已能经由数据边到达 from）。
    /// 替换连线前用它守卫，避免先删旧有效边再加非法新边把工程拖入无效状态。
    static bool dataEdgeWouldCreateCycle(const QList<ModuleConnection>& connections, const QString& fromId,
                                         const QString& toId);
    static bool quantizeNodePosition(const QPointF& position, QPoint* quantized);

signals:
    void nodeAdded(const QString& nodeId);
    void nodeRemoved(const QString& nodeId);
    void nodeSelected(const QString& nodeId);
    void connectionCreated(const QString& fromId, const QString& toId);
    void connectionRemoved(const QString& fromId, const QString& toId);
    void connectionRequest(const QString& fromId, const QString& fromPort, const QString& toId, const QString& toPort);
    void nodePositionChanged(const QString& nodeId, const QPointF& pos);
    void nodeMoveStarted(const QString& nodeId, const QPointF& visualPosition);
    void nodeMoveFinished(const QString& nodeId, const QPointF& startVisualPosition, const QPointF& finalVisualPosition,
                          bool crossedDragThreshold, bool canceled);
    void editRejected(const QString& reason);
    void pluginDropRequested(const QString& pluginId, const QPointF& scenePosition);
    void expandToggled(bool expanded);
    // 点击「独立窗口/归位」按钮：MainWindow 负责 reparent 到 DetachableHostWindow 或归位。
    void popOutClicked();

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    // 连线选中后按 Delete/Backspace 删除；右键连线弹删除菜单。
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    friend class FlowNodeItem;
    void removeConnectionsForNode(const QString& nodeId);
    bool hasMoveFinishedHandler() const;
    void repositionOverlayToolbar();

public:
    /// 连接键规则（B5.1 提升为 public static）：与 FlowGraphAnalyzer / RunEngine
    /// 生成 FlowOrderPlan::loopBackEdges 的规范键完全一致
    /// —— from + 0x1F + to + 0x1F + fromPort + 0x1F + toPort。
    /// 画布去重与循环回边判定共用这唯一一条规则，禁止另造第二套。
    static QString connectionKey(const ModuleConnection& connection);
    static QString connectionKey(const QString& fromId, const QString& fromPort, const QString& toId,
                                 const QString& toPort);

    void updateConnectionsForNode(const QString& nodeId);
    void applyTheme(bool isDark);
    void showDragLine(const QPointF& start, const QPointF& end);
    void hideDragLine();

    QGraphicsScene* m_scene;
    QMap<QString, FlowNodeItem*> m_nodes;
    QList<FlowConnectionItem*> m_connections;
    QSet<QString> m_connectionKeys;

    QString m_nextNodeId;
    int m_nodeCounter = 0;
    bool m_loadingProject = false;
    bool m_syncingFromProject = false;
    QPointer<Project> m_project;             // loadFromProject 绑定的工程（可为空）
    bool m_applyingLayout = false;           // 程序化布局期间抑制拖动写回
    QGraphicsPathItem* m_dragLine = nullptr; // P1-fix: 场景级临时拖线
    QSet<QString> m_loopBackEdgeKeys;        // B5.1：当前计划的回边规范键，供新增连线复用
    QWidget* m_overlayToolbar = nullptr;
    QToolButton* m_fitViewBtn = nullptr;
    QToolButton* m_expandBtn = nullptr;
    QToolButton* m_popOutBtn = nullptr;
    bool m_canvasExpanded = false;
    bool m_isDarkTheme = false;
};

/**
 * @brief 流程节点项
 */
class FlowNodeItem : public QGraphicsItem {
public:
    explicit FlowNodeItem(const QString& nodeId, const QString& name, const QString& moduleId,
                          QGraphicsItem* parent = nullptr);

    QString nodeId() const {
        return m_nodeId;
    }
    QString moduleId() const {
        return m_moduleId;
    }
    QString name() const {
        return m_name;
    }
    void setName(const QString& name);
    void setExecutionState(const QString& status, const QString& timeText);
    QString executionStatus() const {
        return m_status;
    }
    QString executionTimeText() const {
        return m_timeText;
    }

    // 端口声明
    void setPortSpecs(const QList<PortSpec>& inputs, const QList<PortSpec>& outputs);
    const QList<PortSpec>& inputPortSpecs() const {
        return m_inputPortSpecs;
    }
    const QList<PortSpec>& outputPortSpecs() const {
        return m_outputPortSpecs;
    }

    // 端口位置（按端口 ID 查找）
    QPointF inputPortPos(const QString& portId) const;
    QPointF outputPortPos(const QString& portId) const;
    QPointF inputPortPos(int index) const;
    QPointF outputPortPos(int index) const;
    int inputPortCount() const {
        return m_inputPortSpecs.size();
    }
    int outputPortCount() const {
        return m_outputPortSpecs.size();
    }

    // 端口命中测试
    QString inputPortAt(const QPointF& pos) const;
    QString outputPortAt(const QPointF& pos) const;

    // 结果分组：secondary 输出端口默认收起进「+N ▸」入口，点击可展开/收起。
    void setResultsExpanded(bool expanded);
    bool resultsExpanded() const {
        return m_resultsExpanded;
    }
    /// 命中「+N ▸ / 收起」入口时返回非空标识（供 mousePress 区分端口拖拽与展开切换）
    QString resultsExpanderAt(const QPointF& pos) const;
    /// 连线增删后按当前连通性重算卡片尺寸与几何（已连接的 secondary 强制可见会改变可见端口数）。
    void refreshAfterConnectionChange();

    // 视觉状态
    void setDisabledVisual(bool disabled) {
        m_disabledVisual = disabled;
        update();
    }
    void setBreakpointVisual(bool bp) {
        m_breakpointVisual = bp;
        update();
    }
    void setHighlightCompatible(bool on) {
        m_highlightCompatible = on;
        update();
    }
    bool isDisabledVisual() const {
        return m_disabledVisual;
    }
    bool hasBreakpointVisual() const {
        return m_breakpointVisual;
    }
    bool isCompatibleHighlighted() const {
        return m_highlightCompatible;
    }

    /// B5.1：控制分支标签（true/false/body/done/branch），由 FlowOrderNode::branchLabel 驱动。
    void setBranchLabel(const QString& label);
    QString branchLabel() const {
        return m_branchLabel;
    }

    QRectF boundingRect() const override;
    /// B5.1：命中区域固定为「节点 + 端口标签」的原始矩形，分支徽标画在其上方，
    /// 不得因为徽标扩大 boundingRect 而改变鼠标命中/选择行为。
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget = nullptr) override;

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseMoveEvent(QGraphicsSceneMouseEvent* event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent* event) override;
    void hoverMoveEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    friend class FlowCanvas;
    void alignToProjectPosition();

    QString m_nodeId;
    QString m_moduleId;
    QString m_name;

    qreal m_width = 220;
    qreal m_height = 64;
    QList<PortSpec> m_inputPortSpecs;
    QList<PortSpec> m_outputPortSpecs;

    // 结果分组状态与辅助（secondary 输出默认收起，已有连接的强制可见）
    bool m_resultsExpanded = false;
    mutable QList<PortSpec> m_cachedVisibleOutputSpecs;
    mutable int m_cachedUnconnectedSecondaryCount = 0;
    mutable bool m_outputPortCacheDirty = true;
    void ensureOutputPortCache() const;
    QList<PortSpec> visibleOutputSpecs() const; // 展开=全部；收起=primary/control + 已连接的 secondary
    int unconnectedSecondaryCount() const;      // 未连接的 secondary 数量（决定是否有可展开/收起项）
    int collapsedSecondaryCount() const;        // 当前被收起的 secondary 数量（"+N ▸"的 N）
    bool hasResultsExpander() const;            // 是否应显示「+N ▸ / 收起」入口
    void recalcGeometry();                      // 按可见端口数重算 m_width / m_height
    QRectF resultsExpanderRect() const;         // 「+N ▸ / 收起」入口命中矩形（节点本地坐标）
    bool isOutputPortConnected(const QString& portId) const; // 该输出端口是否有活跃连线

    QString m_status;
    QString m_timeText;
    QString m_branchLabel; // B5.1：控制分支标签（空 = 主链/普通数据节点）
    bool m_disabledVisual = false;
    bool m_breakpointVisual = false;
    bool m_highlightCompatible = false;

    // 拖线状态
    bool m_draggingConnection = false;
    bool m_movedDuringDrag = false;
    bool m_moveGestureCandidate = false;
    bool m_moveGestureCanceled = false;
    bool m_moveGestureCrossedThreshold = false;
    QPoint m_movePressScreenPos;
    QPointF m_movePressScenePos;
    QPointF m_movePressVisualPos;
    QString m_dragFromPortId;
    QPointF m_dragCurrentPos;
    QString m_highlightedTargetId; // 用节点 ID 追踪高亮目标，避免拖拽期间目标被删导致悬空指针
};

/**
 * @brief 流程连接项
 */
class FlowConnectionItem : public QGraphicsItem {
public:
    explicit FlowConnectionItem(FlowNodeItem* fromNode, const QString& fromPortId, FlowNodeItem* toNode,
                                const QString& toPortId, const QString& edgeType = QStringLiteral("data"),
                                QGraphicsItem* parent = nullptr);
    ~FlowConnectionItem() override;

    QString fromNodeId() const;
    QString toNodeId() const;
    QString fromPortId() const {
        return m_fromPortId;
    }
    QString toPortId() const {
        return m_toPortId;
    }
    QString edgeType() const {
        return m_edgeType;
    }
    bool isControlEdge() const {
        return m_edgeType == QLatin1String("control");
    }

    /// B5.1：循环回边（FlowOrderPlan::loopBackEdges）使用虚线 + 箭头 + 循环标记。
    void setLoopBackEdge(bool loopBack);
    bool isLoopBackEdge() const {
        return m_loopBackEdge;
    }
    Qt::PenStyle strokeStyle() const;
    static QString loopBackMarkerText();

    QRectF boundingRect() const override;
    /// 沿连线路径加粗的命中区域，比细线本身更易点中选中/删除。
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget = nullptr) override;

    void updatePath();
    bool isValid() const;

private:
    FlowNodeItem* m_fromNode;
    FlowNodeItem* m_toNode;
    QString m_fromPortId;
    QString m_toPortId;
    QString m_edgeType;
    bool m_loopBackEdge = false; // B5.1：由规范键命中 FlowOrderPlan::loopBackEdges
    QPainterPath m_path;
};

} // namespace DeepLux
