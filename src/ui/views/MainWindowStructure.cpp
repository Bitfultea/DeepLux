#include "../ThemeManager.h"
#include "../bridge/TerminalBridge.h"
#include "../controllers/DataSourceDisplayController.h"
#include "../controllers/FlowLayoutCoordinator.h"
#include "../controllers/ProcessTreeController.h"
#include "../dialogs/AgentSettingsDialog.h"
#include "../dialogs/KnowledgeBaseDialog.h"
#include "../dialogs/LoginDialog.h"
#include "../dialogs/SamAnnotatorDialog.h"
#include "../display/3d/Viewport3DContent.h"
#include "../display/DisplayManager.h"
#include "../display/ImageRefreshCoalescer.h"
#include "../panels/DataSourcePanel.h"
#include "../widgets/AgentActionLogWidget.h"
#include "../widgets/AgentChatPanel.h"
#include "../widgets/AppIconProvider.h"
#include "../widgets/FlowCanvas.h"
#include "../widgets/HImageWidget.h"
#include "../widgets/LogCountBadge.h"
#include "../widgets/ModuleInspectorPanel.h"
#include "../widgets/PanelCornerOverlay.h"
#include "../widgets/PluginDragPayload.h"
#include "../widgets/TerminalWidget.h"
#include "../widgets/ToolBox.h"
#include "../widgets/TopArcDecoration.h"
#include "../widgets/UiDelegates.h"
#include "../widgets/ViewportWidget.h"
#include "CameraSetView.h"
#include "CommunicationSetView.h"
#include "GlobalVarView.h"
#include "MainWindow.h"
#include "MainWindowInternal.h"
#include "SplashScreen.h"
#include "SystemParamView.h"
#include "core/agent/AgentActor.h"
#include "core/agent/AgentAuditLog.h"
#include "core/agent/AgentController.h"
#include "core/agent/AnnotationSessionExport.h"
#include "core/agent/AnnotationSessionOpen.h"
#include "core/agent/OpenAILLMClient.h"
#include "core/agent/ToolSchema.h"
#include "core/base/ModuleBase.h"
#include "core/common/ConfigWidgetHelper.h"
#include "core/common/Logger.h"
#include "core/common/UserManager.h"
#include "core/config/SystemConfig.h"
#include "core/device/CameraManager.h"
#include "core/display/DisplayData.h"
#include "core/display/IDisplayPort.h"
#include "core/engine/FlowExecutionService.h"
#include "core/engine/RunEngine.h"
#include "core/geometry/MeasurementData.h"
#include "core/interface/IModule.h"
#include "core/io/PlyLoader.h"
#include "core/io/TiffLoader.h"
#include "core/manager/ConfigManager.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Annotation.h"
#include "core/model/DataSource.h"
#include "core/model/ImageData.h"
#include "core/model/Project.h"
#include "core/model/ProjectTreeSync.h"
#include "core/platform/PathUtils.h"

#include <Eigen/Geometry>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBrush>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QCursor>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSizePolicy>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUndoCommand>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>

namespace DeepLux {

using namespace MainWindowDetail;

namespace {

/**
 * @brief 命令应用期间抑制协调器的自动布局。
 *
 * suppressAutoLayout(true) 会取消在途布局；解除后不自动补跑，因此命令内
 * 显式恢复的坐标不会被后续 Full 布局覆盖。
 */
class AutoLayoutSuppressionGuard {
public:
    explicit AutoLayoutSuppressionGuard(FlowLayoutCoordinator* coordinator) : m_coordinator(coordinator) {
        if (m_coordinator) {
            m_wasSuppressed = m_coordinator->autoLayoutSuppressed();
            if (!m_wasSuppressed) {
                m_coordinator->suppressAutoLayout(true);
            }
        }
    }

    ~AutoLayoutSuppressionGuard() {
        if (m_coordinator && !m_wasSuppressed) {
            m_coordinator->suppressAutoLayout(false);
        }
    }

