#include "MainWindow.h"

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
#include "../panels/MeasurementResultsPanel.h"
#include "../widgets/AgentActionLogWidget.h"
#include "../widgets/AgentChatPanel.h"
#include "../widgets/AppIconProvider.h"
#include "../widgets/DetachableHostWindow.h"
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

#ifdef DEEPLUX_BUILD_TESTS
AgentChatPanel* MainWindow::agentChatPanel() const {
    return m_agentChatPanel.data();
}
#endif

// 前向声明
class FlowCanvas;
class ModuleInspectorPanel;

namespace {
constexpr int kToolPanelResponsiveMinWidth = 1100;

class SetModulePositionCommand final : public QUndoCommand {
public:
    SetModulePositionCommand(Project* project, QString instanceId, int oldX, int oldY, int newX, int newY,
                             quint64 expectedGuiGeneration, std::function<void()> expired)
        : m_project(project), m_instanceId(std::move(instanceId)), m_expectedX(oldX), m_expectedY(oldY), m_oldX(oldX),
          m_oldY(oldY), m_newX(newX), m_newY(newY), m_expectedGuiGeneration(expectedGuiGeneration),
          m_expired(std::move(expired)) {
        setText(QCoreApplication::translate("MainWindow", "移动模块 %1").arg(m_instanceId));
    }

    void undo() override {
        apply(m_oldX, m_oldY);
    }
    void redo() override {
        apply(m_newX, m_newY);
    }

private:
    void apply(int x, int y) {
        if (m_invalid) {
            if (m_expired)
                m_expired();
            return;
        }
        Project* project = m_project.data();
        if (!project || ProjectManager::instance().currentProject() != project) {
            expire();
            return;
        }
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        const Project::PositionGenerations generations = project->positionGenerations(m_instanceId);
        if (!current || current->posX != m_expectedX || current->posY != m_expectedY ||
            generations.gui != m_expectedGuiGeneration) {
            expire();
            return;
        }
        if (current->posX == x && current->posY == y)
            return;
        ModuleInstance updated = *current;
        updated.posX = x;
        updated.posY = y;
        project->updateModule(m_instanceId, updated, Project::PositionChangeSource::Gui);
        m_expectedX = x;
        m_expectedY = y;
    }

    void expire() {
        if (m_invalid)
            return;
        m_invalid = true;
        if (m_expired)
            m_expired();
    }

    QPointer<Project> m_project;
    QString m_instanceId;
    int m_expectedX;
    int m_expectedY;
    int m_oldX;
    int m_oldY;
    int m_newX;
    int m_newY;
    quint64 m_expectedGuiGeneration;
    std::function<void()> m_expired;
    bool m_invalid = false;
};

QString measurementSummary(const ImageData& output) {
    QStringList parts;
    const QMap<QString, QVariant> all = output.allData();

    auto add = [&](const QString& key, const QString& label) {
        if (all.contains(key)) {
            double v = all[key].toDouble();
            parts.append(QString("%1=%2").arg(label).arg(v, 0, 'f', 3));
        }
    };

    add("distance", QString::fromUtf8("距离"));
    add("gap_distance", QString::fromUtf8("间隙距离"));
    add("gap_delta_z", QString::fromUtf8("ΔZ"));
    add("line_length", QString::fromUtf8("线段长度"));
    add("rect_width", QString::fromUtf8("宽度"));
    add("rect_height", QString::fromUtf8("高度"));
    add("surface_roughness", QString::fromUtf8("粗糙度"));

    if (all.contains("point_count")) {
        parts.append(QString::fromUtf8("点数=%1").arg(all["point_count"].toInt()));
    }

    return parts.isEmpty() ? QString() : QString::fromUtf8("测量: ") + parts.join(QString::fromUtf8(", "));
}

} // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent), m_displayManager(new DisplayManager(this)) {
    m_dataSourceDisplay = std::make_unique<DataSourceDisplayController>(m_displayManager);

    setupUi();

    // 参数编辑撤销栈
    m_paramUndoStack = new QUndoStack(this);
    connect(m_paramUndoStack, &QUndoStack::canUndoChanged, m_undoAction, &QAction::setEnabled);
    connect(m_paramUndoStack, &QUndoStack::canRedoChanged, m_redoAction, &QAction::setEnabled);
    // 参数撤销/重做后同步裁剪矩形预览（矩阵编辑器写入也走同一个栈）。
    connect(m_paramUndoStack, &QUndoStack::indexChanged, this, [this](int) { updateCropRegionOverlay(); });

    // 问题 1: 在 applyTheme() 之前从配置加载主题，确保持久化生效
    {
        ConfigManager& cfg = ConfigManager::instance();
        if (cfg.isInitialized()) {
            m_isDarkTheme = cfg.groupBool("appearance", "darkTheme", false);
        }
    }

    applyTheme();

    // RunEngine 信号连接 — 统一执行入口，MainWindow 只做 UI 高亮/状态更新
    // 使用 instanceName → item 映射实现 O(1) 查找
    connect(&RunEngine::instance(), &RunEngine::moduleStarted, this, [this](const QString& moduleName) {
        QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr;
        if (item) {
            m_currentExecutingItem = item;
            // 删除普通运行过程中的 setCurrentItem 调用
            // 单步模式允许跟随刚执行模块，但检查器固定时不得切换
            bool canFollow = m_isStepMode && !(m_inspectorPanel && m_inspectorPanel->isPinned());
            if (canFollow && m_processTreeController) {
                m_processTreeController->setCurrentItem(item);
            }
            // 使用 data role 替代 setBackground，蓝色点=运行中
            setProcessItemStatus(item, QStringLiteral("running"), tr("执行中..."));
            m_currentExecutingName = item->text(0);
        }
        updateRunStateChip();
    });

    connect(&RunEngine::instance(), &RunEngine::moduleFinished, this,
            [this](const QString& moduleName, bool success, int elapsedMs) {
                // t28 F1：只按名称从当前 controller 查找；不得回退到 m_currentExecutingItem。
                // 工程关闭/切换会 clear() 流程树并删除 item，迟到的 moduleFinished 若写原始
                // 指针会触发 use-after-free。
                QTreeWidgetItem* item =
                    m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr;
                if (item) {
                    if (success) {
                        clearExecutionHighlight(item);
                    } else {
                        setProcessItemStatus(item, QStringLiteral("failure"), tr("%1 ms").arg(elapsedMs));
                    }
                    m_moduleExecutionTimes[moduleName] = elapsedMs;
                    if (success) {
                        // 绿色=成功
                        setProcessItemStatus(item, QStringLiteral("success"), tr("%1 ms").arg(elapsedMs));
                    }
                }
                m_dirtyModuleIds.remove(moduleName);
                if (m_inspectorPanel && m_selectedModuleId == moduleName) {
                    m_inspectorPanel->setDirty(false);
                }
                // 后台执行（设计 §7.2/§7.3）：删除 moduleFinished → displayImage 的大图刷新路径；
                // 2D 大图只经合并器刷新，这里只更新节点状态/耗时/检查器，并保留 3D 点云的既有路径。
                const ImageData out = RunEngine::instance().moduleOutput(moduleName);
                IModule* module = m_flowModules.value(moduleName, nullptr);
                if (out.isValid() && dynamic_cast<IDisplayPort*>(module) &&
                    (m_selectedModuleId.isEmpty() || m_selectedModuleId == moduleName)) {
                    const auto cloud = MeasurementData::pointCloudRef(out, nullptr);
                    if (cloud && !cloud->isEmpty()) {
                        const DisplayFrame frame = RunEngine::instance().latestDisplayFrame();
                        const bool hasImageFrame = frame.runId == RunEngine::instance().lastRunId() &&
                                                   frame.moduleId == moduleName && frame.hasImage();
                        if (!hasImageFrame) {
                            const auto* displayPort = dynamic_cast<IDisplayPort*>(module);
                            const int delayMs =
                                displayPort ? displayPort->getDisplayData().metadata().value("delay").toInt() : 0;
                            displayImage(out, QString(), moduleName, qMax(0, delayMs));
                        }
                    }
                }
                // 更新检查器结果（选择模块时同时更新检查器）
                if (m_inspectorPanel && m_selectedModuleId == moduleName) {
                    m_inspectorPanel->setOutput(out, success, elapsedMs);
                }
            });

    // 阶段 B 复核(P2): 禁用/跳过节点在流程栏显示"已跳过"，不记为失败
    connect(&RunEngine::instance(), &RunEngine::moduleSkipped, this, [this](const QString& moduleName) {
        QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr;
        if (item) {
            const bool disabled = RunEngine::instance().isModuleDisabled(moduleName);
            setProcessItemStatus(item, QStringLiteral("skipped"), disabled ? tr("已禁用") : tr("已跳过"));
        }
    });

    connect(&RunEngine::instance(), &RunEngine::breakpointHit, this, [this](const QString& moduleName) {
        QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr;
        if (item) {
            m_currentExecutingItem = item;
            setProcessItemStatus(item, QStringLiteral("paused"), tr("断点暂停"));
        }
        updateBreakpointRunControls(true);
        if (m_runStatusLabel) {
            m_runStatusLabel->setText(tr("断点暂停：%1").arg(moduleName));
        }
        m_currentExecutingName = moduleName;
        m_runStatePaused = true;
        updateRunStateChip();
        Logger::instance().info(tr("断点暂停：%1，点击运行继续").arg(moduleName), "Run");
    });

    connect(&RunEngine::instance(), &RunEngine::runStarted, this, [this]() {
        if (m_isCycleMode && m_isRunning && RunEngine::instance().runMode() == RunMode::RunCycle)
            resetFlowRunPresentation();
    });
    // 后台执行（设计 §8.1）：pauseHit 对 Breakpoint 与 User 都会发。断点已有 breakpointHit
    // 专门处理（断点文案），这里只处理用户暂停（Agent pause_flow / Service::pauseRun），
    // 做与断点同等的 UI 更新并区分原因，避免 Breakpoint 重复触发或状态被覆盖。
    connect(&RunEngine::instance(), &RunEngine::pauseHit, this, [this](const QString& moduleName, PauseReason reason) {
        if (reason == PauseReason::UserInput) {
            handleUserInputPauseHit(moduleName);
            return;
        }
        if (reason != PauseReason::User) {
            return;
        }
        QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr;
        if (item) {
            m_currentExecutingItem = item;
            setProcessItemStatus(item, QStringLiteral("paused"), tr("用户暂停"));
        }
        updateBreakpointRunControls(true);
        if (m_runStatusLabel) {
            m_runStatusLabel->setText(tr("用户暂停：%1").arg(moduleName));
        }
        m_currentExecutingName = moduleName;
        m_runStatePaused = true;
        updateRunStateChip();
        Logger::instance().info(tr("用户暂停：%1，点击运行继续").arg(moduleName), "Run");
    });

    connect(&RunEngine::instance(), &RunEngine::runFinished, this, [this](const RunResult& result) {
        if (m_processTimeLabel) {
            m_processTimeLabel->setText(tr("总耗时：%1 ms").arg(result.elapsedMs));
        }
        if (m_runStatusLabel) {
            m_runStatusLabel->setText(tr("最近运行：%1 ms").arg(result.elapsedMs));
        }
        m_currentExecutingItem = nullptr;
        m_currentExecutingName.clear();
        m_runStatePaused = false;
        updateRunStateChip();

        // 追加测量结果摘要到日志并更新叠加层
        const ImageData& lastOut = RunEngine::instance().lastOutput();
        if (lastOut.isValid()) {
            QString summary = measurementSummary(lastOut);
            if (!summary.isEmpty()) {
                Logger::instance().info(summary, "Measurement");
            }
        }

        // 后台执行（设计 §7.2）：runFinished 不代表 job 结束，Cycle 每轮的发帧刷新继续由
        // 50ms 合并器决定，不在此强制刷新；叠加统一在合并器渲染回调内消费帧内快照。
        // 后台执行（设计 §5.3 #8 / §8.1）：runFinished 只表示“一轮执行结束”（Cycle 每轮都会发），
        // 不得据此重启循环或做 job 级收尾；job 级收尾只走 FlowExecutionService::jobFinished。
        const FlowExecutionService& service = FlowExecutionService::instance();
        const RunObservation observation = RunEngine::instance().runObservation(result.runId);
        const bool belongsToFinishedServiceJob =
            !observation.sessionId.isEmpty() && observation.sessionId == service.lastSessionId();
        if (m_closeAwaitingServiceJob || service.isActive() || belongsToFinishedServiceJob) {
            return;
        }
        // 无 Service job 的同步引擎路径（CLI/测试兼容）：强制 flush 一次（等价于 Single job 结束），
        // 让最终快照帧与叠加立即生效，再沿用既有 UI 收尾与延迟关闭。
        if (m_imageCoalescer) {
            m_imageCoalescer->forceFlush();
        }
        if (m_closeWhenRunFinishes) {
            m_closeWhenRunFinishes = false;
            setUiRunningState(false, false);
            setStepMode(false);
            QTimer::singleShot(0, this, &QWidget::close);
            return;
        }
        setUiRunningState(false, false);
        setStepMode(false);
    });
    connect(&RunEngine::instance(), &RunEngine::cycleStopped, this, [this]() {
        const bool stoppedWhileWaitingForPick = !m_pendingMeasurementCycleSessionId.isEmpty();
        m_pendingMeasurementCycleSessionId.clear();
        if (stoppedWhileWaitingForPick) {
            ++m_measurementPickContinuationGeneration;
            clearPendingMeasurementPick();
            setUiRunningState(false, false);
        }
        if (m_isCycleMode)
            setUiRunningState(false, false);
    });

    // 后台执行（设计 §7.2/§7.3/§7.4）：所有大图刷新经 50ms latest-wins 合并器，
    // 渲染时保留用户视图；模块完成信号不再直接刷新大图。
    m_imageCoalescer = new ImageRefreshCoalescer(this);
    m_imageCoalescer->setRenderCallback([this](const DisplayFrame& frame) { renderDisplayFrame(frame); });
    connect(&RunEngine::instance(), &RunEngine::displayFrameReady, this,
            [this](const QString& viewportId, quint64 jobId, const QString& runId) {
                if (!m_imageCoalescer) {
                    return;
                }
                // 帧身份必须匹配：迟到通知不能把旧 job/旧轮的画面渲染到当前视图（设计 §7.3）。
                const DisplayFrame frame = RunEngine::instance().latestDisplayFrame(viewportId);
                if (!frame.matchesIdentity(jobId, runId) || runId != RunEngine::instance().lastRunId()) {
                    return;
                }
                m_imageCoalescer->setExpectedIdentity(jobId, runId);
                m_imageCoalescer->schedule(frame);
            });

    // 后台执行（设计 §8.1）：Service 驱动的按钮状态与 job 级收尾。
    // running/cycle/step 状态以 Service 的 job 类型为准；关闭请求只由 jobFinished 重试。
    {
        FlowExecutionService& service = FlowExecutionService::instance();
        connect(&service, &FlowExecutionService::jobStateChanged, this,
                [this](FlowExecutionService::State state, FlowExecutionService::JobType job) {
                    switch (state) {
                    case FlowExecutionService::State::Running:
                        setUiRunningState(true, job == FlowExecutionService::JobType::Cycle);
                        setStepMode((job == FlowExecutionService::JobType::Step));
                        // 新 job：锁定显示帧身份并清空旧 job 的待渲染帧/叠加（设计 §7.3）。
                        if (m_imageCoalescer) {
                            m_imageCoalescer->clearPending();
                            m_imageCoalescer->setExpectedIdentity(RunEngine::instance().displayJobId(), QString());
                        }
                        clearMeasurementOverlays();
                        if (job != FlowExecutionService::JobType::Cycle && m_measurementResultsPanel) {
                            m_measurementResultsPanel->clear();
                        }
                        break;
                    case FlowExecutionService::State::Paused:
                        // 暂停期间保持“运行中”语义：运行按钮变为“继续”，循环标志不变。
                        m_isRunning = true;
                        setStepMode(false);
                        // 设计 §7.2：暂停是强制 flush 时点（中间帧无快照 → 清除叠加）。
                        if (m_imageCoalescer) {
                            m_imageCoalescer->forceFlush();
                        }
                        break;
                    case FlowExecutionService::State::Stopping:
                    case FlowExecutionService::State::Idle:
                        break;
                    }
                });
        connect(&service, &FlowExecutionService::jobFinished, this,
                [this](FlowExecutionService::JobType job, bool stopped) {
                    Q_UNUSED(job)
                    if (stopped) {
                        Logger::instance().info(tr("后台执行已停止"), "Run");
                    }
                    // 设计 §7.2：job 结束/停止是唯一强制 flush 时点（Cycle 每轮不 flush）。
                    if (m_imageCoalescer) {
                        m_imageCoalescer->forceFlush();
                    }
                    finishRunUi();
                });
        connect(&service, &FlowExecutionService::jobFailed, this,
                [this](FlowExecutionService::JobType job, const QString& error) {
                    Q_UNUSED(job)
                    Logger::instance().error(tr("后台执行失败：%1").arg(error), "Run");
                    if (m_runStatusLabel) {
                        m_runStatusLabel->setText(tr("运行失败：%1").arg(error));
                    }
                    if (m_imageCoalescer) {
                        m_imageCoalescer->forceFlush();
                    }
                    finishRunUi();
                });
    }

    // Initialize AgentController (Phase 1)
    AgentController::instance().initialize();
    AgentController::instance().registerDataSourceViewHandler(
        this, [this](const QString& toolName, const QJsonObject& params) {
            return executeAgentDataSourceViewAction(toolName, params);
        });
    AgentActor* agentActor = AgentController::instance().actor();
    connect(agentActor, &AgentActor::runEngineSyncRequested, this, [this, agentActor]() {
        if (syncModulesToRunEngine())
            agentActor->noteRunEngineSynchronized(ProjectManager::instance().currentProject());
    });
    connect(agentActor, &AgentActor::modulePositionSyncRequested, this, [this](const QString& instanceId) {
        const Project* project = ProjectManager::instance().currentProject();
        const std::optional<ModuleInstance> instance = project ? project->moduleById(instanceId) : std::nullopt;
        FlowNodeItem* node = m_flowCanvas ? m_flowCanvas->nodeItem(instanceId) : nullptr;
        if (instance && node)
            node->setPos(instance->posX, instance->posY);
    });
    connect(agentActor, &AgentActor::positionUndoExpired, this, [this](const QString& instanceId, bool redo) {
        statusBar()->showMessage(
            tr("模块 %1 的位置撤销记录已失效（%2），未修改工程").arg(instanceId, redo ? tr("重做") : tr("撤销")), 5000);
    });
    if (m_flowCanvas) {
        connect(m_flowCanvas, &FlowCanvas::nodeMoveStarted, this, [this](const QString& instanceId, const QPointF&) {
            m_positionDragActive = true;
            m_positionDragProject = ProjectManager::instance().currentProject();
            m_positionDragInstanceId = instanceId;
            m_positionDragStartX = 0;
            m_positionDragStartY = 0;
            m_positionDragGuiGeneration = 0;
            if (!m_positionDragProject)
                return;
            const auto instance = m_positionDragProject->moduleById(instanceId);
            if (!instance)
                return;
            m_positionDragStartX = instance->posX;
            m_positionDragStartY = instance->posY;
            m_positionDragGuiGeneration = m_positionDragProject->positionGenerations(instanceId).gui;
        });
        connect(m_flowCanvas, &FlowCanvas::nodeMoveFinished, this,
                [this](const QString& instanceId, const QPointF& startVisual, const QPointF& finalVisual,
                       bool crossedThreshold, bool canceled) {
                    if (!m_positionDragActive || m_positionDragInstanceId != instanceId)
                        return;
                    m_positionDragActive = false;
                    Project* project = m_positionDragProject.data();
                    const QString capturedId = m_positionDragInstanceId;
                    const int oldX = m_positionDragStartX;
                    const int oldY = m_positionDragStartY;
                    const quint64 guiGeneration = m_positionDragGuiGeneration;
                    m_positionDragProject.clear();
                    m_positionDragInstanceId.clear();

                    FlowNodeItem* node = m_flowCanvas ? m_flowCanvas->nodeItem(capturedId) : nullptr;
                    Project* currentProject = ProjectManager::instance().currentProject();
                    const auto current = currentProject ? currentProject->moduleById(capturedId) : std::nullopt;
                    if (!node)
                        return;
                    const auto alignToModel = [node, current]() {
                        if (current)
                            node->setPos(current->posX, current->posY);
                    };
                    if (!project || project != currentProject || !current) {
                        alignToModel();
                        statusBar()->showMessage(tr("工程已切换，节点位置未提交"), 4000);
                        return;
                    }
                    if (canceled || RunEngine::instance().isBusy()) {
                        alignToModel();
                        statusBar()->showMessage(tr("运行或维护期间取消节点移动"), 4000);
                        return;
                    }
                    if (project->positionGenerations(capturedId).gui != guiGeneration) {
                        alignToModel();
                        statusBar()->showMessage(tr("节点位置已被其他操作更新，未覆盖新位置"), 5000);
                        return;
                    }
                    if (!crossedThreshold) {
                        node->setPos(startVisual);
                        return;
                    }

                    QPoint quantized;
                    if (!FlowCanvas::quantizeNodePosition(finalVisual, &quantized)) {
                        alignToModel();
                        statusBar()->showMessage(tr("节点坐标超出有效范围，移动已取消"), 5000);
                        return;
                    }
                    const int newX = quantized.x();
                    const int newY = quantized.y();
                    if (current->posX == newX && current->posY == newY) {
                        node->setPos(newX, newY);
                        return;
                    }
                    if (RunEngine::instance().isBusy()) {
                        alignToModel();
                        statusBar()->showMessage(tr("运行或维护期间取消节点移动"), 4000);
                        return;
                    }
                    m_paramUndoStack->push(new SetModulePositionCommand(
                        project, capturedId, oldX, oldY, newX, newY, guiGeneration,
                        [this]() { statusBar()->showMessage(tr("该节点撤销记录已失效，未修改工程"), 5000); }));
                });
    }

    // Load Agent settings from ConfigManager (Phase 3)
    loadAgentSettings();

    // Connect ProjectManager signals to sync process tree with Project model
    connect(&ProjectManager::instance(), &ProjectManager::projectCreated, this, &MainWindow::onProjectOpened);
    connect(&ProjectManager::instance(), &ProjectManager::projectOpened, this, &MainWindow::onProjectOpened);
    connect(&ProjectManager::instance(), &ProjectManager::projectClosed, this, &MainWindow::onProjectClosed);
    // 会话持久化：工程保存成功后自动归档当前 Agent 会话（不回退工作区，避免对未保存工程产生副作用）。
    connect(&ProjectManager::instance(), &ProjectManager::projectSaved, this, [](Project* project) {
        if (project && !project->filePath().trimmed().isEmpty() &&
            ConfigManager::instance().groupBool("agent", "sessionPersistence", true) &&
            AgentController::instance().hasConversationHistory()) {
            AgentController::instance().saveSessionForCurrentProject(false);
        }
    });

    // Connect viewport creating to forward picking signals
    connect(m_displayManager, &DisplayManager::viewportCreated, this, &MainWindow::onViewportCreated);
    // 来源绑定（Phase 2）：任何绑定变更驱动菜单勾选态与视口按钮标签同步。
    connect(m_displayManager, &DisplayManager::viewportBindingChanged, this, &MainWindow::syncViewportBindingUi);
    // 临时单格放大（Phase 3）：solo 状态回填到各视口的放大按钮。
    connect(m_displayManager, &DisplayManager::soloViewportChanged, this, [this](const QString& soloId) {
        for (ViewportWidget* viewport : m_displayManager->allViewports()) {
            if (viewport) {
                viewport->setSoloButtonChecked(!soloId.isEmpty() && viewport->viewportId() == soloId);
            }
        }
    });
    // 弹出占位卡片的「点击归位」（Phase 4）。
    connect(m_displayManager, &DisplayManager::placeholderReattachClicked, this, &MainWindow::reattachPoppedViewport);
    // 关掉显示着点云的视口后，渲染模式菜单不能停留在「仍然可用」的状态。
    connect(m_displayManager, &DisplayManager::viewportDestroyed, this, &MainWindow::updateRenderModeComboForViewports);
    // 视口被销毁（如弹出窗口内点关闭按钮）：清理对应宿主窗口与追踪表，避免空壳残留或脏归属。
    connect(m_displayManager, &DisplayManager::viewportDestroyed, this, [this](const QString& viewportId) {
        m_viewportSourceModules.remove(viewportId);
        m_fitOverlayAppliedByViewport.remove(viewportId);
        if (DetachableHostWindow* host = m_detachHosts.take(viewportId)) {
            host->deleteLater();
        }
    });
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        onViewportCreated(viewport->viewportId(), viewport);
    }
    // 按模块身份记录视口归属：仅 2D 图像显示参与测量叠加绑定（点云不参与）
    connect(m_displayManager, &DisplayManager::dataDisplayed, this, [this](const QString& viewportId) {
        // 双数据（TIFF 2.5D）路径会清空 m_displayingModuleId；用显示请求者记录模块→视口归属，
        // 供 CropImage 视窗框选定位上游输出图像。
        const QString moduleId = !m_displayRequestModuleId.isEmpty() ? m_displayRequestModuleId : m_displayingModuleId;
        if (!moduleId.isEmpty()) {
            m_moduleViewportIds.insert(moduleId, viewportId);
            // 反向归属（Phase 1）：叠加资格判定按视口查来源模块。
            m_viewportSourceModules.insert(viewportId, moduleId);
            for (ViewportWidget* viewport : m_displayManager->allViewports()) {
                if (viewport && viewport->viewportId() == viewportId) {
                    m_moduleViewportImages.insert(moduleId, {viewportId, viewport->currentImage().cacheKey()});
                    break;
                }
            }
        }
        m_displayingModuleId.clear();
        m_displayingImage2D = false;

        // 点云晚于最后一次显示帧加载时（如单次运行结束后才导入 PLY），包围盒在帧后
        // 才可用，帧驱动的叠加链不会再触发：此处按当前帧快照补画拟合面片。
        // 门控：视口已持有 3D 点云，且叠加尚未以点云范围应用在该视口上——
        // 稳态帧刷新（叠加已带点云应用）不会重复重建。
        if (m_hasDisplayFrame && m_latestDisplayFrame.hasSnapshot()) {
            ViewportWidget* displayed = m_displayManager->viewport(viewportId);
            Viewport3DContent* displayedContent = displayed ? displayed->viewport3D() : nullptr;
            const std::optional<QRectF> cloudBounds = displayedContent ? displayedContent->cloudBounds() : std::nullopt;
            if (cloudBounds && m_fitOverlayAppliedByViewport.value(viewportId) != cloudBounds) {
                updateFitResultOverlay3DFromSnapshot(resolvedLatestRunSnapshot());
            }
        }
    });

    // Connect Agent action log to UI (will be set after m_agentActionLogWidget is created)

    // 阶段 9: 加载持久化设置
    loadSettings();
}