    Q_DISABLE_COPY(AutoLayoutSuppressionGuard)

private:
    QPointer<FlowLayoutCoordinator> m_coordinator;
    bool m_wasSuppressed = false;
};

} // namespace

// ========== ReorderLinearChainCommand ==========

ReorderLinearChainCommand::ReorderLinearChainCommand(
    MainWindow* window, Project* project, const FlowGraphCandidate& before, const FlowGraphCandidate& after,
    const QHash<QString, QPoint>& beforePositions, const QHash<QString, QPoint>& afterPositions,
    const FlowOrderPlan& beforePlan, const FlowOrderPlan& afterPlan, const QUuid& sessionToken,
    const QString& beforeFingerprint, const QString& afterFingerprint, bool* firstRedoCommitted, QUndoCommand* parent)
    : QUndoCommand(parent), m_window(window), m_project(project), m_before(before), m_after(after),
      m_beforePositions(beforePositions), m_afterPositions(afterPositions), m_beforePlan(beforePlan),
      m_afterPlan(afterPlan), m_sessionToken(sessionToken), m_beforeFingerprint(beforeFingerprint),
      m_afterFingerprint(afterFingerprint), m_firstRedoCommitted(firstRedoCommitted) {
    setText(QCoreApplication::translate("MainWindow", "调整流程顺序"));
}

bool ReorderLinearChainCommand::applyCandidate(const FlowGraphCandidate& candidate,
                                               const QHash<QString, QPoint>& positions, const FlowOrderPlan& plan,
                                               const QString& expectedFingerprint, QString* error) {
    if (!m_window || !m_project) {
        if (error) {
            *error = QStringLiteral("Structure command lost its window or project");
        }
        return false;
    }
    Project* project = m_project.data();

    AutoLayoutSuppressionGuard suppression(m_window->m_flowLayoutCoordinator);

    QString transactionError;
    if (!project->applyStructureTransaction(candidate, StructureEditOrigin::Gui, &transactionError)) {
        if (error) {
            *error = transactionError;
        }
        return false;
    }
    if (project->structureFingerprint() != expectedFingerprint) {
        if (error) {
            *error = QStringLiteral("Structure fingerprint mismatch after transaction");
        }
        return false;
    }

    m_window->refreshAfterStructureTransaction(plan, positions);
    return true;
}

void ReorderLinearChainCommand::redo() {
    if (!m_window || !m_project) {
        setObsolete(true);
        return;
    }
    Project* project = m_project.data();
    if (project->sessionToken() != m_sessionToken || project->structureFingerprint() != m_beforeFingerprint) {
        // 外部结构编辑使候选失效：只标记 obsolete，绝不覆盖后续编辑。
        setObsolete(true);
        return;
    }

    QString error;
    if (!applyCandidate(m_after, m_afterPositions, m_afterPlan, m_afterFingerprint, &error)) {
        m_window->reportStructureEditError(error);
        setObsolete(true);
        return;
    }

    if (m_firstRedo) {
        if (m_firstRedoCommitted) {
            *m_firstRedoCommitted = true;
        }
        m_firstRedo = false;
        m_firstRedoCommitted = nullptr; // 局部完成标记在 push 返回后失效，不得再写。
    }
}

void ReorderLinearChainCommand::undo() {
    if (!m_window || !m_project) {
        setObsolete(true);
        return;
    }
    Project* project = m_project.data();
    if (project->sessionToken() != m_sessionToken || project->structureFingerprint() != m_afterFingerprint) {
        setObsolete(true);
        return;
    }

    QString error;
    if (!applyCandidate(m_before, m_beforePositions, m_beforePlan, m_beforeFingerprint, &error)) {
        m_window->reportStructureEditError(error);
        setObsolete(true);
    }
}

// ========== B3：流程树拖动、事务刷新与跨栈撤销失效 ==========

#ifdef DEEPLUX_BUILD_TESTS
QString MainWindow::lastStructureError() const {
    return m_lastStructureError;
}

void MainWindow::setInvalidateNextReorderForTest(bool enabled) {
    m_invalidateNextReorderForTest = enabled;
}

QString MainWindow::reorderProcessTreeForTest(int sourceRow, int insertRow) {
    return handleProcessTreeReorder(sourceRow, insertRow);
}
#endif

void MainWindow::reportStructureEditError(const QString& error) {
    m_lastStructureError = error;
    if (error.isEmpty()) {
        return;
    }
    Logger::instance().warning(error, "Flow");
    if (statusBar()) {
        statusBar()->showMessage(error, 5000);
    }
    emit structureEditFailed(error);
}

void MainWindow::invalidateReorderCommands(StructureEditOrigin origin, Project* project) {
    if (origin == StructureEditOrigin::Gui || !project || !m_paramUndoStack) {
        return;
    }
    const QString currentFingerprint = project->structureFingerprint();
    for (int i = 0; i < m_paramUndoStack->count(); ++i) {
        const QUndoCommand* stored = m_paramUndoStack->command(i);
        QUndoCommand* command = const_cast<QUndoCommand*>(stored);
        if (auto* reorder = dynamic_cast<ReorderLinearChainCommand*>(command)) {
            if (currentFingerprint != reorder->beforeFingerprint() &&
                currentFingerprint != reorder->afterFingerprint()) {
                reorder->setObsolete(true);
            }
        }
    }
}

FlowGraphCatalog MainWindow::currentStructureCatalog() const {
    Project* project = ProjectManager::instance().currentProject();
    FlowGraphCatalog catalog;
    if (!project) {
        return catalog;
    }
    if (m_flowLayoutCoordinator) {
        return m_flowLayoutCoordinator->catalogForProject(*project);
    }
    // 回退：与 setupMainLayout 中注入的 catalogProvider 使用同一来源。
    for (const ModuleInstance& instance : project->modules()) {
        IModule* module = m_flowModules.value(instance.id, nullptr);
        if (!module) {
            continue;
        }
        FlowGraphModule graphModule;
        graphModule.instanceId = instance.id;
        graphModule.flowType = module->flowControlType();
        graphModule.inputPorts = module->inputPorts();
        graphModule.outputPorts = module->outputPorts();
        catalog.modules.append(graphModule);
    }
    return catalog;
}

FlowOrderPlan MainWindow::currentStructurePlan() const {
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return FlowOrderPlan();
    }
    if (m_flowLayoutCoordinator) {
        const FlowOrderPlan& cached = m_flowLayoutCoordinator->currentPlan();
        if (cached.valid && cached.displayOrder.size() == project->modules().size()) {
            return cached;
        }
        return m_flowLayoutCoordinator->planForProject(*project);
    }