MainWindow::~MainWindow() {
    RunEngine::instance().setInteractiveInputPauseEnabled(false);
    m_pendingUserInputPauseModuleId.clear();
    m_pendingStepAfterUserInput = false;
    // 弹出独立窗口（Phase 4）：析构路径同样先归位——宿主窗口若先于 DisplayManager
    // 销毁，m_viewports 会留下悬空指针（qDeleteAll 二次释放）；必须在成员仍有效时归还。
    restoreAllDetachedContent();
    // QWidget 基类会在成员析构之后才清理子视口；必须先在成员仍有效时退出框选。
    endCropRegionPick();
    // 子对象析构顺序可能先释放 DisplayManager，再由 QUndoStack::clear 发 indexChanged；
    // 必须先断开撤销栈到本窗口的回调，避免回调访问已释放的显示管理器。
    if (m_paramUndoStack)
        QObject::disconnect(m_paramUndoStack, nullptr, this, nullptr);
    AgentController::instance().unregisterDataSourceViewHandler(this);
    if (!FlowExecutionService::instance().isActive() && !RunEngine::instance().isBusy()) {
        RunEngine::instance().clearModules();
#ifdef DEEPLUX_BUILD_TESTS
        for (auto it = m_flowModules.begin(); it != m_flowModules.end();) {
            const auto guard = m_flowModuleGuardsForTest.constFind(it.value());
            if (m_borrowedFlowModulesForTest.contains(it.value()) ||
                (guard != m_flowModuleGuardsForTest.cend() && guard.value().isNull()))
                it = m_flowModules.erase(it);
            else
                ++it;
        }
#endif
        if (m_processTreeController)
            m_processTreeController->clear();
    }
    if (m_samAnnotatorDialog) {
        delete m_samAnnotatorDialog.data();
        m_samAnnotatorDialog.clear();
    }
    TerminalBridge::instance().shutdown();
    if (m_splashScreen) {
        delete m_splashScreen;
        m_splashScreen = nullptr;
    }
    QObject::disconnect(m_toolBoxDock, nullptr, this, nullptr);
    QObject::disconnect(m_logDock, nullptr, this, nullptr);
}

void MainWindow::showSplashScreen() {
    if (!m_splashScreen) {
        m_splashScreen = new SplashScreen();
    }
    m_splashScreen->show();
    m_splashScreen->setProgress(0, tr("正在初始化..."));
    QApplication::processEvents();
}

void MainWindow::hideSplashScreen() {
    for (const QMetaObject::Connection& conn : m_splashPluginConnections) {
        QObject::disconnect(conn);
    }
    m_splashPluginConnections.clear();

    if (m_splashScreen) {
        m_splashScreen->setProgress(100, tr("加载完成"));
        QApplication::processEvents();
        QTimer::singleShot(300, this, [this]() {
            if (m_splashScreen) {
                m_splashScreen->close();
                delete m_splashScreen;
                m_splashScreen = nullptr;
            }
            // splash 关闭后显示主窗口
            show();
        });
    }
}

void MainWindow::loadPluginsWithProgress() {
    showSplashScreen();
    m_splashScreen->setProgress(5, tr("初始化插件管理器..."));
    m_splashScreen->appendLog(tr("正在扫描插件..."));
    QApplication::processEvents();

    PluginManager::instance().initialize();

    m_failedPlugins.clear();
    for (const QMetaObject::Connection& conn : m_splashPluginConnections) {
        QObject::disconnect(conn);
    }
    m_splashPluginConnections.clear();

    int totalPlugins =
        PluginManager::instance().availableModules().size() + PluginManager::instance().availableCameras().size();

    m_splashPluginConnections.append(connect(
        &PluginManager::instance(), &PluginManager::pluginLoaded, this,
        [this](const QString& name) {
            if (!m_splashScreen)
                return;
            m_splashScreen->appendLog(QString("<span style='color: #3498db;'>✓</span> %1").arg(name));
        },
        Qt::QueuedConnection));

    m_splashPluginConnections.append(connect(
        &PluginManager::instance(), &PluginManager::pluginLoadFailed, this,
        [this](const QString& name, const QString& error) {
            Q_UNUSED(error);
            m_failedPlugins.append(name);
            if (!m_splashScreen)
                return;
            m_splashScreen->appendLog(QString("<span style='color: #e94560;'>✗</span> %1").arg(name));
        },
        Qt::QueuedConnection));

    m_splashPluginConnections.append(connect(
        &PluginManager::instance(), &PluginManager::pluginLoadProgress, this,
        [this, totalPlugins](int current, int total, const QString& name) {
            if (!m_splashScreen)
                return;
            const int progressTotal = qMax(1, total);
            int progress = 30 + (current * 65) / progressTotal;
            m_splashScreen->setProgress(progress, tr("加载: %1 (%2/%3)").arg(name).arg(current).arg(total));
        },
        Qt::QueuedConnection));

    m_splashPluginConnections.append(connect(
        &PluginManager::instance(), &PluginManager::allPluginsLoaded, this,
        [this]() {
            if (!m_splashScreen)
                return;
            if (m_failedPlugins.isEmpty()) {
                m_splashScreen->appendLog("");
                m_splashScreen->appendLog(tr("<span style='color: #2ecc71;'>全部插件加载完成</span>"));
                m_splashScreen->setProgress(100, tr("加载完成"));
                QTimer::singleShot(500, this, [this]() { hideSplashScreen(); });
            } else {
                m_splashScreen->setProgress(100, tr("加载完成，有 %1 个插件失败").arg(m_failedPlugins.size()));
                m_splashScreen->showFailedPlugins(m_failedPlugins);
                QTimer::singleShot(3000, this, [this]() { hideSplashScreen(); });
            }
        },
        Qt::QueuedConnection));

    m_splashScreen->appendLog(tr("开始加载 %1 个插件...").arg(totalPlugins));
    m_splashScreen->setProgress(30, tr("正在加载插件..."));
    QApplication::processEvents();
    PluginManager::instance().loadAllPluginsAsync();
}

void MainWindow::setupUi() {
    setWindowTitle(tr("DeepLux Vision 1.0.0"));
    resize(1280, 800);
    // P1-5: 提高最小尺寸，确保工具栏和面板在最小窗口下仍可用
    setMinimumSize(900, 600);

    setupMenuBar();
    setupToolBar();
    setupStatusBar();
    setupMainLayout();

    // 显示启动画面并加载插件
    loadPluginsWithProgress();
}

void MainWindow::setupMenuBar() {
    // 文件菜单
    QMenu* fileMenu = menuBar()->addMenu(tr("文件 (&F)"));
    fileMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::NewFile, 24, QColor("#2563EB")), tr("新建方案"),
                        this, &MainWindow::onNewSolution);
    fileMenu->addAction(tr("新建工位流程"), this, &MainWindow::onAddProjectFlow);
    fileMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::List, 24, QColor("#2563EB")), tr("方案列表"), this,
                        &MainWindow::onSolutionList);
    fileMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::OpenFolder, 24, QColor("#D97706")), tr("打开"),
                        this, &MainWindow::onOpenProject);
    fileMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Save, 24, QColor("#2563EB")), tr("保存"), this,
                        &MainWindow::onSaveProject);
    fileMenu->addSeparator();
    fileMenu->addAction(tr("退出"), this, &QWidget::close);

    // 参数菜单
    QMenu* paramMenu = menuBar()->addMenu(tr("参数 (&P)"));
    m_undoAction = paramMenu->addAction(tr("撤销"), this, [this]() {
        if (RunEngine::instance().isBusy()) {
            statusBar()->showMessage(tr("运行或维护期间不能撤销"), 4000);
            return;
        }
        if (m_paramUndoStack)
            m_paramUndoStack->undo();
    });
    m_undoAction->setShortcut(QKeySequence("Ctrl+Z"));
    m_undoAction->setEnabled(false);
    m_redoAction = paramMenu->addAction(tr("重做"), this, [this]() {
        if (RunEngine::instance().isBusy()) {
            statusBar()->showMessage(tr("运行或维护期间不能重做"), 4000);
            return;
        }
        if (m_paramUndoStack)
            m_paramUndoStack->redo();
    });
    m_redoAction->setShortcut(QKeySequence("Ctrl+Y"));
    m_redoAction->setEnabled(false);
    paramMenu->addSeparator();
    paramMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Variable, 20, QColor("#7C3AED")), tr("全局变量"),
                         this, &MainWindow::onGlobalVar);
    paramMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::User, 20, QColor("#2563EB")), tr("用户登录"),
                         this, &MainWindow::onUserLogin);

    // 视图菜单
    QMenu* viewMenu = menuBar()->addMenu(tr("视图 (&V)"));
    m_viewToolPanelAction = new QAction(tr("工具"), this);
    m_viewToolPanelAction->setObjectName(QStringLiteral("WorkspaceToolsPanelAction"));
    m_viewToolPanelAction->setCheckable(true);
    m_viewToolPanelAction->setChecked(true);
    connect(m_viewToolPanelAction, &QAction::toggled, this, &MainWindow::onToggleToolPanel);
    viewMenu->addAction(m_viewToolPanelAction);

    m_viewProcessPanelAction = new QAction(tr("流程"), this);
    m_viewProcessPanelAction->setObjectName(QStringLiteral("WorkspaceProcessPanelAction"));
    m_viewProcessPanelAction->setCheckable(true);
    m_viewProcessPanelAction->setChecked(true);
    connect(m_viewProcessPanelAction, &QAction::toggled, this, &MainWindow::onToggleProcessPanel);
    viewMenu->addAction(m_viewProcessPanelAction);

    m_viewBottomPanelAction = new QAction(tr("底部面板"), this);
    m_viewBottomPanelAction->setObjectName(QStringLiteral("WorkspaceBottomPanelAction"));
    m_viewBottomPanelAction->setCheckable(true);
    m_viewBottomPanelAction->setChecked(true);
    connect(m_viewBottomPanelAction, &QAction::toggled, this, &MainWindow::onToggleBottomPanel);
    viewMenu->addAction(m_viewBottomPanelAction);

    m_focusModeAction = new QAction(tr("聚焦模式"), this);
    m_focusModeAction->setObjectName(QStringLiteral("FocusModeAction"));
    m_focusModeAction->setCheckable(true);
    connect(m_focusModeAction, &QAction::toggled, this, [this](bool enabled) {
        if (enabled != m_focusMode)
            toggleFocusMode();
    });
    viewMenu->addAction(m_focusModeAction);

    QMenu* splitMenu = viewMenu->addMenu(tr("视口分屏"));
    QActionGroup* splitGroup = new QActionGroup(this);
    splitGroup->setExclusive(true);
    struct SplitOption {
        QString label;
        QString objectName;
        ViewportLayoutPreset preset;
    };
    const SplitOption splitOptions[] = {
        {tr("单视口 (1)"), QStringLiteral("ViewportLayoutSingleAction"), ViewportLayoutPreset::Single},
        {tr("双分屏 (2)"), QStringLiteral("ViewportLayoutSplit2Action"), ViewportLayoutPreset::Split2},
        {tr("三分屏 (3)"), QStringLiteral("ViewportLayoutSplit3Action"), ViewportLayoutPreset::Split3},
        {tr("四分屏 (4)"), QStringLiteral("ViewportLayoutGrid4Action"), ViewportLayoutPreset::Grid4},
    };
    for (int i = 0; i < 4; ++i) {
        QAction* act = splitMenu->addAction(splitOptions[i].label);
        act->setObjectName(splitOptions[i].objectName);
        act->setCheckable(true);
        act->setChecked(i == 0);
        splitGroup->addAction(act);
        m_viewportLayoutActions[i] = act;
        const ViewportLayoutPreset preset = splitOptions[i].preset;
        connect(act, &QAction::triggered, this, [this, preset]() {
            if (m_displayManager) {
                m_displayManager->setLayoutPreset(preset);
            }
            if (Project* project = ProjectManager::instance().currentProject()) {
                project->setViewportLayout(preset);
                if (m_displayManager) {
                    project->setViewportBindings(m_displayManager->allViewportBindings());
                }
            }
        });
    }
    m_viewportOverviewAction = viewMenu->addAction(tr("主视口多区域概览"));
    m_viewportOverviewAction->setObjectName(QStringLiteral("ViewportOverviewModeAction"));
    m_viewportOverviewAction->setCheckable(true);
    connect(m_viewportOverviewAction, &QAction::toggled, this, [this](bool overview) {
        if (!m_displayManager || m_displayManager->allViewports().isEmpty()) {
            return;
        }
        ViewportWidget* primary = m_displayManager->allViewports().first();
        if (!primary) {
            return;
        }
        ViewportBinding binding = m_displayManager->viewportBinding(primary->viewportId());
        binding.sourceMode = overview ? ViewportSourceMode::FlowOverview : ViewportSourceMode::FollowSelection;
        m_displayManager->setViewportBinding(binding);
        if (Project* project = ProjectManager::instance().currentProject()) {
            project->setViewportBindings(m_displayManager->allViewportBindings());
        }
        if (m_hasDisplayFrame && m_latestDisplayFrame.hasSnapshot()) {
            updateFitResultOverlay3DFromSnapshot(resolvedLatestRunSnapshot());
        }
    });

    viewMenu->addSeparator();
    viewMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::QuickMode, 20, QColor("#D97706")), tr("快捷模式"),
                        this, &MainWindow::onQuickMode);
    viewMenu->addSeparator();
    viewMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Theme, 20, QColor("#F59E0B")), tr("切换主题"),
                        this, &MainWindow::onToggleTheme);

    // 3D 渲染模式（菜单项 + 横线分隔）
    m_renderSeparator = viewMenu->addSeparator();
    QActionGroup* renderGroup = new QActionGroup(this);
    renderGroup->setExclusive(true);

    m_renderActions[0] = viewMenu->addAction(renderModeNames().at(0));
    m_renderActions[1] = viewMenu->addAction(renderModeNames().at(1));
    m_renderActions[2] = viewMenu->addAction(renderModeNames().at(2));
    m_renderActions[3] = viewMenu->addAction(renderModeNames().at(3));
    m_renderActions[4] = viewMenu->addAction(renderModeNames().at(4));
    m_renderActions[5] = viewMenu->addAction(renderModeNames().at(5));
    for (int i = 0; i < 6; ++i) {
        m_renderActions[i]->setCheckable(true);
        m_renderActions[i]->setData(i);
        m_renderActions[i]->setObjectName(QStringLiteral("RenderModeAction%1").arg(i));
        renderGroup->addAction(m_renderActions[i]);
    }
    m_renderActions[5]->setChecked(true);
    connect(renderGroup, &QActionGroup::triggered, this,
            [this](QAction* action) { onRenderModeChanged(action->data().toInt()); });
    updateRenderModeCombo();
    // 视口浮条上的「着色」按钮直接复用这一组动作：两个入口的可用与勾选状态天然一致。
    if (m_displayManager) {
        for (ViewportWidget* viewport : m_displayManager->allViewports())
            installViewportColorModeMenu(viewport);
    }

    // 工具菜单
    QMenu* toolMenu = menuBar()->addMenu(tr("工具 (&T)"));
    toolMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Camera, 20, QColor("#9CA3AF")), tr("相机设置"),
                        this, &MainWindow::onCameraSettings);
    toolMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Communication, 20, QColor("#0891B2")),
                        tr("通讯设置"), this, &MainWindow::onCommSettings);
    toolMenu->addAction(AppIconProvider::icon(AppIconProvider::Icon::Hardware, 24, QColor("#D1D5DB")), tr("硬件配置"),
                        this, &MainWindow::onHardwareConfig);
    QAction* agentSettingsAction = toolMenu->addAction(tr("Agent 设置"), this, [this]() {
        AgentSettingsDialog dlg(this);
        if (dlg.exec() == QDialog::Accepted)
            applyAgentSettings(dlg);
    });
    agentSettingsAction->setObjectName(QStringLiteral("AgentSettingsMenuAction"));

    // 调试入口默认不进入生产界面，需要时通过环境变量显式开启。
    if (qEnvironmentVariableIntValue("DEEPLUX_SHOW_DEBUG_MENU") > 0) {
        QMenu* debugMenu = menuBar()->addMenu(tr("Debug"));
        debugMenu->setObjectName("DebugMenu");
        debugMenu->addAction(tr("Test 3D Render"), this, &MainWindow::onTest3DRender);
    }

    // 帮助菜单
    QMenu* helpMenu = menuBar()->addMenu(tr("帮助 (&H)"));
    QAction* aboutAction = helpMenu->addAction(tr("关于"), this, &MainWindow::onAbout);
    aboutAction->setObjectName(QStringLiteral("AboutMenuAction"));

    auto* appHeader = new QWidget(menuBar());
    appHeader->setObjectName("AppBrandHeader");
    auto* appHeaderLayout = new QHBoxLayout(appHeader);
    appHeaderLayout->setContentsMargins(10, 0, 10, 0);
    appHeaderLayout->setSpacing(8);

    auto* appIcon = new QLabel(appHeader);
    appIcon->setPixmap(AppIconProvider::icon(AppIconProvider::Icon::Home, 20, QColor("#1677C8")).pixmap(20, 20));
    appHeaderLayout->addWidget(appIcon);

    auto* appName = new QLabel(tr("DeepLux Vision"), appHeader);
    appName->setObjectName("AppBrandName");
    appHeaderLayout->addWidget(appName);

    auto* divider = new QFrame(appHeader);
    divider->setObjectName("AppBrandDivider");
    divider->setFrameShape(QFrame::VLine);
    divider->setFixedHeight(20);
    appHeaderLayout->addWidget(divider);

    auto* breadcrumb = new QWidget(appHeader);
    breadcrumb->setObjectName("ProjectBreadcrumb");
    breadcrumb->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    auto* breadcrumbLayout = new QHBoxLayout(breadcrumb);
    breadcrumbLayout->setContentsMargins(10, 0, 10, 0);
    breadcrumbLayout->setSpacing(6);

    auto* projectIcon = new QLabel(breadcrumb);
    projectIcon->setObjectName("ProjectBreadcrumbIcon");
    projectIcon->setPixmap(AppIconProvider::icon(AppIconProvider::Icon::Folder, 16, QColor("#2563EB")).pixmap(16, 16));
    breadcrumbLayout->addWidget(projectIcon);

    m_projectLabel = new QLabel(breadcrumb);
    m_projectLabel->setObjectName("ProjectBreadcrumbLabel");
    m_projectLabel->setMinimumWidth(100);
    m_projectLabel->setMaximumWidth(320);
    breadcrumbLayout->addWidget(m_projectLabel);
    appHeaderLayout->addWidget(breadcrumb);
    menuBar()->setCornerWidget(appHeader, Qt::TopLeftCorner);
    updateProjectContext(nullptr);
}

void MainWindow::setupToolBar() {
    m_mainToolbar = addToolBar(tr("主工具栏"));
    m_mainToolbar->setObjectName("MainToolBar");
    m_mainToolbar->setMovable(false);
    m_mainToolbar->setIconSize(QSize(24, 24));
    m_mainToolbar->setFixedHeight(ThemeManager::layoutMetrics().toolbarHeight);
    m_mainToolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);

    // 文件操作
    m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::NewFile, 24, QColor("#2563EB")),
                             tr("新建方案"), this, &MainWindow::onNewSolution);
    m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::OpenFolder, 24, QColor("#D97706")),
                             tr("打开"), this, &MainWindow::onOpenProject);
    m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Save, 24, QColor("#16a18a")), tr("保存"),
                             this, &MainWindow::onSaveProject);
    m_mainToolbar->addSeparator();

    // 运行控制
    QAction* runOnceAction =
        m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Play, 24, QColor("#16A34A")),
                                 tr("单次运行"), this, &MainWindow::onRunOnce);
    runOnceAction->setObjectName(QStringLiteral("RunOnceAction"));
    // 设计稿 .tbtn.primary：运行是主操作，用绿色实心按钮把它从一排次要按钮里区分出来。
    if (QToolButton* runButton = qobject_cast<QToolButton*>(m_mainToolbar->widgetForAction(runOnceAction))) {
        runButton->setObjectName(QStringLiteral("RunOnceButton"));
    }
    QAction* stepAction =
        m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Step, 24, QColor("#0F766E")), tr("单步"),
                                 this, &MainWindow::onStepRun);
    if (QToolButton* stepButton = qobject_cast<QToolButton*>(m_mainToolbar->widgetForAction(stepAction))) {
        stepButton->setObjectName(QStringLiteral("RunStepButton"));
        stepButton->setProperty("runState", QStringLiteral("idle"));
    }
    QAction* cycleAction =
        m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Cycle, 24, QColor("#2563EB")),
                                 tr("循环运行"), this, &MainWindow::onRunCycle);
    if (QToolButton* cycleButton = qobject_cast<QToolButton*>(m_mainToolbar->widgetForAction(cycleAction))) {
        cycleButton->setObjectName(QStringLiteral("RunCycleButton"));
        cycleButton->setProperty("runState", QStringLiteral("idle"));
    }
    m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Stop, 24, QColor("#DC2626")), tr("停止"),
                             this, &MainWindow::onStop);
    m_mainToolbar->addSeparator();

    // 快速测量（无需加入流程）
    m_quickMeasureAction =
        m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Laser, 20, QColor("#0891B2")),
                                 tr("快速测量"), this, &MainWindow::onQuickMeasure);
    m_quickMeasureAction->setCheckable(true);
    m_quickMeasureAction->setShortcut(QKeySequence(Qt::Key_M));
    // m_mainToolbar->addSeparator();

    // 快速标注（SAM）
    m_mainToolbar->addAction(AppIconProvider::icon(AppIconProvider::Icon::Design, 20, QColor("#7C3AED")),
                             tr("快速标注"), this, &MainWindow::onQuickAnnotate);
    // 方案列表和主题切换保留在菜单中，避免低频命令挤占主工具栏。

    // 设计稿 .runstate：右侧常驻运行状态胶囊，让「现在在跑什么」不必去日志里找。
    QWidget* toolbarSpacer = new QWidget(m_mainToolbar);
    toolbarSpacer->setObjectName(QStringLiteral("MainToolBarSpacer"));
    toolbarSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_mainToolbar->addWidget(toolbarSpacer);

    m_runStateChip = new QFrame(m_mainToolbar);
    m_runStateChip->setObjectName(QStringLiteral("RunStateChip"));
    m_runStateChip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    QHBoxLayout* chipLayout = new QHBoxLayout(m_runStateChip);
    chipLayout->setContentsMargins(10, 3, 12, 3);
    chipLayout->setSpacing(8);
    m_runStateDot = new QLabel(m_runStateChip);
    m_runStateDot->setObjectName(QStringLiteral("RunStateDot"));
    m_runStateDot->setFixedSize(8, 8);
    m_runStateText = new QLabel(m_runStateChip);
    m_runStateText->setObjectName(QStringLiteral("RunStateText"));
    chipLayout->addWidget(m_runStateDot);
    chipLayout->addWidget(m_runStateText);
    m_mainToolbar->addWidget(m_runStateChip);
    updateRunStateChip();

    // 顶栏两端外卷弧：透明、鼠标穿透，几何由 updateTopArcGeometry() 统一维护。
    m_topArcDecoration = new TopArcDecoration(this);
    m_topArcDecoration->setObjectName(QStringLiteral("TopArcDecoration"));
    m_topArcDecoration->setTheme(ThemeManager::tokens(m_isDarkTheme), ThemeManager::layoutMetrics());
}