    const FlowGraphCatalog catalog = currentStructureCatalog();
    QString normalizeError;
    const QList<ModuleConnection> normalized =
        FlowGraphAnalyzer::normalizeConnections(catalog, project->connections(), &normalizeError);
    if (!normalizeError.isEmpty()) {
        return FlowOrderPlan();
    }
    QStringList moduleOrder;
    moduleOrder.reserve(project->modules().size());
    for (const ModuleInstance& instance : project->modules()) {
        moduleOrder.append(instance.id);
    }
    return FlowGraphAnalyzer::analyze(catalog, normalized, moduleOrder);
}

QStringList MainWindow::currentDisplayOrder() const {
    QStringList ids;
    if (!m_processTreeController) {
        return ids;
    }
    for (int i = 0; i < m_processTreeController->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_processTreeController->topLevelItem(i);
        if (!item) {
            continue;
        }
        const QString id = item->data(0, Qt::UserRole + 1).toString();
        if (!id.isEmpty()) {
            ids.append(id);
        }
    }
    return ids;
}

QHash<QString, QPoint> MainWindow::captureModulePositions() const {
    QHash<QString, QPoint> positions;
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return positions;
    }
    for (const ModuleInstance& instance : project->modules()) {
        positions.insert(instance.id, QPoint(instance.posX, instance.posY));
    }
    return positions;
}