void MainWindow::setupStatusBar() {
    QStatusBar* status = statusBar();
    status->setSizeGripEnabled(false); // 禁用右下角 resize grip，避免黑块

    // 设计稿 .statusbar：相机连接数是常驻全局信息；没有相机时不占位。
    m_cameraStatusLabel = new QLabel();
    m_cameraStatusLabel->setObjectName("CameraStatusLabel");
    m_cameraStatusLabel->hide();
    status->addPermanentWidget(m_cameraStatusLabel);

    m_runStatusLabel = new QLabel(tr("最近运行：—"));
    m_runStatusLabel->setObjectName("RunStatusLabel");
    m_runStatusLabel->setMinimumWidth(140);
    status->addPermanentWidget(m_runStatusLabel);

    // §3.7：Agent token 用量（llmUsageReported 写入；无用量时隐藏）
    m_agentTokenLabel = new QLabel();
    m_agentTokenLabel->setObjectName("AgentTokenStatusLabel");
    m_agentTokenLabel->setMinimumWidth(120);
    m_agentTokenLabel->hide();
    status->addPermanentWidget(m_agentTokenLabel);

    m_userLabel = new QLabel(tr("用户：未登录"));
    m_userLabel->setObjectName("UserStatusLabel");
    m_userLabel->setMinimumWidth(150);
    status->addPermanentWidget(m_userLabel);

    m_timeLabel = new QLabel();
    m_timeLabel->setObjectName("TimeStatusLabel");
    m_timeLabel->setMinimumWidth(150);
    status->addPermanentWidget(m_timeLabel);

    // 更新时间的定时器
    QTimer* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this,
            [this]() { m_timeLabel->setText(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss")); });
    timer->start(1000);
    status->showMessage(tr("就绪"));

    // 相机连接数只在状态真的变化时刷新，避免轮询设备列表。
    auto refreshCameraStatus = [this]() {
        if (!m_cameraStatusLabel) {
            return;
        }
        const QList<CameraStatus> cameras = CameraManager::instance().knownCameras();
        if (cameras.isEmpty()) {
            m_cameraStatusLabel->hide();
            return;
        }
        int connected = 0;
        for (const CameraStatus& camera : cameras) {
            if (camera.state == CameraState::Connected || camera.state == CameraState::Grabbing) {
                ++connected;
            }
        }
        m_cameraStatusLabel->setText(tr("相机 %1/%2 已连接").arg(connected).arg(cameras.size()));
        m_cameraStatusLabel->show();
    };
    connect(&CameraManager::instance(), &CameraManager::cameraConnected, this,
            [refreshCameraStatus](const QString&) { refreshCameraStatus(); });
    connect(&CameraManager::instance(), &CameraManager::cameraDisconnected, this,
            [refreshCameraStatus](const QString&) { refreshCameraStatus(); });
    connect(&CameraManager::instance(), &CameraManager::cameraStateChanged, this,
            [refreshCameraStatus](const QString&, CameraState) { refreshCameraStatus(); });
    connect(&CameraManager::instance(), &CameraManager::cameraDiscovered, this,
            [refreshCameraStatus](const QString&, const QString&) { refreshCameraStatus(); });
    refreshCameraStatus();
}

void MainWindow::updateProjectContext(Project* project) {
    if (!m_projectLabel) {
        return;
    }

    if (!project) {
        m_projectLabel->setText(tr("工程  /  未打开"));
        m_projectLabel->setToolTip(tr("当前未打开工程"));
        if (QWidget* breadcrumb = m_projectLabel->parentWidget()) {
            breadcrumb->adjustSize();
            breadcrumb->updateGeometry();
        }
        return;
    }

    QString name = project->name().trimmed();
    if (name.isEmpty() && !project->filePath().isEmpty()) {
        name = QFileInfo(project->filePath()).completeBaseName();
    }
    if (name.isEmpty()) {
        name = tr("未命名工程");
    }

    const QString breadcrumbText = tr("工程  /  %1").arg(name);
    m_projectLabel->setText(m_projectLabel->fontMetrics().elidedText(breadcrumbText, Qt::ElideMiddle, 190));
    m_projectLabel->setToolTip(project->filePath().isEmpty() ? tr("尚未保存") : project->filePath());
    if (QWidget* breadcrumb = m_projectLabel->parentWidget()) {
        breadcrumb->adjustSize();
        breadcrumb->updateGeometry();
    }
}

void MainWindow::resetModuleParameters(const QString& instanceId) {
    if (rejectBusyFlowEdit(tr("恢复模块默认参数"))) {
        if (m_inspectorPanel)
            m_inspectorPanel->refreshFromModule();
        return;
    }
    IModule* module = m_flowModules.value(instanceId, nullptr);
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(instanceId) : std::nullopt;
    if (!module || !project || !instance || !m_paramUndoStack)
        return;

    const QJsonObject before = instance->params;
    QJsonObject after = before;
    const QJsonObject defaults = module->defaultParams();
    for (auto it = defaults.begin(); it != defaults.end(); ++it) {
        if (!it.key().endsWith("_options"))
            after.insert(it.key(), it.value());
    }
    if (after == before)
        return;

    auto* command =
        new SetModuleParamCommand(module, project, instanceId, before, after, m_inspectorPanel, [this](bool succeeded) {
            if (!succeeded)
                statusBar()->showMessage(tr("恢复默认参数已过期，未应用任何更改"), 5000);
        });
    m_paramUndoStack->push(command);
}

void MainWindow::onProjectOpened(Project* project) {
    if (!project)
        return;

    m_pendingUserInputPauseModuleId.clear();
    m_pendingStepAfterUserInput = false;
    RunEngine::instance().stop();
    RunEngine::instance().clearModules();
    setUiRunningState(false, false);
    setStepMode(false);

    // 后台执行（设计 §7.3）：工程切换清空合并器待处理帧、最近帧与叠加，避免旧工程残留。
    // 同时清空 RunEngine 的最新帧槽位：迟到通知按 (jobId,runId) 取帧时必须取不到旧工程帧。
    if (m_imageCoalescer) {
        m_imageCoalescer->clearPending();
        m_imageCoalescer->clearExpectedIdentity();
    }
    RunEngine::instance().clearLatestDisplayFrames();
    m_hasDisplayFrame = false;
    m_latestDisplayFrame = DisplayFrame();
    m_viewportSourceModules.clear();
    if (m_displayManager) {
        clearMeasurementOverlays();
    }
    if (m_measurementResultsPanel) {
        m_measurementResultsPanel->clear();
    }

    // 清空参数撤销栈和脏标记
    if (m_paramUndoStack) {
        m_paramUndoStack->clear();
    }
    m_dirtyModuleIds.clear();
    m_activeMeasurementInputId.clear();
    m_pendingMeasurementInputId.clear();
    m_pendingMeasurementViewportId.clear();
    m_pendingMeasurementViewports.clear();
    clearDataSourceViewports();

    // 清空现有流程树
    // t28 F1：流程树 clear() 会删除 QTreeWidgetItem；先清空缓存指针，避免迟到信号使用悬空指针。
    m_currentExecutingItem = nullptr;
    m_processTreeController->clear();
    if (m_flowCanvas) {
        m_flowCanvas->loadFromProject(nullptr);
    }

    // 加载项目中已有的模块
    for (const ModuleInstance& inst : project->modules()) {
        m_processTreeController->addModule(inst);
    }
    if (m_flowCanvas) {
        m_flowCanvas->loadFromProject(project);
        // 显式绑定写回目标，避免多工程/脱离场景回退到全局 ProjectManager。
        m_flowCanvas->setProject(project);
        for (const ModuleInstance& inst : project->modules()) {
            if (inst.name.trimmed().isEmpty()) {
                if (FlowNodeItem* node = m_flowCanvas->nodeItem(inst.id))
                    node->setName(toolDisplayName(inst.moduleId, inst.name));
            }
            if (IModule* module = m_flowModules.value(inst.id, nullptr)) {
                m_flowCanvas->refreshNodePorts(inst.id, module->inputPorts(), module->outputPorts());
            }
        }
    }

    // 刷新数据源面板
    if (m_dataSourcePanel) {
        m_dataSourcePanel->refreshFromProject(project);
    }
    if (m_displayManager) {
        m_displayManager->applyViewportBindings(project->viewportLayout(), project->viewportBindings());
        // 与 splitOptions 顺序一致：Single=1 / Split2=2 / Split3=3 / Grid4=4。
        const int presetVal = static_cast<int>(project->viewportLayout());
        if (m_viewportLayoutActions[0])
            m_viewportLayoutActions[0]->setChecked(presetVal == 1);
        if (m_viewportLayoutActions[1])
            m_viewportLayoutActions[1]->setChecked(presetVal == 2);
        if (m_viewportLayoutActions[2])
            m_viewportLayoutActions[2]->setChecked(presetVal == 3);
        if (m_viewportLayoutActions[3])
            m_viewportLayoutActions[3]->setChecked(presetVal == 4);
        if (m_viewportOverviewAction && !m_displayManager->allViewports().isEmpty()) {
            const QSignalBlocker blocker(m_viewportOverviewAction);
            const ViewportBinding primaryBinding =
                m_displayManager->viewportBinding(m_displayManager->allViewports().first()->viewportId());
            m_viewportOverviewAction->setChecked(primaryBinding.sourceMode == ViewportSourceMode::FlowOverview);
        }
    }
    updateProjectContext(project);
    refreshFlowSelectorBar();

    // 连接 Project 信号
    disconnect(project, nullptr, this, nullptr);
    connect(project, &Project::flowsChanged, this, &MainWindow::refreshFlowSelectorBar);
    connect(project, &Project::activeFlowChanged, this, &MainWindow::refreshFlowSelectorBar);
    disconnect(project, nullptr, m_processTreeController, nullptr);
    connect(project, &Project::moduleAdded, m_processTreeController, &ProcessTreeController::onModuleAddedFromProject);
    connect(project, &Project::moduleRemoved, m_processTreeController,
            &ProcessTreeController::onModuleRemovedFromProject);
    connect(project, &Project::moduleMoved, m_processTreeController, &ProcessTreeController::onModuleMovedFromProject);
    connect(project, &Project::modulePositionChanged, this, [this, project](const QString& instanceId, int x, int y) {
        if (ProjectManager::instance().currentProject() != project || !m_flowCanvas)
            return;
        if (FlowNodeItem* node = m_flowCanvas->nodeItem(instanceId))
            node->setPos(x, y);
    });
    connect(project, &Project::moduleUpdated, this, [this, project](const ModuleInstance& instance) {
        if (ProjectManager::instance().currentProject() != project) {
            return;
        }
        const QString displayName =
            instance.name.trimmed().isEmpty() ? toolDisplayName(instance.moduleId, instance.name) : instance.name;
        if (QTreeWidgetItem* item = m_processTreeController->instanceItem(instance.id))
            item->setText(0, displayName);
        if (m_flowCanvas) {
            if (FlowNodeItem* node = m_flowCanvas->nodeItem(instance.id))
                node->setName(displayName);
        }
        if (IModule* module = m_flowModules.value(instance.id, nullptr)) {
            module->setParams(instance.params);
            if (m_flowCanvas) {
                m_flowCanvas->refreshNodePorts(instance.id, module->inputPorts(), module->outputPorts());
            }
        }
        m_modulesNeedSync = true;
        markModuleDirty(instance.id);
        if (m_inspectorPanel && m_inspectorPanel->currentInstanceId() == instance.id) {
            m_inspectorPanel->setEnabledState(instance.enabled);
            m_inspectorPanel->setBreakpointState(instance.breakpoint);
            m_inspectorPanel->setNoteState(instance.note);
            QPointer<ModuleInspectorPanel> inspector = m_inspectorPanel;
            const QString instanceId = instance.id;
            QMetaObject::invokeMethod(
                inspector.data(),
                [inspector, instanceId]() {
                    if (inspector && inspector->currentInstanceId() == instanceId) {
                        inspector->refreshFromModule();
                    }
                },
                Qt::QueuedConnection);
        }
        if (!m_selectedModuleId.isEmpty()) {
            refreshInspectorInputSources(m_selectedModuleId);
        }
    });
    connect(project, &Project::nameChanged, this, [this, project]() {
        if (ProjectManager::instance().currentProject() == project) {
            updateProjectContext(project);
        }
    });
    connect(project, &Project::connectionAdded, this, [this, project](const ModuleConnection& conn) {
        if (m_flowCanvas && m_flowCanvas->nodeItem(conn.fromModuleId) && m_flowCanvas->nodeItem(conn.toModuleId)) {
            const QString fromPort = conn.fromPort.isEmpty() ? QStringLiteral("image") : conn.fromPort;
            const QString toPort = conn.toPort.isEmpty() ? QStringLiteral("image") : conn.toPort;
            const QString edgeType = m_flowCanvas->resolveConnectionEdgeType(conn);
            // P0-fix: 防止 Project→Canvas→Project 回写循环
            m_flowCanvas->m_syncingFromProject = true;
            m_flowCanvas->addConnection(conn.fromModuleId, fromPort, conn.toModuleId, toPort, edgeType);
            m_flowCanvas->m_syncingFromProject = false;
        }
        m_modulesNeedSync = true;
        // 仅令入边目标模块及其下游失效：上游与兄弟分支的已运行输出与流程计时保持完整。
        markModuleDirty(conn.toModuleId);
        if (!m_selectedModuleId.isEmpty()) {
            refreshInspectorInputSources(m_selectedModuleId);
        }
    });
    // P1-fix: 旧信号——按节点对删除（兼容旧代码路径）
    connect(project, &Project::connectionRemoved, this, [this, project](const QString& fromId, const QString& toId) {
        if (m_flowCanvas) {
            m_flowCanvas->m_syncingFromProject = true;
            for (int i = m_flowCanvas->m_connections.size() - 1; i >= 0; --i) {
                FlowConnectionItem* conn = m_flowCanvas->m_connections[i];
                if (conn && conn->fromNodeId() == fromId && conn->toNodeId() == toId) {
                    m_flowCanvas->removeConnection(conn->fromNodeId(), conn->fromPortId(), conn->toNodeId(),
                                                   conn->toPortId());
                }
            }
            m_flowCanvas->m_syncingFromProject = false;
        }
        m_modulesNeedSync = true;
        markModuleDirty(toId);
        if (!m_selectedModuleId.isEmpty()) {
            refreshInspectorInputSources(m_selectedModuleId);
        }
    });
    // P1-fix: 新信号——按完整四元组精确删除一条连接
    connect(
        project, &Project::connectionRemovedWithPorts, this,
        [this, project](const QString& fromId, const QString& fromPort, const QString& toId, const QString& toPort) {
            if (m_flowCanvas) {
                m_flowCanvas->m_syncingFromProject = true;
                m_flowCanvas->removeConnection(fromId, fromPort, toId, toPort);
                m_flowCanvas->m_syncingFromProject = false;
            }
            m_modulesNeedSync = true;
            markModuleDirty(toId);
            if (!m_selectedModuleId.isEmpty()) {
                refreshInspectorInputSources(m_selectedModuleId);
            }
        });
    // B3/P0-1：Project::applyStructureTransaction 只发 structureChanged(origin)，
    // 这里统一处理跨栈撤销失效；画布连线重建与引擎同步由命令内的显式刷新完成。
    connect(project, &Project::structureChanged, this,
            [this, project](StructureEditOrigin origin) { invalidateReorderCommands(origin, project); });

    connect(project, &Project::dataSourceAdded, this, &MainWindow::onDataSourceAdded);
    connect(project, &Project::dataSourceRemoved, this, &MainWindow::onDataSourceRemoved);

    // B2：切换布局协调器目标工程（画布已在上面加载完成）。
    if (m_flowLayoutCoordinator) {
        m_flowLayoutCoordinator->setProject(project);
    }

    // 工程打开时自动恢复上次 Agent 会话（重启上下文恢复）：配置允许且当前对话为空时才恢复，
    // 不覆盖进行中的对话；sessionRestored/planUpdated/usageStatsUpdated 信号驱动面板刷新。
    // 检查点回滚触发的重入（m_suppressAgentAutoRestore）不恢复——回滚自带对话状态。
    if (ConfigManager::instance().groupBool("agent", "autoRestoreSession", true) && !m_suppressAgentAutoRestore &&
        !AgentController::instance().hasConversationHistory()) {
        AgentController::instance().restoreSessionForCurrentProject();
    }
}

void MainWindow::onProjectClosed() {
    if (m_flowLayoutCoordinator) {
        m_flowLayoutCoordinator->setProject(nullptr);
    }

    // 工程关闭/切换时隔离 Agent 对话：会话已随轮末自动保存持久化到 .dproj 目录，
    // 此处只清内存状态——否则新工程因「对话非空」跳过自动恢复，旧工程聊天记录
    // 泄漏进新工程，且下一轮末保存会把旧对话覆盖写入新工程的 session.json。
    // 在途确认批次保留（preservePendingTransaction）：由工程指纹过期机制优雅失效。
    AgentController::instance().clearConversation(true);
    if (m_agentChatPanel)
        m_agentChatPanel->restoreMessages(QList<AgentMessage>());
    // token 标签由 llmUsageReported 显示并残留；工程关闭时显式隐藏，避免旧工程用量滞留状态栏。
    if (m_agentTokenLabel)
        m_agentTokenLabel->hide();

    m_pendingUserInputPauseModuleId.clear();
    m_pendingStepAfterUserInput = false;
    // RunEngine borrows flow-module pointers; detach them before the controller deletes the modules.
    RunEngine::instance().stop();
    RunEngine::instance().clearModules();
    setUiRunningState(false, false);
    setStepMode(false);

    // 后台执行（设计 §7.3）：工程切换清空合并器待处理帧、最近帧与叠加，迟到帧不得污染新工程。
    // 同时清空 RunEngine 的最新帧槽位（旧 (jobId,runId) 的迟到通知必须取不到可渲染帧）。
    if (m_imageCoalescer) {
        m_imageCoalescer->clearPending();
        m_imageCoalescer->clearExpectedIdentity();
    }
    RunEngine::instance().clearLatestDisplayFrames();
    m_hasDisplayFrame = false;
    m_latestDisplayFrame = DisplayFrame();
    m_viewportSourceModules.clear();
    if (m_displayManager) {
        clearMeasurementOverlays();
    }
    if (m_measurementResultsPanel) {
        m_measurementResultsPanel->clear();
    }

    // P0: 先清空检查器，防止悬空模块指针
    m_selectedModuleId.clear();
    m_selectedRegionId.clear();
    m_flowCanvasExpanded = false;
    if (m_flowCanvas) {
        m_flowCanvas->setCanvasExpanded(false);
    }
    syncFlowCanvasModeLayout();
    m_activeMeasurementInputId.clear();
    m_pendingMeasurementInputId.clear();
    m_pendingMeasurementViewportId.clear();
    m_pendingMeasurementViewports.clear();
    if (m_inspectorPanel) {
        m_inspectorPanel->clear();
    }
    // 清空参数撤销栈和脏标记
    if (m_paramUndoStack) {
        m_paramUndoStack->clear();
    }
    m_dirtyModuleIds.clear();
    clearDataSourceViewports();

    // t28 F1：clear() 删除流程树 item；先清空执行项缓存，避免迟到 moduleFinished 写悬空指针。
    m_currentExecutingItem = nullptr;
    m_processTreeController->clear();
    if (m_flowCanvas) {
        m_flowCanvas->loadFromProject(nullptr);
        m_flowCanvas->setProject(nullptr);
    }
    if (m_dataSourcePanel) {
        m_dataSourcePanel->refreshFromProject(nullptr);
    }
    refreshFlowSelectorBar();
    updateProjectContext(nullptr);
}

void MainWindow::refreshItemDelegateThemes() {
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    if (m_processNodeDelegate) {
        m_processNodeDelegate->setTheme(tokens, metrics);
    }
    if (m_logLevelDelegate) {
        m_logLevelDelegate->setTheme(tokens, metrics);
    }
    if (m_processTree) {
        m_processTree->viewport()->update();
    }
    if (m_logTable) {
        m_logTable->viewport()->update();
    }
    // 工具箱分类数量用代码设色（QSS 无法只作用于第 2 列），主题切换需同步。
    if (m_toolBox) {
        m_toolBox->refreshCategoryColors(m_isDarkTheme);
    }
}

void MainWindow::refreshLegendDots() {
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const struct {
        const char* objectName;
        QString color;
    } entries[] = {{"ProcessLegendDotSuccess", tokens.green},
                   {"ProcessLegendDotRunning", tokens.accent},
                   {"ProcessLegendDotFailure", tokens.red},
                   {"ProcessLegendDotIdle", tokens.text3}};
    // 直接画圆点：这几个 QLabel 的全局 QSS 底色不渲染，局部 QSS 能上色但 border-radius
    // 不生效（画出来是方块）。自绘 pixmap 两条都绕开，形状与设计稿 .legend i 一致。
    constexpr int kDotSize = 8;
    for (const auto& entry : entries) {
        auto* dot = findChild<QLabel*>(QString::fromLatin1(entry.objectName));
        if (!dot) {
            continue;
        }
        QPixmap pm(kDotSize, kDotSize);
        pm.fill(Qt::transparent);
        QPainter painter(&pm);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(entry.color));
        painter.drawEllipse(QRectF(0, 0, kDotSize, kDotSize));
        painter.end();
        dot->setPixmap(pm);
    }
}

void MainWindow::updateRunStateChip() {
    if (!m_runStateChip || !m_runStateDot || !m_runStateText) {
        return;
    }
    // 状态只来自 UI 自己记录的标志，不在 UI 刷新路径里反查引擎/服务的互斥状态：
    // 那些查询有被持锁回调重入的风险，会把这个高频路径变成死锁点。
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);

    QString dotColor = tokens.text3;
    QString text = tr("空闲");
    if (m_runStatePaused) {
        dotColor = tokens.warn;
        text = m_currentExecutingName.isEmpty() ? tr("已暂停") : tr("已暂停 · %1").arg(m_currentExecutingName);
    } else if (m_isRunning) {
        dotColor = tokens.accent;
        const QString scope = m_isCycleMode ? tr("循环运行中") : tr("运行中");
        text = m_currentExecutingName.isEmpty() ? scope : QStringLiteral("%1 · %2").arg(scope, m_currentExecutingName);
    }
    // 色点颜色没变就不重设样式：setStyleSheet 会触发整棵子树 repolish，
    // 而这条路径在每次模块起止都会走一遍。
    if (dotColor != m_runStateDotColor) {
        m_runStateDotColor = dotColor;
        m_runStateDot->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 4px;").arg(dotColor));
    }
    m_runStateText->setText(text);
}