void MainWindow::refreshAfterStructureTransaction(const FlowOrderPlan& plan, const QHash<QString, QPoint>& positions) {
    // 防重入：syncModulesToRunEngine 等间接路径不得递归触发刷新。
    if (m_refreshingStructure) {
        return;
    }
    m_refreshingStructure = true;
    struct RefreshGuard {
        bool* flag;
        ~RefreshGuard() {
            *flag = false;
        }
    } guard{&m_refreshingStructure};

    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return;
    }

    // 1) 流程树按 displayOrder 排序
    if (m_processTreeController && plan.valid) {
        m_processTreeController->applyExecutionOrder(plan.displayOrder);
    }

    // 2) 画布连线按事务后的连接重建；3) 位置快照恢复
    if (m_flowCanvas) {
        const bool previousSyncing = m_flowCanvas->m_syncingFromProject;
        m_flowCanvas->m_syncingFromProject = true;
        m_flowCanvas->clearConnections();
        for (const ModuleConnection& connection : project->connections()) {
            const QString fromPort = connection.fromPort.isEmpty() ? QStringLiteral("image") : connection.fromPort;
            const QString toPort = connection.toPort.isEmpty() ? QStringLiteral("image") : connection.toPort;
            const QString edgeType = connection.edgeType.isEmpty() ? QStringLiteral("data") : connection.edgeType;
            m_flowCanvas->addConnection(connection.fromModuleId, fromPort, connection.toModuleId, toPort, edgeType);
        }
        m_flowCanvas->m_syncingFromProject = previousSyncing;

        for (auto it = positions.constBegin(); it != positions.constEnd(); ++it) {
            if (FlowNodeItem* item = m_flowCanvas->nodeItem(it.key())) {
                item->setPos(QPointF(it.value()));
            }
            project->setModulePosition(it.key(), it.value().x(), it.value().y());
        }
    }

    // 结构变化后的结果失效：仅无显式连接（线性链表按行序传递数据）时全链标脏；
    // 显式连线图的数据依赖由连线增删精确按目标下游 markModuleDirty，重排不清空上游计时。
    if (project->connections().isEmpty()) {
        for (const ModuleInstance& instance : project->modules()) {
            markModuleDirty(instance.id);
        }
    }

    // 4) + 5) 引擎同步：顺序只由 Project 模块顺序与连接决定。
    m_modulesNeedSync = true;
    syncModulesToRunEngine();
}