void MainWindow::refreshFlowSelectorBar() {
    if (!m_flowSelectorBar || !m_flowSelectorCombo) {
        return;
    }
    Project* project = ProjectManager::instance().currentProject();
    if (!project || project->flows().size() <= 1) {
        m_flowSelectorBar->setVisible(false);
        return;
    }
    const QSignalBlocker blocker(m_flowSelectorCombo);
    m_flowSelectorCombo->clear();
    int activeIdx = 0;
    const QList<ProjectFlow> flows = project->flows();
    for (int i = 0; i < flows.size(); ++i) {
        const QString label = flows[i].name.isEmpty() ? flows[i].id : flows[i].name;
        m_flowSelectorCombo->addItem(label, flows[i].id);
        if (flows[i].id == project->activeFlowId()) {
            activeIdx = i;
        }
    }
    m_flowSelectorCombo->setCurrentIndex(activeIdx);
    m_flowSelectorBar->setVisible(true);
}

void MainWindow::onAddProjectFlow() {
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return;
    }
    const int nextNum = qMax(2, project->flows().size() + 1);
    const QString id = QStringLiteral("flow_%1").arg(nextNum);
    const QString name = tr("工位 %1").arg(nextNum);
    if (project->addFlow(id, name)) {
        project->setActiveFlowId(id);
        refreshFlowSelectorBar();
    }
}

void MainWindow::refreshLogTabIcons() {
    if (!m_logTerminalTabs)
        return;
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const auto makeIcon = [&tokens](AppIconProvider::Icon kind) {
        QIcon icon;
        icon.addPixmap(AppIconProvider::icon(kind, 14, QColor(tokens.text2)).pixmap(QSize(14, 14)), QIcon::Normal);
        icon.addPixmap(AppIconProvider::icon(kind, 14, QColor(tokens.accent)).pixmap(QSize(14, 14)), QIcon::Selected);
        return icon;
    };
    const int terminalIndex = m_logTerminalTabs->indexOf(m_terminalWidget);
    if (terminalIndex >= 0)
        m_logTerminalTabs->setTabIcon(terminalIndex, makeIcon(AppIconProvider::Icon::Terminal));
    if (m_agentChatTabIndex >= 0)
        m_logTerminalTabs->setTabIcon(m_agentChatTabIndex, makeIcon(AppIconProvider::Icon::Agent));
}

void MainWindow::applyTheme() {
    // 首先更新 ConfigWidgetHelper 的全局主题状态
    ConfigWidgetHelper::setGlobalDarkTheme(m_isDarkTheme);

    // 更新所有子控件的 ConfigWidgetHelper 样式（包括对话框中的控件）
    ConfigWidgetHelper::updateAllWidgetsStyle(this, m_isDarkTheme);

    setStyleSheet(ThemeManager::styleSheet(m_isDarkTheme));

    // 更新自定义标题栏样式
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    // 日志页签图标跟随主题色（svg.ic{stroke:currentColor}）
    refreshLogTabIcons();

    // 页签数量徽标是自绘控件（QTabBar 的 tab button 不吃 QSS），主题切换必须显式扇出。
    // 创建处唯一，用 static_cast 即可（LogCountBadge 无 Q_OBJECT，不进 moc）。
    if (m_logCountBadge)
        static_cast<LogCountBadge*>(m_logCountBadge.data())->setTheme(tokens);

    // 自绘委托不经过 QSS，主题切换必须显式扇出，否则浅色主题下仍是深色色点。
    refreshItemDelegateThemes();
    // 图例色点走局部样式表，同样不随全局 QSS 自动更新。
    refreshLegendDots();
    updateRunStateChip();

    if (m_toolBoxDock && m_toolBoxDock->titleBarWidget()) {
        m_toolBoxDock->titleBarWidget()->setStyleSheet(QString());
    }
    if (m_logDock && m_logDock->titleBarWidget()) {
        // 交给全局 token QSS，避免浅色主题下残留深色标题栏。
        m_logDock->titleBarWidget()->setStyleSheet(QString());
        if (QLabel* label = m_logDock->titleBarWidget()->findChild<QLabel*>()) {
            label->setStyleSheet(QString());
        }
    }

    // Tree widget 样式由 ThemeManager 统一管理，不再局部覆盖

    if (QScrollArea* toolCategoryScroll = findChild<QScrollArea*>("ToolCategoryScroll")) {
        toolCategoryScroll->setStyleSheet(QString());
    }

    if (m_processStatusWidget) {
        m_processStatusWidget->setStyleSheet(QString());
    }

    // Process tool button 样式由 ThemeManager 统一管理，不再局部覆盖

    QWidget* procToolBar = findChild<QWidget*>("ProcessToolBar");
    if (procToolBar) {
        procToolBar->setStyleSheet(QString());
    }

    QWidget* viewToggleWidget = findChild<QWidget*>("ViewToggleWidget");
    if (viewToggleWidget) {
        viewToggleWidget->setStyleSheet(QString());
    }

    QWidget* toolPanelWidget = findChild<QWidget*>("ToolPanelWidget");
    if (toolPanelWidget) {
        toolPanelWidget->setStyleSheet(QString());
    }
    QWidget* processPanelWidget = findChild<QWidget*>("ProcessPanelWidget");
    if (processPanelWidget) {
        processPanelWidget->setStyleSheet(QString());
    }
    QWidget* imageDisplayWidget = findChild<QWidget*>("ImageDisplayWidget");
    if (imageDisplayWidget) {
        imageDisplayWidget->setStyleSheet(QString());
    }
    if (m_logDock) {
        m_logDock->setStyleSheet(QString());
    }
    if (m_logTable) {
        m_logTable->setFrameShape(QFrame::NoFrame);
        m_logTable->setStyleSheet(
            QString("QTableWidget#LogTable { background-color: %1; color: %2; border: none; outline: none; "
                    "gridline-color: %3; font-size: %4px; font-family: %5; }"
                    "QTableWidget#LogTable::item { border-bottom: 1px solid %3; }"
                    "QTableWidget#LogTable::item:selected { background-color: %6; color: %7; }"
                    "QHeaderView::section { background-color: %8; color: %2; padding: 5px; border: none; "
                    "border-bottom: 1px solid %3; font-size: %4px; }"
                    "QTableCornerButton::section { background-color: %8; border: none; }")
                .arg(tokens.panel, tokens.text1, tokens.borderSoft, QString::number(metrics.baseFontSize),
                     ThemeManager::sansFamily(), tokens.accent, m_isDarkTheme ? tokens.page : QStringLiteral("#ffffff"),
                     tokens.raised));
    }

    if (m_processTabWidget) {
        m_processTabWidget->setStyleSheet(QString());
    }
    if (m_logTerminalTabs) {
        // 统一走全局 QSS 的圆角选中底 + 主色文字规则。
        m_logTerminalTabs->setStyleSheet(QString());
    }

    // 更新 DisplayManager 中的 Viewport 样式
    if (m_displayManager) {
        m_displayManager->applyTheme(m_isDarkTheme);
    }

    // 问题 3: 画布主题跟随
    if (m_flowCanvas) {
        m_flowCanvas->applyTheme(m_isDarkTheme);
    }

    // 检查器面板主题
    if (m_inspectorPanel) {
        m_inspectorPanel->applyTheme(m_isDarkTheme);
    }
    if (m_measurementResultsPanel) {
        m_measurementResultsPanel->applyTheme(m_isDarkTheme);
    }

    // 更新 Terminal 主题颜色
    if (m_terminalWidget) {
        const QColor termFg(tokens.text1);
        const QColor termBg(tokens.panel);
        const QColor termSel(tokens.focusRing);
        m_terminalWidget->setThemeColors(termFg, termBg, termSel);
    }

    // 更新 Agent Chat 面板主题
    if (m_agentChatPanel) {
        m_agentChatPanel->applyTheme(m_isDarkTheme);
    }

    // 更新 Agent Action Log 主题
    if (m_agentActionLogWidget) {
        m_agentActionLogWidget->applyTheme(m_isDarkTheme);
    }

    if (m_samAnnotatorDialog) {
        m_samAnnotatorDialog->applyTheme(m_isDarkTheme);
    }

    if (m_topArcDecoration) {
        m_topArcDecoration->setTheme(tokens, metrics);
        updateTopArcGeometry();
    }
    refreshPanelCorners();
}

void MainWindow::attachPanelCorner(QWidget* host) {
    if (!host || host->findChild<PanelCornerOverlay*>(QString(), Qt::FindDirectChildrenOnly)) {
        return;
    }
    // 不在这里登记指针：面板/视口会随数据源切换被销毁，登记表就得跟着做生命周期管理。
    // 刷新时按控件树查找（refreshPanelCorners），天然不会命中已销毁的对象。
    new PanelCornerOverlay(host, ThemeManager::layoutMetrics().panelRadius);
}

void MainWindow::refreshPanelCorners() {
    const ThemeTokens tokens = ThemeManager::tokens(m_isDarkTheme);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    // 面板都落在 splitter 里，圆角外露出 workspace；日志 Dock 的原生角落还需补回面板底色。
    const QList<PanelCornerOverlay*> overlays = findChildren<PanelCornerOverlay*>();
    for (PanelCornerOverlay* overlay : overlays) {
        const QColor cornerFill = overlay->parentWidget() == m_logDock ? QColor(tokens.panel) : QColor();
        overlay->setAppearance(QColor(tokens.border), QColor(tokens.workspace), metrics.panelRadius, cornerFill);
    }
}