QString MainWindow::handleProcessTreeReorder(int sourceRow, int insertRow) {
    m_lastStructureError.clear();

    Project* project = ProjectManager::instance().currentProject();
    if (!project || !m_processTreeController || !m_paramUndoStack) {
        return tr("无法重排流程：工程或流程树未就绪");
    }

    const QStringList displayIds = currentDisplayOrder();
    if (sourceRow < 0 || sourceRow >= displayIds.size()) {
        return tr("无法重排流程：源节点无效");
    }
    const int targetRow = qBound(0, insertRow, displayIds.size());

    const FlowOrderPlan plan = currentStructurePlan();
    if (!plan.valid) {
        return tr("无法重排流程：执行计划无效");
    }

    // 校验失败时按当前 displayOrder 复位流程树；校验阶段未改动画布连线。
    const auto restoreView = [this, &plan]() {
        if (m_processTreeController && plan.valid) {
            m_processTreeController->applyExecutionOrder(plan.displayOrder);
        }
    };

    const QString sourceId = displayIds.at(sourceRow);
    const FlowOrderNode* sourceNode = nullptr;
    QString beforeBranchLabel;
    const auto labelOf = [&plan](const QString& id) {
        for (const FlowOrderNode& node : plan.nodes) {
            if (node.instanceId == id) {
                return node.branchLabel;
            }
        }
        return QString();
    };
    for (const FlowOrderNode& node : plan.nodes) {
        if (node.instanceId == sourceId) {
            sourceNode = &node;
            break;
        }
    }
    if (!sourceNode) {
        return tr("无法重排流程：源节点不在执行计划中");
    }
    beforeBranchLabel = labelOf(sourceId);

    // 规则 2：控制分支同层换序拒绝。
    if (!beforeBranchLabel.isEmpty()) {
        restoreView();
        return tr("分支顺序由控制边决定，请调整连线");
    }

    QStringList withoutSource = displayIds;
    withoutSource.removeAt(sourceRow);
    int finalInsert = targetRow > sourceRow ? targetRow - 1 : targetRow;
    finalInsert = qBound(0, finalInsert, withoutSource.size());

    const QString beforeId = finalInsert > 0 ? withoutSource.at(finalInsert - 1) : QString();
    const QString afterId = finalInsert < withoutSource.size() ? withoutSource.at(finalInsert) : QString();
    const int beforeRank = beforeId.isEmpty() ? -1 : plan.rankOf(beforeId);
    const int afterRank = afterId.isEmpty() ? -1 : plan.rankOf(afterId);
    const bool sameLayer = beforeRank == sourceNode->rank || afterRank == sourceNode->rank;

    if (!labelOf(beforeId).isEmpty() || !labelOf(afterId).isEmpty()) {
        restoreView();
        return tr("分支顺序由控制边决定，请调整连线");
    }

    QStringList newDisplayIds = withoutSource;
    newDisplayIds.insert(finalInsert, sourceId);
    if (newDisplayIds == displayIds) {
        return QString(); // 顺序未变，无需事务
    }

    // before 快照：模块顺序、连接声明顺序、位置、指纹、会话与计划。
    FlowGraphCandidate before;
    before.orderedIds.reserve(project->modules().size());
    for (const ModuleInstance& instance : project->modules()) {
        before.orderedIds.append(instance.id);
    }
    before.connections = project->connections();
    const QHash<QString, QPoint> beforePositions = captureModulePositions();
    const QString beforeFingerprint = project->structureFingerprint();

    // 构造候选（只读，不修改 Project）。
    FlowGraphCandidate after;
    QString candidateError;
    if (sameLayer) {
        // 规则 1：同层相互独立节点换序，只调整模块顺序，连接保持不变。
        after.orderedIds = newDisplayIds;
        after.connections = project->connections();
    } else if (!FlowGraphAnalyzer::buildReorderedCandidate(*project, newDisplayIds, &after, &candidateError)) {
        // 规则 5：其他跨层拖动拒绝，树/画布复位并提示，不入撤销栈。
        restoreView();
        const QString message = candidateError.isEmpty() ? tr("执行顺序由连接决定，请调整连线") : candidateError;
        reportStructureEditError(message);
        return message;
    }

    // 只读校验：端口/重复边/无环/控制结构/线性链端口模式。
    const FlowGraphCatalog catalog = currentStructureCatalog();
    FlowOrderPlan afterPlan;
    QString validationError;
    if (!FlowGraphAnalyzer::validateCandidate(catalog, after, &afterPlan, &validationError)) {
        restoreView();
        const QString message = validationError.isEmpty() ? tr("执行顺序由连接决定，请调整连线") : validationError;
        reportStructureEditError(message);
        return message;
    }

    // 位置快照：命令期间抑制自动布局，坐标原样保留并随 undo/redo 恢复。
    const QHash<QString, QPoint> afterPositions = beforePositions;
    const QString afterFingerprint = Project::structureFingerprintFor(after.orderedIds, after.connections);

    bool firstRedoCommitted = false;
    auto* command = new ReorderLinearChainCommand(this, project, before, after, beforePositions, afterPositions, plan,
                                                  afterPlan, project->sessionToken(), beforeFingerprint,
                                                  afterFingerprint, &firstRedoCommitted);

#ifdef DEEPLUX_BUILD_TESTS
    // 测试注入：模拟 push 之前发生的外部结构编辑（仅交换连接声明顺序即可改变指纹），
    // 使 redo() 的 session + 指纹校验失败，命令 obsolete 且零残留。
    if (m_invalidateNextReorderForTest) {
        m_invalidateNextReorderForTest = false;
        QList<ModuleConnection> rotated = project->connections();
        if (rotated.size() >= 2) {
            rotated.move(0, rotated.size() - 1);
            project->setConnections(rotated);
        }
    }
#endif

    m_paramUndoStack->push(command); // 首次 redo() 是唯一的事务提交
    if (!firstRedoCommitted) {
        // redo 失败时命令已 setObsolete 并被 QUndoStack 删除；工程与撤销栈均无残留。
        restoreView();
        const QString message =
            m_lastStructureError.isEmpty() ? tr("结构校验失败，流程顺序未改变") : m_lastStructureError;
        reportStructureEditError(message);
        return message;
    }
    return QString();
}