void MainWindow::updateTopArcGeometry() {
    if (!m_topArcDecoration || !m_mainToolbar) {
        return;
    }
    const int bottomY = m_mainToolbar->mapTo(this, QPoint(0, m_mainToolbar->height())).y();
    const int height = ThemeManager::layoutMetrics().arcRadius + 1;
    m_topArcDecoration->setGeometry(0, bottomY, width(), height);
    m_topArcDecoration->raise();
    m_topArcDecoration->update();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    // 处理流程树的双击事件 — 普通双击打开检查器（切换到参数页）
    if (m_processTree && event->type() == QEvent::MouseButtonDblClick) {
        QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
        QTreeWidgetItem* item = nullptr;

        if (watched == m_processTree) {
            item = m_processTree->itemAt(mouseEvent->pos());
        } else if (m_processTree->viewport() && watched == m_processTree->viewport()) {
            item = m_processTree->itemAt(mouseEvent->pos());
        }

        if (item && item->data(0, Qt::UserRole).toString() == "flow_item") {
            QString instanceName = item->data(0, Qt::UserRole + 1).toString();
            if (!instanceName.isEmpty()) {
                // 普通双击打开检查器（切换到参数页）
                selectModule(instanceName, true, true, false);
                if (m_inspectorPanel) {
                    m_inspectorPanel->showParamsTab();
                }
            }
            return true;
        }
    }

    // 主视图：拖放处理文件
    QWidget* imgWidget = m_displayManager ? m_displayManager->centralDisplay() : nullptr;
    if (imgWidget) {
        // 主视图的拖放事件可能由子视口接收，检查 watched 是否是 imgWidget 或其后代
        bool isMainView = (watched == imgWidget);
        if (!isMainView) {
            QWidget* w = qobject_cast<QWidget*>(watched);
            while (w) {
                if (w == imgWidget) {
                    isMainView = true;
                    break;
                }
                w = w->parentWidget();
            }
        }
        if (isMainView && event->type() == QEvent::DragEnter) {
            QDragEnterEvent* de = static_cast<QDragEnterEvent*>(event);
            if (de->mimeData()->hasUrls()) {
                QList<QUrl> urls = de->mimeData()->urls();
                if (!urls.isEmpty()) {
                    QString ext = QFileInfo(urls.first().toLocalFile()).suffix().toLower();
                    QStringList supported = {"png", "jpg", "jpeg", "bmp", "tif", "tiff", "ply"};
                    if (supported.contains(ext)) {
                        de->acceptProposedAction();
                        return true;
                    }
                }
            }
        }
        if (event->type() == QEvent::Drop) {
            QDropEvent* de = static_cast<QDropEvent*>(event);
            if (de->mimeData()->hasUrls()) {
                QList<QUrl> urls = de->mimeData()->urls();
                if (!urls.isEmpty()) {
                    QString filePath = urls.first().toLocalFile();
                    importFile(filePath);
                    de->acceptProposedAction();
                    return true;
                }
            }
        }
    }

    // 处理流程树的键盘删除
    if (m_processTreeController && (watched == m_processTree || watched == m_processTree->viewport()) &&
        event->type() == QEvent::KeyPress) {
        QKeyEvent* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Delete) {
            QList<QTreeWidgetItem*> selected = m_processTreeController->selectedItems();
            if (!selected.isEmpty()) {
                if (rejectBusyFlowEdit(tr("删除模块")))
                    return true;
                QTreeWidgetItem* item = selected.first();
                QString instanceName = item->data(0, Qt::UserRole + 1).toString();
                m_processTreeController->removeFlowModule(instanceName);
            }
            return true;
        }
    }

    // 处理拖放到流程树
    if (m_processTreeController) {
        QTreeWidget* tree = m_processTreeController->tree();
        QWidget* processViewport = tree->viewport();
        if (processViewport && watched == processViewport &&
            (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove ||
             event->type() == QEvent::Drop)) {
            QDropEvent* dropEvent = static_cast<QDropEvent*>(event);
            if (rejectBusyFlowEdit(tr("编辑流程"))) {
                dropEvent->ignore();
                return true;
            }

            // 获取拖放的数据
            const QMimeData* mimeData = dropEvent->mimeData();
            if (!mimeData) {
                return QMainWindow::eventFilter(watched, event);
            }

            auto insertRowForDrop = [this, tree, dropEvent]() {
                QTreeWidgetItem* hoverItem = tree->itemAt(dropEvent->pos());
                if (!hoverItem) {
                    return tree->topLevelItemCount();
                }

                const QRect itemRect = tree->visualItemRect(hoverItem);
                const int itemMiddle = itemRect.top() + itemRect.height() / 2;
                const int hoverRow = tree->indexOfTopLevelItem(hoverItem);
                return dropEvent->pos().y() < itemMiddle ? hoverRow : hoverRow + 1;
            };

            const QString payloadPluginId = PluginDragPayload::pluginId(mimeData);
            const QString pluginAlias = payloadPluginId.isEmpty() ? PluginDragPayload::pluginName(mimeData) : QString();
            const QString pluginName =
                PluginManager::instance().resolveModuleName(payloadPluginId.isEmpty() ? pluginAlias : payloadPluginId);
            const QString draggedFlowInstanceId = PluginDragPayload::flowInstanceId(mimeData);
            const bool hasPluginPayload = !pluginName.isEmpty() && draggedFlowInstanceId.isEmpty();
            const bool isToolBoxDrop = (dropEvent->source() == m_toolBox->treeWidget() ||
                                        dropEvent->source() == m_toolBox->treeWidget()->viewport())
                                           ? hasPluginPayload
                                           : (!dropEvent->source() && hasPluginPayload);
            QTreeWidgetItem* selectedFlowItem = m_processTreeController->currentItem();
            const bool hasSelectedFlowPayload =
                pluginName.isEmpty() && !draggedFlowInstanceId.isEmpty() && selectedFlowItem &&
                selectedFlowItem->data(0, Qt::UserRole).toString() == "flow_item" &&
                selectedFlowItem->data(0, Qt::UserRole + 1).toString() == draggedFlowInstanceId;
            const bool isProcessTreeSource = dropEvent->source() == tree || dropEvent->source() == tree->viewport();
            const bool isProcessTreeDrop = (isProcessTreeSource || !dropEvent->source()) && hasSelectedFlowPayload;
            if (!isToolBoxDrop && !isProcessTreeDrop) {
                dropEvent->ignore();
                return true;
            }

            if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
                if (mimeData->hasFormat("application/x-qabstractitemmodeldatalist")) {
                    dropEvent->setDropAction(isProcessTreeDrop ? Qt::MoveAction : Qt::CopyAction);
                    dropEvent->accept();
                    return true;
                }
                dropEvent->ignore();
                return true;
            }

            if (isProcessTreeDrop && mimeData->hasFormat("application/x-qabstractitemmodeldatalist")) {
                QTreeWidgetItem* sourceItem = m_processTreeController->currentItem();
                if (!sourceItem || sourceItem->data(0, Qt::UserRole).toString() != "flow_item") {
                    dropEvent->ignore();
                    return true;
                }

                const int sourceRow = m_processTreeController->indexOfTopLevelItem(sourceItem);
                const int insertRow = insertRowForDrop();
                if (sourceRow < 0 || insertRow == sourceRow || insertRow == sourceRow + 1) {
                    dropEvent->setDropAction(Qt::MoveAction);
                    dropEvent->accept();
                    return true;
                }

                // B3.4：事件在此被消费（返回 true），QTreeWidget 自身不会重排 item；
                // 树/画布/引擎的刷新统一由 handleProcessTreeReorder 内的事务提交完成，
                // 校验失败时按当前 displayOrder 复位。
                handleProcessTreeReorder(sourceRow, insertRow);

                dropEvent->setDropAction(Qt::MoveAction);
                dropEvent->accept();
                return true;
            }

            // 检查是否有来自工具箱的拖放
            if (isToolBoxDrop && mimeData->hasFormat("application/x-qabstractitemmodeldatalist")) {
                if (!pluginName.isEmpty()) {
                    if (!ProjectManager::instance().currentProject() && !ProjectManager::instance().newProject()) {
                        Logger::instance().error(tr("无法创建工程，不能添加插件：%1").arg(pluginName), "Flow");
                        dropEvent->ignore();
                        return true;
                    }

                    beginPendingToolboxDrop(pluginName, insertRowForDrop());

                    dropEvent->setDropAction(Qt::CopyAction);
                    dropEvent->accept();
                    return true;
                }
                // MIME 载荷不包含有效插件 ID，拒绝处理。
                return true;
            }
            // Not a plugin drop, let default handling occur
            return QMainWindow::eventFilter(watched, event);
        }
    }

    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::beginPendingToolboxDrop(const QString& pluginName, int insertRow, const QPointF& canvasPosition,
                                         bool positionCanvasNode) {
    m_processTreeController->hideHintLabel();
    QTreeWidgetItem* item = new QTreeWidgetItem();
    item->setFlags((item->flags() | Qt::ItemIsDragEnabled) & ~Qt::ItemIsDropEnabled);
    m_processTreeController->insertTopLevelItem(insertRow, item);

    QString instanceName = pluginName;
    int counter = 1;
    while (m_processTreeController->isUsedName(instanceName)) {
        instanceName = QString("%1_%2").arg(pluginName).arg(counter++);
    }
    m_processTreeController->insertUsedName(instanceName);
    item->setData(0, Qt::UserRole, "flow_item");
    item->setData(0, Qt::UserRole + 1, instanceName);
    item->setData(0, Qt::UserRole + 2, pluginName);
    const QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    item->setData(0, Qt::UserRole + 3, token);
    m_processTreeController->insertPendingInsertion(instanceName, item, token);
    schedulePendingToolboxDrop(pluginName, instanceName, item, token, ProjectManager::instance().currentProject(),
                               canvasPosition, positionCanvasNode);
}

void MainWindow::schedulePendingToolboxDrop(const QString& pluginName, const QString& instanceName,
                                            QTreeWidgetItem* item, const QString& token, Project* targetProject,
                                            const QPointF& canvasPosition, bool positionCanvasNode) {
    QPointer<Project> guardedProject(targetProject);
    QTimer::singleShot(
        0, this, [this, pluginName, instanceName, item, token, guardedProject, canvasPosition, positionCanvasNode]() {
            commitPendingToolboxDrop(pluginName, instanceName, item, token, guardedProject.data(), canvasPosition,
                                     positionCanvasNode);
        });
}

void MainWindow::commitPendingToolboxDrop(const QString& pluginName, const QString& instanceName, QTreeWidgetItem* item,
                                          const QString& token, Project* targetProject, const QPointF& canvasPosition,
                                          bool positionCanvasNode) {
    auto discardPlaceholder = [this, &instanceName, item, &token]() {
        if (m_processTreeController)
            m_processTreeController->discardPendingInsertion(instanceName, item, token);
    };
    auto validPendingDrop = [this, instanceName, item, token, targetProject]() {
        return !RunEngine::instance().isBusy() && targetProject &&
               ProjectManager::instance().currentProject() == targetProject && m_processTreeController &&
               m_processTreeController->isPendingInsertion(instanceName, item, token);
    };

    if (!validPendingDrop()) {
        statusBar()->showMessage(tr("运行状态或工程已变化，未添加插件"), 5000);
        discardPlaceholder();
        return;
    }

    IModule* module = PluginManager::instance().createModule(pluginName);
    if (!module) {
        Logger::instance().error(tr("无法创建插件：%1").arg(pluginName), "Flow");
        statusBar()->showMessage(tr("无法创建插件：%1").arg(pluginName), 5000);
        discardPlaceholder();
        return;
    }
    if (!module->initialize()) {
        Logger::instance().error(tr("插件初始化失败：%1").arg(pluginName), "Flow");
        statusBar()->showMessage(tr("插件初始化失败：%1").arg(pluginName), 5000);
        PluginManager::instance().destroyModule(module);
        discardPlaceholder();
        return;
    }
    if (!validPendingDrop()) {
        module->shutdown();
        PluginManager::instance().destroyModule(module);
        statusBar()->showMessage(tr("运行状态或工程已变化，未添加插件"), 5000);
        discardPlaceholder();
        return;
    }

    m_processTreeController->completePendingInsertion(instanceName, token);
    const QString displayName = toolDisplayName(pluginName, module->name());
    item->setText(0, displayName);
    item->setIcon(0, module->icon());
    m_flowModules.insert(instanceName, module);
    m_modulesNeedSync = true;
    ModuleInstance inst;
    inst.id = instanceName;
    inst.moduleId = pluginName;
    inst.name = displayName;
    if (positionCanvasNode) {
        inst.posX = qRound(canvasPosition.x());
        inst.posY = qRound(canvasPosition.y());
    }
    targetProject->addModule(inst);
    targetProject->moveModule(instanceName, m_processTreeController->indexOfTopLevelItem(item));
    if (positionCanvasNode && m_flowCanvas) {
        if (FlowNodeItem* node = m_flowCanvas->nodeItem(instanceName))
            node->setPos(canvasPosition);
    }
    Logger::instance().info(tr("已添加插件到流程：%1 (%2)").arg(displayName).arg(instanceName), "Flow");
    selectModule(instanceName, true);
}

// ===== 阶段 9: 自适应布局与状态保存 =====

void MainWindow::saveSettings() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "DeepLux", "DeepLuxVision");

    // 主窗口尺寸和位置
    settings.beginGroup("MainWindow");
    settings.setValue("geometry", saveGeometry());
    settings.setValue("state", saveState());
    settings.setValue("toolPanelUserClosed", m_toolPanelUserClosed);
    settings.endGroup();

    // Splitter 状态
    settings.beginGroup("Splitters");
    if (m_mainSplitter) {
        settings.setValue("mainSplitter", m_mainSplitter->saveState());
    }
    if (m_rightSplitter) {
        settings.setValue("rightSplitter", m_rightSplitter->saveState());
    }
    if (m_rightTopSplitter) {
        settings.setValue("rightTopSplitter", m_rightTopSplitter->saveState());
    }
    settings.endGroup();

    // 检查器状态
    settings.beginGroup("Inspector");
    if (m_inspectorPanel) {
        settings.setValue("mode", static_cast<int>(m_inspectorPanel->layoutMode()));
        settings.setValue("pinned", m_inspectorPanel->isPinned());
        settings.setValue("userOverride", m_inspectorPanel->userOverrideMode());
    }
    settings.setValue("closed", m_inspectorClosed);
    // 检查器宽度
    if (m_rightTopSplitter) {
        const auto sizes = m_rightTopSplitter->sizes();
        if (sizes.size() >= 3) {
            settings.setValue("width", sizes.at(2));
        }
    }
    settings.endGroup();

    // 底部面板高度
    settings.beginGroup("BottomPanel");
    if (m_rightSplitter) {
        const auto sizes = m_rightSplitter->sizes();
        if (sizes.size() >= 2) {
            settings.setValue("height", sizes.at(1));
        }
    }
    settings.endGroup();
}

void MainWindow::loadSettings() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "DeepLux", "DeepLuxVision");

    // 主窗口尺寸和位置
    settings.beginGroup("MainWindow");
    m_toolPanelUserClosed = settings.value("toolPanelUserClosed", false).toBool();
    const QByteArray geometry = settings.value("geometry").toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }
    const QByteArray state = settings.value("state").toByteArray();
    if (!state.isEmpty()) {
        restoreState(state);
    }
    settings.endGroup();

    // Splitter 状态
    settings.beginGroup("Splitters");
    if (m_mainSplitter) {
        const QByteArray data = settings.value("mainSplitter").toByteArray();
        if (!data.isEmpty()) {
            m_mainSplitter->restoreState(data);
        }
    }
    if (m_rightSplitter) {
        const QByteArray data = settings.value("rightSplitter").toByteArray();
        if (!data.isEmpty()) {
            m_rightSplitter->restoreState(data);
        }
    }
    if (m_rightTopSplitter) {
        const QByteArray data = settings.value("rightTopSplitter").toByteArray();
        if (!data.isEmpty()) {
            m_rightTopSplitter->restoreState(data);
        }
    }
    settings.endGroup();

    // 检查器状态
    settings.beginGroup("Inspector");
    m_inspectorClosed = settings.value("closed", false).toBool();
    if (m_inspectorPanel) {
        const int modeInt = settings.value("mode", static_cast<int>(ModuleInspectorPanel::LayoutMode::Docked)).toInt();
        m_inspectorPanel->setLayoutMode(static_cast<ModuleInspectorPanel::LayoutMode>(modeInt));
        m_inspectorPanel->setPinned(settings.value("pinned", false).toBool());
        m_inspectorPanel->setUserOverrideMode(settings.value("userOverride", false).toBool());
    }
    settings.endGroup();

    // 如果检查器上次被关闭，则隐藏
    if (m_inspectorClosed && m_inspectorPanel) {
        m_inspectorPanel->setVisible(false);
    }

    // 自适应布局
    updateToolPanelResponsiveVisibility();
    adaptInspectorLayout();
}

void MainWindow::updateToolPanelResponsiveVisibility() {
    if (!m_toolBoxDock || m_focusMode) {
        return;
    }

    const bool shouldBeVisible = !m_toolPanelUserClosed && width() >= kToolPanelResponsiveMinWidth;
    if (m_toolBoxDock->isHidden() == shouldBeVisible) {
        m_toolBoxDock->setVisible(shouldBeVisible);
    }
    if (m_viewToolPanelAction && m_viewToolPanelAction->isChecked() != shouldBeVisible) {
        const QSignalBlocker blocker(m_viewToolPanelAction);
        m_viewToolPanelAction->setChecked(shouldBeVisible);
    }
}

void MainWindow::syncFlowCanvasModeLayout() {
    QWidget* processPanel = findChild<QWidget*>(QStringLiteral("ProcessPanelWidget"));
    QWidget* imageDisplay = findChild<QWidget*>(QStringLiteral("ImageDisplayWidget"));
    if (!processPanel || !m_processTabWidget) {
        return;
    }
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    const bool canvasActive = (m_processTabWidget->currentWidget() == m_flowCanvas);
    if (!canvasActive) {
        m_flowCanvasExpanded = false;
        if (m_flowCanvas) {
            m_flowCanvas->setCanvasExpanded(false);
        }
        processPanel->setMaximumWidth(metrics.flowPanelWidth + 40);
        if (imageDisplay) {
            imageDisplay->setMinimumWidth(520);
        }
    } else {
        processPanel->setMaximumWidth(QWIDGETSIZE_MAX);
        if (imageDisplay) {
            imageDisplay->setMinimumWidth(m_flowCanvasExpanded ? 260 : 520);
        }
    }
    adaptInspectorLayout();
}

void MainWindow::adaptInspectorLayout() {
    if (!m_inspectorPanel) {
        return;
    }

    const int windowWidth = width();
    const bool canvasActive = m_processTabWidget && (m_processTabWidget->currentWidget() == m_flowCanvas);
    const int minMainView = (canvasActive && m_flowCanvasExpanded) ? 260 : 520; // 主视图最小宽度
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    // 计算左侧工具面板 + 流程面板的宽度
    int leftWidth = 0;
    if (m_mainSplitter && m_mainSplitter->count() >= 1) {
        leftWidth = m_mainSplitter->sizes().value(0, metrics.toolPanelWidth);
    }
    // 工具面板隐藏后，左侧宽度应视为 0
    if (m_toolBoxDock && !m_toolBoxDock->isVisible()) {
        leftWidth = 0;
    }

    // 窗口宽度 < 1200px：保留足够宽度完整显示 220px 流程节点。
    // 切换到画布且宽屏或用户点击“展开画布”时，释放宽度让节点连线有充足编辑空间。
    int flowPanelWidth = 0;
    if (m_rightTopSplitter && m_rightTopSplitter->count() >= 1) {
        flowPanelWidth = m_rightTopSplitter->sizes().value(0, 300);
    }
    const int handleW = metrics.splitterHandleWidth * 3;
    int desiredFlowWidth = (windowWidth < 1200) ? 260 : metrics.flowPanelWidth;
    if (canvasActive && m_flowCanvasExpanded) {
        desiredFlowWidth = qMax(metrics.flowPanelWidth + 120, (windowWidth - leftWidth - handleW) * 55 / 100);
    } else if (canvasActive && windowWidth >= 1400) {
        desiredFlowWidth = 460;
    }
    QWidget* procPanel = findChild<QWidget*>("ProcessPanelWidget");
    if (procPanel) {
        const int minFlow = (windowWidth < 1200) ? 260 : metrics.flowPanelWidth;
        procPanel->setMinimumWidth(minFlow);
    }
    if (m_rightTopSplitter && m_rightTopSplitter->count() >= 3 && flowPanelWidth != desiredFlowWidth) {
        QList<int> sizes = m_rightTopSplitter->sizes();
        const int delta = desiredFlowWidth - sizes.value(0, 0);
        // 从主视图借出或归还宽度，保持 splitter 总宽不变
        if (sizes.size() >= 2) {
            sizes[0] = desiredFlowWidth;
            sizes[1] = qMax(minMainView, sizes.value(1, 0) - delta);
            m_rightTopSplitter->setSizes(sizes);
        }
        flowPanelWidth = desiredFlowWidth;
    }

    if (m_inspectorClosed || m_inspectorPanel->userOverrideMode()) {
        return;
    }

    // 可用宽度 = 窗口宽度 - 左侧 - 流程面板 - splitter handle 宽度
    const int available = windowWidth - leftWidth - flowPanelWidth - handleW;

    ModuleInspectorPanel::LayoutMode newMode = m_inspectorPanel->layoutMode();

    if (available < minMainView + 32) {
        // 小窗口：浮动模式
        newMode = ModuleInspectorPanel::LayoutMode::Floating;
    } else if (available < minMainView + metrics.inspectorMinWidth) {
        // 中等宽度：折叠为 32px 侧栏
        newMode = ModuleInspectorPanel::LayoutMode::Collapsed;
    } else {
        // 宽屏：正常停靠
        newMode = ModuleInspectorPanel::LayoutMode::Docked;
    }

    if (newMode != m_inspectorPanel->layoutMode()) {
        // Floating 模式：从 splitter 移除检查器，插入命名占位以便后续恢复
        if (newMode == ModuleInspectorPanel::LayoutMode::Floating && m_rightTopSplitter &&
            m_rightTopSplitter->indexOf(m_inspectorPanel) >= 0) {
            QWidget* placeholder = new QWidget();
            placeholder->setObjectName(QStringLiteral("InspectorPlaceholder"));
            m_rightTopSplitter->replaceWidget(m_rightTopSplitter->indexOf(m_inspectorPanel), placeholder);
        }
        // Docked/Collapsed 模式：如果检查器不在 splitter 中，加回
        if ((newMode == ModuleInspectorPanel::LayoutMode::Docked ||
             newMode == ModuleInspectorPanel::LayoutMode::Collapsed) &&
            m_rightTopSplitter && m_rightTopSplitter->indexOf(m_inspectorPanel) < 0) {
            // 先找到占位控件并删除，避免占位累积
            for (int i = 0; i < m_rightTopSplitter->count(); ++i) {
                QWidget* w = m_rightTopSplitter->widget(i);
                if (w && w->objectName() == QStringLiteral("InspectorPlaceholder")) {
                    // 用检查器替换占位，随后删除占位
                    m_rightTopSplitter->replaceWidget(i, m_inspectorPanel);
                    w->deleteLater();
                    break;
                }
            }
            if (m_rightTopSplitter->indexOf(m_inspectorPanel) < 0) {
                m_rightTopSplitter->addWidget(m_inspectorPanel);
            }
        }
        m_inspectorPanel->setLayoutMode(newMode);
        if (newMode == ModuleInspectorPanel::LayoutMode::Floating) {
            // Qt::Tool 仍是顶层窗口，但需要主窗口作为所有者，随主窗口关闭/销毁。
            m_inspectorPanel->setParent(this);
            m_inspectorPanel->setWindowFlags(Qt::Tool);
            m_inspectorPanel->show();
        }
        // 高: 折叠/展开后重分配 splitter 空间
        if (m_rightTopSplitter) {
            QList<int> sizes = m_rightTopSplitter->sizes();
            const int inspIdx = m_rightTopSplitter->indexOf(m_inspectorPanel);
            if (inspIdx >= 0 && inspIdx < sizes.size()) {
                if (newMode == ModuleInspectorPanel::LayoutMode::Collapsed) {
                    int freed = sizes[inspIdx] - 32;
                    sizes[inspIdx] = 32;
                    if (sizes.size() > 1)
                        sizes[1] += freed; // 给主视图
                } else if (newMode == ModuleInspectorPanel::LayoutMode::Docked) {
                    const int added = metrics.inspectorWidth - sizes[inspIdx];
                    sizes[inspIdx] = metrics.inspectorWidth;
                    if (sizes.size() > 1)
                        sizes[1] = qMax(620, sizes[1] - added);
                }
                m_rightTopSplitter->setSizes(sizes);
            }
        }
    }

    // 确保主视图宽度在任何模式下不低于 620px
    if (m_rightTopSplitter && m_rightTopSplitter->count() >= 2) {
        QList<int> sizes = m_rightTopSplitter->sizes();
        if (sizes.size() >= 2 && sizes.value(1, 0) < minMainView) {
            // 修正：将主视图（index 1）设为至少 620px
            int deficit = minMainView - sizes.value(1, 0);
            if (sizes.value(0, 0) > minMainView + deficit) {
                sizes[0] = sizes.value(0, 0) - deficit;
                sizes[1] = minMainView;
                m_rightTopSplitter->setSizes(sizes);
            }
        }
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    // 弹出独立窗口（Phase 4）：关闭请求一进来就把所有弹出内容归位、宿主窗口销毁，
    // 避免关闭窗口路径上遗留悬空顶层窗口；即使后续因运行中/未保存被忽略，
    // 内容也已安全回到主窗口网格。
    restoreAllDetachedContent();
    FlowExecutionService& service = FlowExecutionService::instance();
    // 后台执行（设计 §5.3 #7 / §8.1）：以 Service 状态判断是否有 job——Cycle 两轮之间
    // 引擎可能已 Idle，但 Service 仍 Running。有 job 时只请求停止并忽略本次关闭，
    // 由 jobFinished 再次触发 close；不得在 GUI 线程同步等待（gui 模块可能正阻塞回 GUI）。
    if (service.isActive() || RunEngine::instance().isBusy()) {
        m_closeWhenRunFinishes = true;
        if (service.isActive()) {
            m_closeAwaitingServiceJob = true;
            if (m_deferredCloseJobFinishedConn) {
                QObject::disconnect(m_deferredCloseJobFinishedConn);
                m_deferredCloseJobFinishedConn = {};
            }
            if (m_deferredCloseJobFailedConn) {
                QObject::disconnect(m_deferredCloseJobFailedConn);
                m_deferredCloseJobFailedConn = {};
            }
            const auto retryDeferredClose = [this]() {
                if (m_deferredCloseJobFinishedConn) {
                    QObject::disconnect(m_deferredCloseJobFinishedConn);
                    m_deferredCloseJobFinishedConn = {};
                }
                if (m_deferredCloseJobFailedConn) {
                    QObject::disconnect(m_deferredCloseJobFailedConn);
                    m_deferredCloseJobFailedConn = {};
                }
                if (!m_closeAwaitingServiceJob)
                    return;
                m_closeAwaitingServiceJob = false;
                m_closeWhenRunFinishes = false;
                close();
            };
            m_deferredCloseJobFinishedConn =
                connect(&service, &FlowExecutionService::jobFinished, this,
                        [retryDeferredClose](FlowExecutionService::JobType, bool) { retryDeferredClose(); });
            m_deferredCloseJobFailedConn =
                connect(&service, &FlowExecutionService::jobFailed, this,
                        [retryDeferredClose](FlowExecutionService::JobType, const QString&) { retryDeferredClose(); });
            service.stop();
        } else {
            // 无 Service job 的同步引擎运行（CLI/测试兼容路径）：沿用取消请求。
            RunEngine::instance().requestCancellation();
        }
        event->ignore();
        return;
    }
    // 阶段1 §3：退出也是"关闭"路径——未保存修改须经用户三态决策；
    // 保存失败、取消或另存为被取消都不退出（默认保留当前工程）
    if (ProjectManager::instance().hasUnsavedChanges() && !m_closeUnsavedChangesResolved) {
        ProjectManager::UnsavedPolicy policy;
        if (!prepareUnsavedSwitch(this, tr("退出"), &policy)) {
            event->ignore();
            return;
        }
        // 模态确认框返回后复检运行态，防止对话框期间启动了后台运行而绕过延迟关闭保护。
        if (service.isActive() || RunEngine::instance().isBusy()) {
            event->ignore();
            return;
        }
        QString errorCode, errorMessage;
        if (!ProjectManager::instance().resolveUnsavedForSwitch(policy, &errorCode, &errorMessage)) {
            if (errorCode == QLatin1String("SAVE_FAILED"))
                QMessageBox::critical(this, tr("退出"), errorMessage);
            event->ignore(); // PROJECT_UNSAVED(取消)与保存失败都不退出
            return;
        }
        // 丢弃不会清除工程的 modified 标记；相机异步关闭后 close() 重试时不能重复询问。
        m_closeUnsavedChangesResolved = true;
    }
    CameraManager& cameraManager = CameraManager::instance();
    if (!m_cameraShutdownReady && cameraManager.isShutdownComplete())
        m_cameraShutdownReady = true;
    if (!m_cameraShutdownReady) {
        if (!m_cameraShutdownStarted) {
            m_cameraShutdownStarted = true;
            if (m_cameraShutdownConnection)
                disconnect(m_cameraShutdownConnection);
            if (m_cameraShutdownFailureConnection)
                disconnect(m_cameraShutdownFailureConnection);
            m_cameraShutdownConnection =
                connect(&CameraManager::instance(), &CameraManager::shutdownCompleted, this, [this]() {
                    m_cameraShutdownStarted = false;
                    m_cameraShutdownReady = true;
                    QTimer::singleShot(0, this, &QWidget::close);
                });
            m_cameraShutdownFailureConnection =
                connect(&CameraManager::instance(), &CameraManager::cameraOperationSettled, this,
                        [this](const QString& deviceId, quint64, const QString&, const QString& status,
                               const QString& errorCode) {
                            const bool cleanupFailed =
                                status == QLatin1String("error") ||
                                (status == QLatin1String("cancelled") &&
                                 CameraManager::instance().cameraState(deviceId) == CameraState::Error);
                            if (m_cameraShutdownStarted && cleanupFailed) {
                                m_cameraShutdownStarted = false;
                                m_closeUnsavedChangesResolved = false;
                                Logger::instance().error(QString("Camera shutdown is still pending: %1").arg(errorCode),
                                                         "Camera");
                            }
                        });
            cameraManager.shutdownAsync();
        }
        // shutdownAsync() may finish synchronously when there are no active
        // cameras. Keep the first close request deferred in either case; the
        // completion callback schedules a second close with readiness latched.
        event->ignore();
        return;
    }
    m_cameraShutdownReady = true;
    // 会话持久化：退出前归档当前 Agent 会话（仅作用于已保存工程，不回退工作区，
    // 避免无工程或工程未保存时产生意外的工作区文件）。
    if (ConfigManager::instance().groupBool("agent", "sessionPersistence", true) &&
        AgentController::instance().hasConversationHistory()) {
        AgentController::instance().saveSessionForCurrentProject(false);
    }
    saveSettings();
    QMainWindow::closeEvent(event);
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    // 设计 §7.5：窗口由不可见变为可见时恢复帧捕获并强制 flush 最新帧。
    updateDisplayCaptureForVisibility();
    if (m_imageCoalescer && FlowExecutionService::instance().isActive()) {
        m_imageCoalescer->forceFlush();
    }
    updateTopArcGeometry();
}

void MainWindow::hideEvent(QHideEvent* event) {
    // 设计 §7.5：无显示消费者（不可见/最小化）时关闭帧捕获。
    RunEngine::instance().setDisplayCaptureEnabled(false);
    QMainWindow::hideEvent(event);
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::WindowStateChange) {
        updateDisplayCaptureForVisibility();
        if (isVisible() && !isMinimized() && m_imageCoalescer && FlowExecutionService::instance().isActive()) {
            m_imageCoalescer->forceFlush();
        }
    }
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    const bool wasNarrow = event->oldSize().width() < kToolPanelResponsiveMinWidth;
    const bool isNarrow = width() < kToolPanelResponsiveMinWidth;
    if (wasNarrow != isNarrow) {
        updateToolPanelResponsiveVisibility();
    }
    if (QToolBar* toolbar = findChild<QToolBar*>(QStringLiteral("MainToolBar"))) {
        toolbar->setToolButtonStyle(width() < 1180 ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
    }
    if (QWidget* processControls = findChild<QWidget*>(QStringLiteral("ProcessControlBar"))) {
        const Qt::ToolButtonStyle style = width() < 1200 ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon;
        for (QToolButton* button : processControls->findChildren<QToolButton*>()) {
            button->setToolButtonStyle(style);
        }
    }
    // 窗口宽度变化时判断是否需要切换检查器模式
    adaptInspectorLayout();
    updateTopArcGeometry();
}

void MainWindow::onUserLogin() {
    // 使用已实现的 LoginDialog
    LoginDialog dialog(this);
    dialog.setWindowTitle(tr("用户登录"));
    if (dialog.exec() == QDialog::Accepted) {
        statusBar()->showMessage(tr("登录成功：%1").arg(UserManager::instance().currentUser().userName), 4000);
    }
    Logger::instance().info(tr("用户登录"), "System");
}

void MainWindow::applyAgentSettings(const AgentSettingsDialog& dialog) {
    AgentController& ctrl = AgentController::instance();
    ctrl.setPermissionLevel(dialog.permissionLevel());
    OpenAILLMClient* client = qobject_cast<OpenAILLMClient*>(ctrl.llmClient());
    if (!client) {
        client = new OpenAILLMClient(&ctrl);
        ctrl.setLLMClient(client);
    }
    client->setEndpoint(dialog.endpoint());
    client->setApiKey(dialog.apiKey());
    client->setModel(dialog.model());
    client->setTemperature(dialog.temperature());
    client->setMaxTokens(dialog.maxTokens());
    client->setToolsEnabled(dialog.toolsEnabled());
    client->setVisionEnabled(dialog.visionEnabled());
    client->setThinkingEnabled(dialog.thinkingEnabled());
    client->setStreamEnabled(dialog.streamEnabled());
    client->setReasoningEffort(dialog.reasoningEffort());
    client->setImageDetail(dialog.imageDetail());
    ctrl.setSystemPrompt(dialog.systemPrompt());
}

void MainWindow::onGlobalVar() {
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("GlobalVar"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("您没有权限查看或管理全局变量。"));
        return;
    }
    // 使用已实现的 GlobalVarView
    GlobalVarView dialog(this);
    dialog.setWindowTitle(tr("全局变量"));
    dialog.exec();
    Logger::instance().info(tr("全局变量"), "System");
}

void MainWindow::onCameraSettings() {
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("Camera")) || !users.hasPermission(QStringLiteral("CameraSet"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("您没有权限管理相机设置。"));
        return;
    }
    // 使用已实现的 CameraSetView
    CameraSetView dialog(this);
    dialog.setWindowTitle(tr("相机设置"));
    dialog.exec();
    Logger::instance().info(tr("相机设置"), "System");
}

void MainWindow::onCommSettings() {
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("CommunicationSet"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("当前用户没有通信设置权限。"));
        Logger::instance().warning(QStringLiteral("Communication settings denied: CommunicationSet required"),
                                   QStringLiteral("Auth"));
        return;
    }

    // 使用已实现的 CommunicationSetView
    CommunicationSetView dialog(this);
    dialog.setWindowTitle(tr("通信设置"));
    dialog.exec();
    Logger::instance().info(tr("通信设置"), "System");
}

void MainWindow::onHardwareConfig() {
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("SystemParam"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("当前用户没有系统参数权限。"));
        Logger::instance().warning(QStringLiteral("System settings denied: SystemParam required"),
                                   QStringLiteral("Auth"));
        return;
    }

    SystemParamView dialog(this, QStringLiteral("SystemParam"));
    dialog.setWindowTitle(tr("硬件配置"));
    const bool wasDark = m_isDarkTheme;
    dialog.exec();
    // 问题 1: 保存后立即读取并刷新主题
    ConfigManager& cfg = ConfigManager::instance();
    if (cfg.isInitialized()) {
        m_isDarkTheme = cfg.groupBool("appearance", "darkTheme", false);
        if (m_isDarkTheme != wasDark) {
            applyTheme();
        }
    }
    Logger::instance().info(tr("硬件配置"), "System");
}

void MainWindow::onHome() {
    clearCentralDisplay();
    if (m_processTabWidget && m_flowCanvas) {
        m_processTabWidget->setCurrentWidget(m_flowCanvas);
    }
    if (m_processTree) {
        m_processTree->clearSelection();
    }
    if (m_processTimeLabel) {
        m_processTimeLabel->setText(tr("总耗时：0 ms"));
    }
    Logger::instance().info(tr("主页"), "System");
}

void MainWindow::onToggleTheme() {
    m_isDarkTheme = !m_isDarkTheme;
    applyTheme();
    // P1-3: 持久化主题选择
    ConfigManager& cfg = ConfigManager::instance();
    if (cfg.isInitialized()) {
        cfg.setGroupValue("appearance", "darkTheme", m_isDarkTheme);
        cfg.save();
    }
    Logger::instance().info(m_isDarkTheme ? tr("切换到深色主题") : tr("切换到浅色主题"), "System");
}