bool MainWindow::syncModulesToRunEngine() {
    if (!m_processTreeController) {
        return false;
    }

    if (!m_modulesNeedSync) {
        return true;
    }

    // B3.1b / P0-3：引擎模块的加入顺序必须只由 Project::modules()（分析器的
    // 规范顺序）决定，不能跟随流程树的 displayOrder，否则 FIFO dataOrder 会漂移。
    // 流程树在这里只提供 instanceId -> QTreeWidgetItem* 的实例映射。
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return false;
    }

    QHash<QString, QTreeWidgetItem*> itemById;
    itemById.reserve(m_processTreeController->topLevelItemCount());
    QList<ProjectTreeModuleRecord> treeRecords;
    for (int i = 0; i < m_processTreeController->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_processTreeController->topLevelItem(i);
        if (!item) {
            continue;
        }
        const QString instanceId = item->data(0, Qt::UserRole + 1).toString();
        if (instanceId.isEmpty() || itemById.contains(instanceId)) {
            continue;
        }
        itemById.insert(instanceId, item);

        // Pending toolbox drops are placeholders and must not be materialized into the project.
        if (!item->data(0, Qt::UserRole + 3).toString().isEmpty()) {
            continue;
        }
        IModule* runtimeModule = m_flowModules.value(instanceId, nullptr);
        if (!runtimeModule) {
            continue;
        }

        ProjectTreeModuleRecord record;
        record.id = instanceId;
        record.moduleId = item->data(0, Qt::UserRole + 2).toString();
        record.name = item->text(0);
        record.params = runtimeModule->currentParams();
        if (m_flowCanvas) {
            if (FlowNodeItem* node = m_flowCanvas->nodeItem(instanceId)) {
                record.posX = qRound(node->pos().x());
                record.posY = qRound(node->pos().y());
            }
        }
        treeRecords.append(record);
    }

    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy()) {
        return false;
    }

    const int repaired = reconcileProjectModulesFromTree(project, treeRecords);
    if (repaired > 0) {
        Logger::instance().warning(tr("流程树中有 %1 个模块未记录在工程中，已自动补录后同步执行引擎").arg(repaired),
                                   "Flow");
    }

    QList<ModuleBase*> modules;
    QMap<QString, QTreeWidgetItem*> instanceItems;

    for (const ModuleInstance& instance : project->modules()) {
        const QString& instanceName = instance.id;
        QTreeWidgetItem* item = itemById.value(instanceName, nullptr);
        if (!item) {
            qWarning() << "MainWindow::syncModulesToRunEngine: no process tree item for" << instanceName;
            continue;
        }
        if (!m_flowModules.contains(instanceName)) {
            qWarning() << "MainWindow::syncModulesToRunEngine: no runtime module for" << instanceName;
            continue;
        }

        IModule* module = m_flowModules.value(instanceName);
        if (!module || !module->isInitialized()) {
            continue;
        }

        ModuleBase* moduleBase = qobject_cast<ModuleBase*>(module);
        if (!moduleBase) {
            continue;
        }

        moduleBase->setInstanceName(instanceName);
        modules.append(moduleBase);
        instanceItems.insert(instanceName, item);
    }

    QString orderError;
    if (!engine.synchronizeProjectModules(project, modules, orderError)) {
        if (engine.isBusy()) {
            return false;
        }
        Logger::instance().error(orderError, "Run");
        m_processTreeController->clearInstanceItemMap();
        return false;
    }

    m_processTreeController->clearInstanceItemMap();
    for (auto it = instanceItems.cbegin(); it != instanceItems.cend(); ++it)
        m_processTreeController->setInstanceItem(it.key(), it.value());

    m_modulesNeedSync = false;
    return true;
}

} // namespace DeepLux