void MainWindow::onDeviceSettings() {
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("SystemParam"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("当前用户没有系统参数权限。"));
        Logger::instance().warning(QStringLiteral("System settings denied: SystemParam required"),
                                   QStringLiteral("Auth"));
        return;
    }

    // 使用已实现的 SystemParamView
    SystemParamView dialog(this, QStringLiteral("SystemParam"));
    dialog.setWindowTitle(tr("设备设置"));
    dialog.exec();
    Logger::instance().info(tr("设备设置"), "System");
}

void MainWindow::onSystemSettings() {
    // 使用已实现的 SystemParamView
    const UserManager& users = UserManager::instance();
    if (!users.isLoggedIn() || users.currentUser().type == UserType::Guest ||
        !users.hasPermission(QStringLiteral("SystemParam"))) {
        QMessageBox::warning(this, tr("权限不足"), tr("当前用户没有系统参数权限。"));
        Logger::instance().warning(QStringLiteral("System settings denied: SystemParam required"),
                                   QStringLiteral("Auth"));
        return;
    }

    SystemParamView dialog(this, QStringLiteral("SystemParam"));
    dialog.setWindowTitle(tr("系统设置"));
    dialog.exec();
    Logger::instance().info(tr("系统设置"), "System");
}

void MainWindow::onScreenshot() {
    QScreen* screen = QGuiApplication::primaryScreen();
    if (screen) {
        QPixmap screenshot = screen->grabWindow(winId());
        QString fileName = QFileDialog::getSaveFileName(
            this, tr("保存截图"), QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss") + ".png",
            tr("PNG 文件 (*.png)"));
        if (!fileName.isEmpty()) {
            screenshot.save(fileName);
            Logger::instance().info(tr("已保存截图：%1").arg(fileName), "System");
        }
    }
}

void MainWindow::onTest3DRender() {
    // Create a synthetic point cloud (sphere + cube)
    PointCloudData pc;
    const int N = 50;
    for (int i = 0; i < N; ++i) {
        for (int j = 0; j < N; ++j) {
            double theta = i * 2.0 * M_PI / N;
            double phi = j * M_PI / N;
            double r = 2.0;
            pc.points.push_back(Eigen::Vector3d(r * sin(phi) * cos(theta), r * sin(phi) * sin(theta), r * cos(phi)));
            pc.colors.push_back(Eigen::Vector3d(sin(theta), cos(phi), 0.5));
            pc.normals.push_back(Eigen::Vector3d(sin(phi) * cos(theta), sin(phi) * sin(theta), cos(phi)));
        }
    }

    Logger::instance().info(tr("Test 3D: %1 points").arg(pc.size()), "Debug");
    qDebug() << "[Test3D] Creating DisplayData with" << pc.size() << "points";

    DisplayData data;
    data.variant() = std::move(pc);
    data.setTimestamp(QDateTime::currentMSecsSinceEpoch());

    qDebug() << "[Test3D] pointCloudData ptr:" << data.pointCloudData() << "isValid:" << data.isValid();

    if (m_displayManager) {
        qDebug() << "[Test3D] Calling displayManager->displayData, viewports=" << m_displayManager->viewportCount();
        m_displayManager->displayData(data);
        qDebug() << "[Test3D] displayData returned";
    } else {
        qDebug() << "[Test3D] m_displayManager is NULL!";
    }
}

void MainWindow::onAbout() {
    QMessageBox::about(this, tr("关于 DeepLux"),
                       tr("<h2>DeepLux Vision 1.0.0</h2>"
                          "<p>工业视觉检测软件</p>"
                          "<p>&copy; 2024 DeepLux. All rights reserved.</p>"));
}

void MainWindow::onLogAdded(const LogEntry& entry) {
    if (!m_logTable)
        return;

    // 根据过滤器检查是否应该显示
    int filterLevel = m_logFilterLevel;
    if (filterLevel > 0) {
        // filterLevel: 1=Debug, 2=Info, 3=Warning, 4=Error
        // 只显示 >= filterLevel 的日志
        int entryLevel = 0;
        switch (entry.level) {
        case LogLevel::Debug:
            entryLevel = 1;
            break;
        case LogLevel::Info:
            entryLevel = 2;
            break;
        case LogLevel::Warning:
            entryLevel = 3;
            break;
        case LogLevel::Error:
            entryLevel = 4;
            break;
        case LogLevel::Success:
            entryLevel = 2;
            break; // Success 按 Info 处理
        }
        if (entryLevel < filterLevel) {
            return; // 不显示
        }
    }

    // 限制日志表最大行数，防止长周期运行导致 UI 表格与内存无限增长。
    constexpr int kMaxLogTableRows = 5000;
    if (m_logTable->rowCount() >= kMaxLogTableRows) {
        m_logTable->removeRow(0);
    }

    struct CachedLogStyle {
        bool valid = false;
        bool isDark = false;
        int baseFontSize = -1;
        QString monoFamily;
        QColor timeColor;
        QColor red;
        QColor warn;
        QColor green;
        QColor accent;
        QFont timeFont;
        QFont levelFont;
    };
    static CachedLogStyle s_logStyle;
    const LayoutMetrics logMetrics = ThemeManager::layoutMetrics();
    const QString monoFamily = ThemeManager::monoFamily();
    if (!s_logStyle.valid || s_logStyle.isDark != m_isDarkTheme || s_logStyle.baseFontSize != logMetrics.baseFontSize ||
        s_logStyle.monoFamily != monoFamily) {
        const ThemeTokens logTokens = ThemeManager::tokens(m_isDarkTheme);
        s_logStyle.valid = true;
        s_logStyle.isDark = m_isDarkTheme;
        s_logStyle.baseFontSize = logMetrics.baseFontSize;
        s_logStyle.monoFamily = monoFamily;
        s_logStyle.timeColor = QColor(logTokens.text3);
        s_logStyle.red = QColor(logTokens.red);
        s_logStyle.warn = QColor(logTokens.warn);
        s_logStyle.green = QColor(logTokens.green);
        s_logStyle.accent = QColor(logTokens.accent);
        s_logStyle.timeFont = QFont(monoFamily, logMetrics.baseFontSize - 2);
        s_logStyle.levelFont = QFont(monoFamily, logMetrics.baseFontSize - 3);
    }

    int row = m_logTable->rowCount();
    m_logTable->insertRow(row);

    // 时间
    QTableWidgetItem* timeItem = new QTableWidgetItem(entry.timestamp.toString("hh:mm:ss.zzz"));
    timeItem->setForeground(s_logStyle.timeColor);
    timeItem->setFont(s_logStyle.timeFont);
    m_logTable->setItem(row, 0, timeItem);

    // 级别：彩色徽标 + 文字级别名，不只依赖颜色。
    QString levelStr = Logger::levelToString(entry.level);
    QTableWidgetItem* levelItem = new QTableWidgetItem(levelStr);
    const QColor& levelFg = entry.level == LogLevel::Error     ? s_logStyle.red
                            : entry.level == LogLevel::Warning ? s_logStyle.warn
                            : entry.level == LogLevel::Success ? s_logStyle.green
                                                               : s_logStyle.accent;
    levelItem->setForeground(levelFg);
    // 底色由 LogLevelBadgeDelegate 画成圆角徽标；整格 setBackground 会铺成方块，破坏行观感。
    levelItem->setFont(s_logStyle.levelFont);
    levelItem->setTextAlignment(Qt::AlignCenter);
    m_logTable->setItem(row, 1, levelItem);

    // 消息
    QString fullMessage =
        entry.category.isEmpty() ? entry.message : QString("[%1] %2").arg(entry.category, entry.message);
    QTableWidgetItem* msgItem = new QTableWidgetItem(fullMessage);
    m_logTable->setItem(row, 2, msgItem);

    // 合并同一事件循环内的滚动请求，避免密集日志逐行触发全表布局
    if (!m_logScrollPending) {
        m_logScrollPending = true;
        QPointer<QTableWidget> tablePtr = m_logTable;
        QTimer::singleShot(0, this, [this, tablePtr]() {
            m_logScrollPending = false;
            if (tablePtr)
                tablePtr->scrollToBottom();
        });
    }
    // 设计稿 .tab .cnt：徽标显示当前列表里的日志条数（过滤掉的不计入）。
    if (m_logCountBadge)
        m_logCountBadge->setText(QString::number(m_logTable->rowCount()));
}

void MainWindow::onLogFilterChanged(int index) {
    if (!m_logTable)
        return;

    m_logFilterLevel = index;

    // 表头文字保持不变（避免固定宽度下文字被遮挡）
    Q_UNUSED(index)

    // 遍历所有行，根据过滤器显示/隐藏
    for (int row = 0; row < m_logTable->rowCount(); ++row) {
        QTableWidgetItem* levelItem = m_logTable->item(row, 1);
        if (!levelItem)
            continue;

        QString levelStr = levelItem->text();
        int entryLevel = 0;
        if (levelStr == "DEBUG")
            entryLevel = 1;
        else if (levelStr == "INFO")
            entryLevel = 2;
        else if (levelStr == "WARN")
            entryLevel = 3;
        else if (levelStr == "ERROR")
            entryLevel = 4;
        else if (levelStr == "SUCCESS")
            entryLevel = 2;

        // filterLevel: 0=全部, 1=Debug, 2=Info, 3=Warning, 4=Error
        if (index == 0 || entryLevel >= index) {
            m_logTable->showRow(row);
        } else {
            m_logTable->hideRow(row);
        }
    }
}

void MainWindow::showLogLevelMenu() {
    QMenu menu(this);
    QStringList items = QStringList() << tr("全部") << tr("Debug") << tr("Info") << tr("Warning") << tr("Error");
    for (int i = 0; i < items.size(); ++i) {
        QAction* action = menu.addAction(items[i]);
        action->setCheckable(true);
        action->setChecked(m_logFilterLevel == i);
        connect(action, &QAction::triggered, this, [this, i]() { onLogFilterChanged(i); });
    }

    // 在表头"级别"列下方弹出
    QHeaderView* header = m_logTable->horizontalHeader();
    QRect sectionRect = header->sectionViewportPosition(1) >= 0
                            ? QRect(header->sectionViewportPosition(1), header->height(), header->sectionSize(1), 0)
                            : QRect();
    QPoint pos = m_logTable->mapToGlobal(QPoint(sectionRect.x(), sectionRect.y()));
    menu.exec(pos);
}

void MainWindow::onImportImage() {
    QString filePath = QFileDialog::getOpenFileName(this, tr("导入图像"), QString(),
                                                    tr("图像文件 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff)"));
    if (!filePath.isEmpty()) {
        if (importFile(filePath)) {
            Logger::instance().info(tr("导入文件：%1").arg(QFileInfo(filePath).fileName()), "System");
        }
    }
}

// ========== 图标创建辅助方法 ==========

QIcon MainWindow::createIcon(const QString& name) {
    if (name == QStringLiteral("delete")) {
        return AppIconProvider::icon(AppIconProvider::Icon::Delete, 24, QColor("#DC2626"));
    }
    return AppIconProvider::icon(AppIconProvider::Icon::Settings, 24, QColor("#374151"));
}

void MainWindow::loadAgentSettings() {
    ConfigManager& cfg = ConfigManager::instance();
    // 视口图像提供者（设计 §4.5）：优先主数据源视口当前图，回退上次流程输出。
    // 回调在 capture_viewport_image 调用时才求值；即使配置未初始化也必须注入。
    if (AgentActor* actor = AgentController::instance().actor()) {
        // QPointer 守卫：AgentController 是进程级单例，MainWindow 可能先于它析构
        QPointer<MainWindow> guard(this);
        actor->setViewportImageProvider([guard](const QString& viewportId, QString* error) -> QImage {
            if (guard) {
                // 指定视口：截合成画面（含叠加/3D 渲染）；空 id：遗留主数据源视口语义。
                ViewportWidget* viewport = nullptr;
                if (viewportId.isEmpty()) {
                    viewport = guard->primaryDataSourceViewport();
                } else if (guard->m_displayManager) {
                    viewport = guard->m_displayManager->viewport(viewportId);
                }
                if (viewport) {
                    if (!viewportId.isEmpty()) {
                        const QImage composited = viewport->captureRenderSnapshot();
                        if (!composited.isNull())
                            return composited;
                    }
                    const QImage image = viewport->currentImage();
                    if (!image.isNull())
                        return image;
                    if (!viewportId.isEmpty()) {
                        if (error)
                            *error = QString("Viewport '%1' has no displayable content").arg(viewportId);
                        return {}; // 指定视口不回退 lastOutput（避免「要 B 给 A」）
                    }
                } else if (!viewportId.isEmpty()) {
                    if (error)
                        *error = QString("Unknown viewport: %1").arg(viewportId);
                    return {};
                }
            }
            const ImageData lastOutput = RunEngine::instance().lastOutput();
            if (lastOutput.isValid())
                return lastOutput.toQImage();
            if (error)
                *error = QStringLiteral("No image available in the viewport");
            return {};
        });
    }
    if (!cfg.isInitialized())
        return;

    AgentController& ctrl = AgentController::instance();

    // Load permission level
    int permLevel = cfg.groupInt("agent", "permissionLevel", 1);
    ctrl.setPermissionLevel(static_cast<AgentController::PermissionLevel>(permLevel));
    ctrl.setSystemPrompt(cfg.groupString("agent", "systemPrompt", ctrl.systemPrompt()));

    // Load and configure LLM client if API key is present
    QString apiKey = cfg.groupString("agent", "apiKey", "");
    if (!apiKey.isEmpty()) {
        OpenAILLMClient* client = new OpenAILLMClient(&ctrl);
        client->setEndpoint(cfg.groupString("agent", "endpoint", "https://api.openai.com/v1/chat/completions"));
        client->setApiKey(apiKey);
        const QString configuredModel = cfg.groupString("agent", "model", "gpt-4o");
        client->setModel(configuredModel);
        client->setTemperature(cfg.groupDouble("agent", "temperature", 0.3));
        client->setMaxTokens(cfg.groupInt("agent", "maxTokens", 4096));
        client->setToolsEnabled(cfg.groupBool("agent", "toolsEnabled", true));
        // Tool Calling 约束（P0-1）：parallel_tool_calls 与 strict Structured Outputs（默认关）。
        client->setParallelToolCalls(cfg.groupBool("agent", "parallelToolCalls", false));
        client->setStrictToolSchema(cfg.groupBool("agent", "strictToolSchema", false));
        // L3：visionEnabled 缺省时用模型名启发式（不写回配置，避免把猜测变成用户设置）
        if (cfg.containsGroupKey("agent", "visionEnabled"))
            client->setVisionEnabled(cfg.groupBool("agent", "visionEnabled", true));
        else
            client->setVisionEnabled(OpenAILLMClient::heuristicSupportsVision(configuredModel));
        const bool deepSeekFlash = OpenAILLMClient::isDeepSeekFlashModel(configuredModel);
        client->setReasoningEffort(
            cfg.groupString("agent", "reasoningEffort", deepSeekFlash ? QStringLiteral("high") : QString()));
        client->setThinkingEnabled(cfg.groupBool("agent", "thinkingEnabled", deepSeekFlash));
        client->setImageDetail(cfg.groupString("agent", "imageDetail", QStringLiteral("original")));
        // 第二迭代：流式开关与 reasoning 回传策略（设计 §4.1/§3.7）
        client->setStreamEnabled(cfg.groupBool("agent", "streamEnabled", true));
        // R3：三个流式配置键注入（client setter 内部按 §3.6 clamp）
        client->setStreamIncludeUsage(cfg.groupBool("agent", "streamIncludeUsage", false));
        client->setStreamIdleTimeoutMs(cfg.groupInt("agent", "streamIdleTimeoutMs", 60000));
        client->setStreamMaxDurationMs(cfg.groupInt("agent", "streamMaxDurationMs", 600000));
        const QString reasoningEcho = cfg.groupString("agent", "reasoningEcho", "none").trimmed().toLower();
        if (reasoningEcho == QStringLiteral("full"))
            client->setReasoningEcho(ReasoningEcho::Full);
        else if (reasoningEcho == QStringLiteral("current-turn"))
            client->setReasoningEcho(ReasoningEcho::CurrentTurn);
        else
            client->setReasoningEcho(ReasoningEcho::None);
        ctrl.setLLMClient(client);
    }

    updateAgentPermissionDisplay();

    // Connect permission change to update display
    connect(&ctrl, &AgentController::permissionLevelChanged, this, &MainWindow::updateAgentPermissionDisplay);
}

void MainWindow::updateAgentPermissionDisplay() {
    AgentController::PermissionLevel level = AgentController::instance().permissionLevel();
    QString text;
    QString color;
    switch (level) {
    case AgentController::PermissionLevel::Observer:
        text = "Agent: Observer";
        color = "#3498db";
        break;
    case AgentController::PermissionLevel::Advisor:
        text = "Agent: Advisor";
        color = "#f39c12";
        break;
    case AgentController::PermissionLevel::Autopilot:
        text = "Agent: Autopilot";
        color = "#e74c3c";
        break;
    }

    qDebug() << "Agent permission display:" << text;
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    // Esc：优先退出临时单格放大（Phase 3 solo 态）；其余情况透传基类。
    if (event->key() == Qt::Key_Escape && m_displayManager && !m_displayManager->soloViewportId().isEmpty()) {
        m_displayManager->toggleSoloViewport(m_displayManager->soloViewportId());
        event->accept();
        return;
    }
    QMainWindow::keyPressEvent(event);
}

} // namespace DeepLux
