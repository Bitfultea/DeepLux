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
#include "../widgets/AgentMemoryDialog.h"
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
#include "MainWindow.h"
#include "SplashScreen.h"
#include "SystemParamView.h"
#include "core/agent/AgentActor.h"
#include "core/agent/AgentAuditLog.h"
#include "core/agent/AgentController.h"
#include "core/agent/AgentMemoryStore.h"
#include "core/agent/AgentSessionStore.h"
#include "core/agent/AnnotationSessionExport.h"
#include "core/agent/AnnotationSessionOpen.h"
#include "core/agent/OpenAILLMClient.h"
#include "core/agent/ToolSchema.h"
#include "core/base/ModuleBase.h"
#include "core/common/ConfigWidgetHelper.h"
#include "core/common/Logger.h"
#include "core/common/ModuleIconProvider.h"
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
#include "core/manager/GlobalVarManager.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Annotation.h"
#include "core/model/DataSource.h"
#include "core/model/ImageData.h"
#include "core/model/Project.h"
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
#include <QDrag>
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
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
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
#include <QTreeWidgetItemIterator>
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
namespace {

QIcon logTabIcon(AppIconProvider::Icon kind, const ThemeTokens& tokens) {
    QIcon icon;
    icon.addPixmap(AppIconProvider::icon(kind, 14, QColor(tokens.text2)).pixmap(QSize(14, 14)), QIcon::Normal);
    icon.addPixmap(AppIconProvider::icon(kind, 14, QColor(tokens.accent)).pixmap(QSize(14, 14)), QIcon::Selected);
    return icon;
}

} // namespace

void MainWindow::setupMainLayout() {
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    // 创建主 Splitter - 水平分割左右
    m_mainSplitter = new QSplitter(Qt::Horizontal);
    m_mainSplitter->setObjectName("MainSplitter");
    m_mainSplitter->setHandleWidth(metrics.splitterHandleWidth);
    m_mainSplitter->setChildrenCollapsible(false);
    m_mainSplitter->setOpaqueResize(true);

    QWidget* mainContentWidget = new QWidget();
    mainContentWidget->setObjectName("MainContentWidget");
    QVBoxLayout* mainContentLayout = new QVBoxLayout(mainContentWidget);
    const int outerGutter = metrics.baseSpacing;
    mainContentLayout->setContentsMargins(outerGutter, outerGutter, outerGutter, outerGutter);
    mainContentLayout->setSpacing(0);

    // ========== 左侧：工具面板（贯穿整个高度）==========
    QWidget* toolPanelWidget = new QWidget();
    toolPanelWidget->setObjectName("ToolPanelWidget");
    QVBoxLayout* toolPanelLayout = new QVBoxLayout(toolPanelWidget);
    toolPanelLayout->setContentsMargins(0, 0, 0, 0);
    toolPanelLayout->setSpacing(0);

    // 工具目录由 ToolBox 组件统一维护，MainWindow 只负责放入停靠面板。
    QScrollArea* toolCategoryScroll = new QScrollArea();
    toolCategoryScroll->setWidgetResizable(true);
    toolCategoryScroll->setObjectName("ToolCategoryScroll");
    QWidget* toolCategoryWidget = new QWidget();
    toolCategoryWidget->setObjectName("ToolCategoryWidget");
    QVBoxLayout* toolCategoryLayout = new QVBoxLayout(toolCategoryWidget);
    toolCategoryLayout->setContentsMargins(6, 6, 6, 6);
    toolCategoryLayout->setSpacing(0);
    m_toolBox = new ToolBox();
    toolCategoryLayout->addWidget(m_toolBox);
    toolCategoryScroll->setWidget(toolCategoryWidget);
    toolPanelLayout->addWidget(toolCategoryScroll);
    toolPanelLayout->setStretchFactor(toolCategoryScroll, 10);

    // 创建工具 DockWidget
    m_toolBoxDock = new QDockWidget(this);
    m_toolBoxDock->setObjectName("ToolPanelDock");
    m_toolBoxDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
    m_toolBoxDock->setWidget(toolPanelWidget);
    m_toolBoxDock->setMinimumWidth(metrics.toolPanelWidth);
    m_toolBoxDock->setMaximumWidth(metrics.toolPanelWidth + 90);
    // 自定义标题栏
    QWidget* toolTitleWidget = new QWidget();
    QHBoxLayout* toolTitleLayout = new QHBoxLayout(toolTitleWidget);
    toolTitleLayout->setContentsMargins(10, 2, 4, 2);
    toolTitleLayout->setSpacing(5);
    QLabel* toolTitleLabel = new QLabel(tr("工具"));
    toolTitleLabel->setObjectName("ToolTitleLabel");
    toolTitleLayout->addWidget(toolTitleLabel);
    toolTitleLayout->addStretch();
    QToolButton* toolCloseBtn = new QToolButton();
    toolCloseBtn->setText("×");
    toolCloseBtn->setToolTip(tr("关闭"));
    toolCloseBtn->setFixedSize(metrics.compactIconButtonSize, metrics.compactIconButtonSize);
    toolCloseBtn->setObjectName("ToolCloseBtn");
    toolTitleLayout->addWidget(toolCloseBtn);
    toolTitleWidget->setFixedHeight(metrics.collapsedHeaderHeight);
    toolTitleWidget->setObjectName("ToolTitleWidget");
    m_toolBoxDock->setTitleBarWidget(toolTitleWidget);
    connect(toolCloseBtn, &QToolButton::clicked, this, [this]() {
        m_toolPanelUserClosed = true;
        m_toolBoxDock->setVisible(false);
        if (m_viewToolPanelAction)
            m_viewToolPanelAction->setChecked(false);
    });

    // 将工具面板添加到主 Splitter 左侧
    m_mainSplitter->addWidget(m_toolBoxDock);

    // ========== 右侧：垂直 Splitter（上方：流程 + 显示区域，下方：日志栏）==========
    m_rightSplitter = new QSplitter(Qt::Vertical);
    m_rightSplitter->setObjectName("RightSplitter");
    m_rightSplitter->setHandleWidth(metrics.splitterHandleWidth);
    m_rightSplitter->setChildrenCollapsible(false);
    m_rightSplitter->setOpaqueResize(true);

    // 右上方区域：水平 Splitter（流程面板 + 显示区域 + 检查器）
    m_rightTopSplitter = new QSplitter(Qt::Horizontal);
    m_rightTopSplitter->setObjectName("RightTopSplitter");
    m_rightTopSplitter->setHandleWidth(metrics.splitterHandleWidth);
    m_rightTopSplitter->setChildrenCollapsible(false);
    m_rightTopSplitter->setOpaqueResize(true);

    // ========== 流程面板（QTabWidget：流程 + 画布）==========
    QWidget* processPanelWidget = new QWidget();
    processPanelWidget->setObjectName("ProcessPanelWidget");
    QVBoxLayout* processPanelLayout = new QVBoxLayout(processPanelWidget);
    processPanelLayout->setContentsMargins(0, 0, 0, 0);
    processPanelLayout->setSpacing(0);

    m_processTabWidget = new QTabWidget(this);
    m_processTabWidget->setObjectName("ProcessTabWidget");
    m_processTabWidget->setDocumentMode(true);
    m_processTabWidget->tabBar()->setUsesScrollButtons(false);
    m_processTabWidget->tabBar()->setExpanding(false);
    m_processTabWidget->tabBar()->setElideMode(Qt::ElideNone);
    // 页签条底座的 1px 线（PE_FrameTabBarBase）由原生样式按调色板绘制。本应用只走 QSS、
    // 没有设置应用调色板，取到的是平台默认的亮色 —— 深色主题下每个页签条顶部就会多出
    // 一条纯白细线：实测 y=105、x=415..691（选中页签右侧、未选中页签与空白区全中）。
    // documentMode 并不会关掉它，必须显式 setDrawBase(false)。
    m_processTabWidget->tabBar()->setDrawBase(false);
    m_processTabWidget->tabBar()->setMinimumHeight(qMax(34, m_processTabWidget->tabBar()->fontMetrics().height() + 14));

    // ---- Tab 1: 流程 ----
    m_processTabContent = new QWidget();
    m_processTabContent->setObjectName("ProcessTabContent");
    QVBoxLayout* flowLayout = new QVBoxLayout(m_processTabContent);
    flowLayout->setContentsMargins(10, 8, 10, 8);
    flowLayout->setSpacing(6);

    auto* processControlBar = new QWidget(m_processTabContent);
    processControlBar->setObjectName("ProcessControlBar");
    auto* processControlLayout = new QHBoxLayout(processControlBar);
    processControlLayout->setContentsMargins(0, 0, 0, 0);
    processControlLayout->setSpacing(0);
    auto addProcessControl = [this, processControlBar, processControlLayout](
                                 const QString& objectName, AppIconProvider::Icon icon, const QColor& color,
                                 const QString& text, const QString& toolTip, auto slot) {
        auto* button = new QToolButton(processControlBar);
        button->setObjectName(objectName);
        button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        button->setIcon(AppIconProvider::icon(icon, 18, color));
        button->setIconSize(QSize(16, 16));
        button->setText(text);
        button->setToolTip(toolTip);
        // 固定水平尺寸，避免紧凑布局按像素压缩按钮导致文字被裁切
        // （不同平台/字体下 sizeHint 与布局取整差异会放大该问题）。
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        connect(button, &QToolButton::clicked, this, slot);
        processControlLayout->addWidget(button);
    };
    addProcessControl("FlowRunButton", AppIconProvider::Icon::Play, QColor("#16A34A"), tr("运行"), tr("运行流程"),
                      &MainWindow::onRunOnce);
    addProcessControl("FlowStepButton", AppIconProvider::Icon::Step, QColor("#0F766E"), tr("单步"), tr("单步执行"),
                      &MainWindow::onStepRun);
    addProcessControl("FlowCycleButton", AppIconProvider::Icon::Cycle, QColor("#2563EB"), tr("循环"), tr("循环运行"),
                      &MainWindow::onRunCycle);
    addProcessControl("FlowStopButton", AppIconProvider::Icon::Stop, QColor("#DC2626"), tr("停止"), tr("停止运行"),
                      &MainWindow::onStop);
    processControlLayout->addStretch();
    flowLayout->addWidget(processControlBar);

    // 多工位流程切换条：单流程工程默认隐藏，超过 1 个工位流程时自动显现
    m_flowSelectorBar = new QWidget();
    m_flowSelectorBar->setObjectName(QStringLiteral("FlowSelectorBar"));
    auto* flowSelectorLayout = new QHBoxLayout(m_flowSelectorBar);
    flowSelectorLayout->setContentsMargins(10, 2, 10, 4);
    flowSelectorLayout->setSpacing(6);
    m_flowSelectorCombo = new QComboBox(m_flowSelectorBar);
    m_flowSelectorCombo->setObjectName(QStringLiteral("FlowSelectorCombo"));
    auto* addFlowBtn = new QToolButton(m_flowSelectorBar);
    addFlowBtn->setObjectName(QStringLiteral("AddFlowButton"));
    addFlowBtn->setText(QStringLiteral("+"));
    addFlowBtn->setToolTip(tr("新建工位流程"));
    addFlowBtn->setAutoRaise(true);
    flowSelectorLayout->addWidget(new QLabel(tr("流程"), m_flowSelectorBar));
    flowSelectorLayout->addWidget(m_flowSelectorCombo, 1);
    flowSelectorLayout->addWidget(addFlowBtn);
    m_flowSelectorBar->setVisible(false);
    flowLayout->addWidget(m_flowSelectorBar);
    connect(m_flowSelectorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index < 0 || !m_flowSelectorCombo) {
            return;
        }
        const QString flowId = m_flowSelectorCombo->itemData(index).toString();
        if (Project* project = ProjectManager::instance().currentProject(); project && !flowId.isEmpty()) {
            project->setActiveFlowId(flowId);
        }
    });
    connect(addFlowBtn, &QToolButton::clicked, this, &MainWindow::onAddProjectFlow);

    // 模块树
    m_processTree = new QTreeWidget();
    m_processTree->setHeaderHidden(true);
    m_processTree->setAcceptDrops(true);
    m_processTree->setDragEnabled(true);
    m_processTree->setDragDropMode(QAbstractItemView::DragDrop);
    m_processTree->setAnimated(true);
    m_processTree->setSelectionMode(QAbstractItemView::SingleSelection);
    m_processTree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_processTree->setDefaultDropAction(Qt::CopyAction);
    m_processTree->setDragDropOverwriteMode(false);
    m_processTree->setDropIndicatorShown(true);
    m_processTree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_processTree->setObjectName("ProcessTree");
    m_processTree->setColumnCount(2);
    m_processTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_processTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_processTree->setColumnHidden(1, false); // 右列显示每个模块的最近执行耗时
    m_processTree->header()->setHidden(true);
    m_processTree->setUniformRowHeights(true);
    m_processTree->setIconSize(QSize(20, 20));
    // 流程是单层线性链路（无子节点），去掉缩进后委托画的竖条才能贴住行左边界。
    m_processTree->setIndentation(0);
    m_processTree->setRootIsDecorated(false);
    // 设计稿 .node：最左状态点与选中竖条必须画在图标外侧，QSS 无法表达，交由自绘委托。
    m_processNodeDelegate = new ProcessNodeDelegate(m_processTree);
    m_processNodeDelegate->setTheme(ThemeManager::tokens(m_isDarkTheme), ThemeManager::layoutMetrics());
    m_processTree->setItemDelegateForColumn(0, m_processNodeDelegate);
    m_processTree->viewport()->installEventFilter(this);
    m_processTree->installEventFilter(this);
    connect(m_processTree, &QTreeWidget::itemClicked, this,
            [this](QTreeWidgetItem* item, int) { showProcessModuleOutput(item, true); });
    connect(m_processTree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* current, QTreeWidgetItem*) {
        if (QApplication::mouseButtons() & Qt::LeftButton)
            return; // itemClicked handles mouse selection; avoid rendering the same output twice.
        showProcessModuleOutput(current);
    });

    // 创建流程树控制器
    m_processTreeController = new ProcessTreeController(m_processTree, this);
    m_processTreeController->setFlowModules(&m_flowModules);
    m_processTreeController->setModulesNeedSyncFlag(&m_modulesNeedSync);
    m_processTreeController->setMeasurementPickMaps(&m_measurementPickCursor, &m_measurementPickCount);
    m_processTreeController->setToolDisplayNameCallback(
        [this](const QString& pluginName, const QString& fallback) { return toolDisplayName(pluginName, fallback); });
    m_processTreeController->setClearMeasurementOverlaysCallback([this]() { clearMeasurementOverlays(); });
    connect(m_processTreeController, &ProcessTreeController::moduleAdded, this, [this](const ModuleInstance& module) {
        if (m_flowCanvas && !m_flowCanvas->nodeItem(module.id)) {
            QPointF pos(module.posX, module.posY);
            if (pos.isNull()) {
                const int nodeCount = m_flowCanvas->nodeIds().size();
                pos = QPointF(-110, -220 + nodeCount * 96);
            }
            const QString displayName =
                module.name.trimmed().isEmpty() ? toolDisplayName(module.moduleId, module.name) : module.name;
            m_flowCanvas->addNode(module.moduleId, displayName, pos, module.id);
        }
    });
    connect(m_processTreeController, &ProcessTreeController::moduleRemoved, this, [this](const QString& instanceId) {
        m_currentExecutingItem = nullptr;
        m_dirtyModuleIds.remove(instanceId);
        if (m_activeMeasurementInputId == instanceId) {
            m_activeMeasurementInputId.clear();
        }
        if (m_pendingMeasurementInputId == instanceId) {
            m_pendingMeasurementInputId.clear();
        }
        if (m_flowCanvas && m_flowCanvas->nodeItem(instanceId)) {
            m_flowCanvas->removeNode(instanceId);
        }
        // Fix: 删除当前选中模块时清空检查器和撤销栈，防止悬空指针
        if (m_selectedModuleId == instanceId) {
            m_selectedModuleId.clear();
            if (m_inspectorPanel) {
                m_inspectorPanel->clear();
            }
            if (m_paramUndoStack) {
                m_paramUndoStack->clear();
            }
        }
        m_flowModules.remove(instanceId);
        if (m_flowModules.isEmpty()) {
            if (m_imageCoalescer) {
                m_imageCoalescer->clearPending();
            }
            RunEngine::instance().clearLatestDisplayFrames();
            m_hasDisplayFrame = false;
            m_latestDisplayFrame = DisplayFrame();
            if (ViewportWidget* viewport = primaryDataSourceViewport()) {
                viewport->clearDisplay();
            }
        }
    });
    // Fix: 在模块删除前清空检查器和撤销栈
    connect(m_processTreeController, &ProcessTreeController::moduleBeingRemoved, this,
            [this](const QString& instanceId) {
                if (m_selectedModuleId == instanceId) {
                    m_selectedModuleId.clear();
                    if (m_inspectorPanel) {
                        m_inspectorPanel->clear();
                    }
                    if (m_paramUndoStack) {
                        m_paramUndoStack->clear();
                    }
                    m_dirtyModuleIds.remove(instanceId);
                }
                if (m_activeMeasurementInputId == instanceId) {
                    m_activeMeasurementInputId.clear();
                }
                if (m_pendingMeasurementInputId == instanceId) {
                    m_pendingMeasurementInputId.clear();
                }
            });

    flowLayout->addWidget(m_processTree);
    flowLayout->setStretchFactor(m_processTree, 1);

    // 提示标签（由控制器管理）
    m_processTreeController->showHintLabel();

    // 流程状态栏：上行运行统计，下行四态图例。
    // 图例不跟「总耗时」挤同一行——面板窄于约 300px 时 QLabel 会被压到单字宽，
    // 现场表现是「总耗时：13 ms 成 运 失 未」，色点也一并被挤掉。
    m_processStatusWidget = new QWidget();
    m_processStatusWidget->setObjectName("ProcessStatusBar");
    auto* processStatusLayout = new QVBoxLayout(m_processStatusWidget);
    processStatusLayout->setContentsMargins(0, 0, 0, 0);
    processStatusLayout->setSpacing(0);

    QWidget* statsRow = new QWidget(m_processStatusWidget);
    auto* statsLayout = new QHBoxLayout(statsRow);
    statsLayout->setContentsMargins(10, 5, 10, 4);
    m_processTimeLabel = new QLabel(tr("总耗时：0 ms"), statsRow);
    statsLayout->addWidget(m_processTimeLabel);
    statsLayout->addStretch();
    processStatusLayout->addWidget(statsRow);

    QWidget* statusLegend = new QWidget(m_processStatusWidget);
    statusLegend->setObjectName(QStringLiteral("ProcessStatusLegend"));
    auto* legendLayout = new QHBoxLayout(statusLegend);
    legendLayout->setContentsMargins(10, 0, 10, 6);
    legendLayout->setSpacing(14); // 设计稿 .legend{gap:14px}
    struct LegendEntry {
        const char* objectName;
        const char* text;
    };
    const LegendEntry entries[] = {{"ProcessLegendDotSuccess", QT_TR_NOOP("成功")},
                                   {"ProcessLegendDotRunning", QT_TR_NOOP("运行中")},
                                   {"ProcessLegendDotFailure", QT_TR_NOOP("失败")},
                                   {"ProcessLegendDotIdle", QT_TR_NOOP("未运行")}};
    for (const LegendEntry& entry : entries) {
        auto* itemWidget = new QWidget(statusLegend);
        // 图例是固定内容，不参与水平压缩：否则窄面板下只剩一个字。
        itemWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        auto* itemLayout = new QHBoxLayout(itemWidget);
        itemLayout->setContentsMargins(0, 0, 0, 0);
        itemLayout->setSpacing(4);
        auto* dot = new QLabel(itemWidget);
        dot->setObjectName(QString::fromUtf8(entry.objectName));
        dot->setFixedSize(8, 8);
        auto* caption = new QLabel(QCoreApplication::translate("MainWindow", entry.text), itemWidget);
        caption->setObjectName(QStringLiteral("ProcessLegendText"));
        caption->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        itemLayout->addWidget(dot);
        itemLayout->addWidget(caption);
        legendLayout->addWidget(itemWidget);
    }
    legendLayout->addStretch();
    processStatusLayout->addWidget(statusLegend);

    flowLayout->addWidget(m_processStatusWidget);
    flowLayout->setStretchFactor(m_processStatusWidget, 0);

    m_processTabWidget->addTab(m_processTabContent, tr("流程"));

    // ---- Tab 2: 画布 ----
    m_flowCanvas = new FlowCanvas(this);
    m_flowCanvas->setObjectName("FlowCanvas");
    m_flowCanvas->setStyleSheet(QString());
    m_processTabWidget->addTab(m_flowCanvas, tr("画布"));
    connect(m_flowCanvas, &FlowCanvas::expandToggled, this, [this](bool expanded) {
        if (m_detachHosts.contains(QStringLiteral("flowcanvas"))) {
            m_flowCanvasExpanded = false;
            if (m_flowCanvas) {
                m_flowCanvas->setCanvasExpanded(false);
            }
            return;
        }
        m_flowCanvasExpanded = expanded;
        syncFlowCanvasModeLayout();
    });
    // 弹出独立窗口（Phase 4）：宿主窗口与占位 Tab 页生命周期由处理器管理。
    connect(m_flowCanvas, &FlowCanvas::popOutClicked, this, &MainWindow::handleFlowCanvasPopOutToggled);
    connect(m_processTabWidget, &QTabWidget::currentChanged, this, [this](int) {
        if (m_processTabWidget && m_processTabWidget->currentWidget() != m_flowCanvas && m_flowCanvasExpanded) {
            m_flowCanvasExpanded = false;
            if (m_flowCanvas) {
                m_flowCanvas->setCanvasExpanded(false);
            }
        }
        syncFlowCanvasModeLayout();
    });
    connect(m_flowCanvas, &FlowCanvas::pluginDropRequested, this, [this](const QString& pluginId, const QPointF& pos) {
        const QString pluginName = PluginManager::instance().resolveModuleName(pluginId);
        if (pluginName.isEmpty()) {
            statusBar()->showMessage(tr("插件已不可用，未加入流程"), 5000);
            return;
        }
        if (!ProjectManager::instance().currentProject() && !ProjectManager::instance().newProject()) {
            Logger::instance().error(tr("无法创建工程，不能添加插件：%1").arg(pluginName), "Flow");
            return;
        }
        QPoint quantized;
        if (!FlowCanvas::quantizeNodePosition(pos, &quantized)) {
            statusBar()->showMessage(tr("画布位置无效，未加入插件"), 5000);
            return;
        }
        beginPendingToolboxDrop(pluginName, m_processTreeController->topLevelItemCount(), QPointF(quantized), true);
    });

    // 布局协调器：catalog 只从运行时模块（按 ModuleInstance.id）构建，
    // 绝不依赖流程树顺序或显示名。
    auto catalogProvider = [this](const Project& project) {
        FlowGraphCatalog catalog;
        for (const ModuleInstance& instance : project.modules()) {
            IModule* module = m_flowModules.value(instance.id, nullptr);
            if (!module)
                continue;
            FlowGraphModule graphModule;
            graphModule.instanceId = instance.id;
            graphModule.flowType = module->flowControlType();
            graphModule.inputPorts = module->inputPorts();
            graphModule.outputPorts = module->outputPorts();
            catalog.modules.append(graphModule);
        }
        return catalog;
    };
    m_flowLayoutCoordinator =
        new FlowLayoutCoordinator(ProjectManager::instance().currentProject(), m_flowCanvas, catalogProvider, this);
    // B3.1：布局成功后由协调器按 displayOrder 重排流程树。
    m_flowLayoutCoordinator->setProcessTreeController(m_processTreeController);

    // ---- Tab 3: 数据源 ----
    m_dataSourcePanel = new DataSourcePanel(this);
    m_dataSourcePanel->setObjectName("DataSourcePanel");
    m_processTabWidget->addTab(m_dataSourcePanel, tr("数据源"));

    // 连接 DataSourcePanel 信号
    connect(m_dataSourcePanel, &DataSourcePanel::requestDisplay, this, &MainWindow::onDisplayDataSource);
    connect(m_dataSourcePanel, &DataSourcePanel::requestRemove, this, &MainWindow::onRemoveDataSource);
    connect(m_dataSourcePanel, &DataSourcePanel::requestVisibilityChanged, this,
            &MainWindow::onDataSourceVisibilityChanged);
    connect(m_dataSourcePanel, &DataSourcePanel::requestDisplayInNewViewport, this,
            &MainWindow::onDisplayDataSourceInNewViewport);
    connect(m_dataSourcePanel, &DataSourcePanel::requestShowInFolder, this, &MainWindow::onShowDataSourceInFolder);
    connect(m_dataSourcePanel, &DataSourcePanel::requestCopyPath, this, &MainWindow::onCopyDataSourcePath);

    processPanelLayout->addWidget(m_processTabWidget);

    // 图像显示区域 - 使用 DisplayManager 的中央视口
    QWidget* imageDisplayWidget = m_displayManager->centralDisplay();
    imageDisplayWidget->setObjectName("ImageDisplayWidget");
    imageDisplayWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    imageDisplayWidget->setMinimumSize(0, 0);
    imageDisplayWidget->setAcceptDrops(true);     // 接收文件拖放
    imageDisplayWidget->installEventFilter(this); // route drops to eventFilter

    m_rightTopSplitter->addWidget(processPanelWidget);

    processPanelWidget->setMinimumWidth(metrics.flowPanelWidth);
    processPanelWidget->setMaximumWidth(metrics.flowPanelWidth + 40);

    m_rightTopSplitter->addWidget(imageDisplayWidget);
    // 主视图在窄窗口下仍保留可用的结果检视区域。
    imageDisplayWidget->setMinimumWidth(520);

    // ========== 右侧检查器面板 ==========
    m_inspectorPanel = new ModuleInspectorPanel();
    m_inspectorPanel->setObjectName("ModuleInspectorPanel");
    m_inspectorPanel->setMinimumWidth(metrics.inspectorMinWidth);
    m_inspectorPanel->setMaximumWidth(metrics.inspectorMaxWidth);
    m_rightTopSplitter->addWidget(m_inspectorPanel);

    m_rightTopSplitter->setStretchFactor(0, 1); // 流程面板
    m_rightTopSplitter->setStretchFactor(1, 8); // 主视图
    m_rightTopSplitter->setStretchFactor(2, 0); // 检查器

    // 设置检查器初始宽度
    m_rightTopSplitter->setSizes({metrics.flowPanelWidth, 800, metrics.inspectorWidth});

    // 连接检查器信号
    connect(m_inspectorPanel, &ModuleInspectorPanel::paramsChanged, this,
            [this](const QString& instanceId, const QString& key, const QVariant& value) {
                const bool allowPausedCropRectEdit =
                    isAwaitingUserInputPause(instanceId) && key == QLatin1String("rectangles");
                if (!allowPausedCropRectEdit && rejectBusyFlowEdit(tr("修改模块参数"))) {
                    QPointer<ModuleInspectorPanel> inspectorPtr(m_inspectorPanel);
                    QMetaObject::invokeMethod(
                        this,
                        [inspectorPtr]() {
                            if (inspectorPtr)
                                inspectorPtr->refreshFromModule();
                        },
                        Qt::QueuedConnection);
                    return;
                }
                // Phase 2（隐式学习）：在写入前捕获旧参数，随后上报用户参数改动（未验证不落盘）
                QJsonObject oldParamsSnapshot;
                QString observedPluginId;
                if (Project* project = ProjectManager::instance().currentProject()) {
                    if (const std::optional<ModuleInstance> beforeMod = project->moduleById(instanceId)) {
                        oldParamsSnapshot = beforeMod->params;
                        observedPluginId = beforeMod->moduleId;
                    }
                }
                // 推入参数撤销栈（同时更新运行时模块和工程）
                pushParamCommand(instanceId, key, value);
                if (Project* project = ProjectManager::instance().currentProject()) {
                    if (const std::optional<ModuleInstance> afterMod = project->moduleById(instanceId)) {
                        AgentController::instance().observeUserParamEdit(
                            instanceId, observedPluginId.isEmpty() ? afterMod->moduleId : observedPluginId,
                            oldParamsSnapshot, afterMod->params);
                    }
                }
                m_modulesNeedSync = true;
                if (IModule* liveMod = m_flowModules.value(instanceId, nullptr); liveMod && m_flowCanvas) {
                    m_flowCanvas->refreshNodePorts(instanceId, liveMod->inputPorts(), liveMod->outputPorts());
                }
                if (m_selectedModuleId == instanceId) {
                    refreshInspectorInputSources(instanceId);
                }
                // 参数变化（含矩阵编辑器直接编辑/撤销重做）后立即刷新裁剪矩形叠加。
                updateCropRegionOverlay();
            });
    connect(m_inspectorPanel, &ModuleInspectorPanel::viewportInputRequested, this,
            &MainWindow::onViewportInputRequested);
    connect(m_inspectorPanel, &ModuleInspectorPanel::inputSourceChanged, this,
            &MainWindow::onInspectorInputSourceChanged, Qt::QueuedConnection);
    // 阶段 B 复核: 检查器启用/断点/备注编辑写回 Project 并同步 RunEngine
    auto applyRuntimeField = [this](const QString& instanceId, const QString& action,
                                    std::function<void(ModuleInstance&)> mut,
                                    std::function<void(const ModuleInstance&)> restore) {
        Project* project = ProjectManager::instance().currentProject();
        if (!project)
            return;
        if (rejectBusyFlowEdit(action)) {
            const auto current = project->moduleById(instanceId);
            if (current && m_inspectorPanel)
                restore(*current);
            return;
        }
        if (auto inst = project->moduleById(instanceId)) {
            ModuleInstance updated = *inst;
            mut(updated);
            project->updateModule(instanceId, updated);
            RunEngine& engine = RunEngine::instance();
            engine.setModuleDisabled(instanceId, !updated.enabled);
            engine.setBreakpoint(instanceId, updated.breakpoint);
            m_modulesNeedSync = true;
        }
    };
    connect(m_inspectorPanel, &ModuleInspectorPanel::enabledToggled, this,
            [this, applyRuntimeField](const QString& id, bool enabled) {
                applyRuntimeField(
                    id, QObject::tr("修改模块启用状态"), [enabled](ModuleInstance& m) { m.enabled = enabled; },
                    [this](const ModuleInstance& current) {
                        if (m_inspectorPanel)
                            m_inspectorPanel->setEnabledState(current.enabled);
                    });
            });
    connect(m_inspectorPanel, &ModuleInspectorPanel::breakpointToggled, this,
            [this, applyRuntimeField](const QString& id, bool bp) {
                applyRuntimeField(
                    id, QObject::tr("修改模块断点"), [bp](ModuleInstance& m) { m.breakpoint = bp; },
                    [this](const ModuleInstance& current) {
                        if (m_inspectorPanel)
                            m_inspectorPanel->setBreakpointState(current.breakpoint);
                    });
            });
    connect(m_inspectorPanel, &ModuleInspectorPanel::noteChanged, this,
            [this, applyRuntimeField](const QString& id, const QString& note) {
                applyRuntimeField(
                    id, QObject::tr("修改模块备注"), [note](ModuleInstance& m) { m.note = note; },
                    [this](const ModuleInstance& current) {
                        if (m_inspectorPanel)
                            m_inspectorPanel->setNoteState(current.note);
                    });
            });
    connect(m_inspectorPanel, &ModuleInspectorPanel::resetDefaultsRequested, this,
            [this](const QString& instanceId) { resetModuleParameters(instanceId); });
    connect(m_inspectorPanel, &ModuleInspectorPanel::rerunRequested, this, [this]() {
        if (!m_selectedModuleId.isEmpty()) {
            executeFlowOnce();
        }
    });
    connect(m_inspectorPanel, &ModuleInspectorPanel::advancedConfigRequested, this,
            [this](const QString& instanceId) { openAdvancedPluginConfig(instanceId); });
    connect(m_inspectorPanel, &ModuleInspectorPanel::pinChanged, this, [this](bool pinned) {
        Q_UNUSED(pinned)
        // 固定状态由检查器自行管理，此处仅记录
    });
    // 高: 手动折叠时重分配 splitter 空间
    connect(m_inspectorPanel, &ModuleInspectorPanel::collapseToggled, this, [this](bool collapsed) {
        if (!m_rightTopSplitter || !m_inspectorPanel)
            return;
        QList<int> sizes = m_rightTopSplitter->sizes();
        const int inspIdx = m_rightTopSplitter->indexOf(m_inspectorPanel);
        if (inspIdx < 0 || inspIdx >= sizes.size())
            return;
        if (collapsed) {
            int freed = sizes[inspIdx] - 32;
            sizes[inspIdx] = 32;
            if (sizes.size() > 1)
                sizes[1] += freed;
        } else {
            sizes[inspIdx] = 280;
            if (sizes.size() > 1)
                sizes[1] = qMax(620, sizes[1] - 280);
        }
        m_rightTopSplitter->setSizes(sizes);
    });
    connect(m_inspectorPanel, &ModuleInspectorPanel::closeRequested, this, [this]() { setInspectorVisibility(false); });

    // 连接流程树选择信号到检查器
    connect(m_flowCanvas, &FlowCanvas::editRejected, this,
            [this](const QString& reason) { statusBar()->showMessage(reason, 5000); });
    connect(m_flowCanvas, &FlowCanvas::nodeSelected, this,
            [this](const QString& nodeId) { selectModule(nodeId, true); });
    connect(m_flowCanvas, &FlowCanvas::connectionRequest, this,
            [this](const QString& fromId, const QString& fromPort, const QString& toId, const QString& toPort) {
                if (rejectBusyFlowEdit(tr("创建流程连线")))
                    return;
                QPointer<Project> project = ProjectManager::instance().currentProject();
                if (!project)
                    return;
                // P1-fix: 根据两端端口声明推断边类型
                FlowNodeItem* fromNode = m_flowCanvas->nodeItem(fromId);
                FlowNodeItem* toNode = m_flowCanvas->nodeItem(toId);
                bool isControl = false;
                if (fromNode && toNode) {
                    for (const PortSpec& spec : fromNode->outputPortSpecs()) {
                        if (spec.id == fromPort && spec.control) {
                            for (const PortSpec& inSpec : toNode->inputPortSpecs()) {
                                if (inSpec.id == toPort && inSpec.control) {
                                    isControl = true;
                                }
                            }
                        }
                    }
                }
                ModuleConnection conn;
                conn.fromModuleId = fromId;
                conn.toModuleId = toId;
                conn.fromPort = fromPort;
                conn.toPort = toPort;
                conn.edgeType = isControl ? QStringLiteral("control") : QStringLiteral("data");

                const auto normalizePort = [](const QString& port) {
                    return port.isEmpty() ? QStringLiteral("image") : port;
                };
                const QString normalizedFromPort = normalizePort(fromPort);
                const QString normalizedToPort = normalizePort(toPort);

                const auto collectTargetIncoming = [&](const QList<ModuleConnection>& connections,
                                                       bool* alreadyExists) {
                    QList<ModuleConnection> incoming;
                    for (const ModuleConnection& c : connections) {
                        if (c.toModuleId != toId || normalizePort(c.toPort) != normalizedToPort)
                            continue;
                        if (c.fromModuleId == fromId && normalizePort(c.fromPort) == normalizedFromPort) {
                            if (alreadyExists)
                                *alreadyExists = true;
                        }
                        incoming.append(c);
                    }
                    return incoming;
                };

                // 目标为非 multiple 输入且已有入边时，提示替换现有连接；若完全同边则幂等跳过。
                bool targetIsMultiple = true;
                if (toNode) {
                    for (const PortSpec& inSpec : toNode->inputPortSpecs()) {
                        if (inSpec.id == toPort) {
                            targetIsMultiple = inSpec.multiple;
                            break;
                        }
                    }
                }
                if (!targetIsMultiple) {
                    bool alreadyExists = false;
                    const QList<ModuleConnection> all = project->connections();
                    const QList<ModuleConnection> existing = collectTargetIncoming(all, &alreadyExists);
                    if (alreadyExists)
                        return;
                    if (!existing.isEmpty()) {
                        // 替换前校验新连线不成数据环，避免先删旧有效边再加非法新边；
                        // 控制边（含合法循环回边）交给 FlowGraphAnalyzer 校验，不在此误拒。
                        if (conn.edgeType == QLatin1String("data") &&
                            FlowCanvas::dataEdgeWouldCreateCycle(all, fromId, toId)) {
                            statusBar()->showMessage(tr("新连线会形成环，已保留现有连接"), 5000);
                            return;
                        }
                        QMessageBox box(this);
                        box.setIcon(QMessageBox::Question);
                        box.setWindowTitle(tr("输入已被占用"));
                        box.setText(tr("输入「%1.%2」已有一条连接。\n是否替换为来自「%3.%4」的新连接？")
                                        .arg(toId)
                                        .arg(toPort)
                                        .arg(fromId)
                                        .arg(fromPort));
                        QPushButton* replaceBtn = box.addButton(tr("替换现有连接"), QMessageBox::AcceptRole);
                        box.addButton(tr("取消"), QMessageBox::RejectRole);
                        box.setDefaultButton(replaceBtn);
                        box.exec();
                        if (box.clickedButton() != replaceBtn)
                            return;

                        // 模态框嵌套事件循环返回后复检工程有效性、运行态、节点与最新连接拓扑。
                        if (!project || ProjectManager::instance().currentProject() != project.data())
                            return;
                        if (rejectBusyFlowEdit(tr("替换流程连线")))
                            return;
                        if (!project->findModule(fromId) || !project->findModule(toId))
                            return;
                        bool nowExists = false;
                        const QList<ModuleConnection> latestAll = project->connections();
                        const QList<ModuleConnection> latestExisting = collectTargetIncoming(latestAll, &nowExists);
                        if (nowExists)
                            return;
                        if (conn.edgeType == QLatin1String("data") &&
                            FlowCanvas::dataEdgeWouldCreateCycle(latestAll, fromId, toId)) {
                            statusBar()->showMessage(tr("新连线会形成环，已保留现有连接"), 5000);
                            return;
                        }
                        for (const ModuleConnection& c : latestExisting)
                            project->removeConnectionWithPorts(c.fromModuleId, c.fromPort, c.toModuleId, c.toPort);
                    }
                }
                project->addConnection(conn);
            });

    m_rightSplitter->addWidget(m_rightTopSplitter);

    // 日志面板 - 下方区域
    m_logDock = new QDockWidget(this);
    m_logDock->setObjectName("LogDock");
    // QDockWidget 子类不像普通 QWidget 那样自动拿 WA_StyledBackground：探针实测
    // styledBG=0 / autoFill=0，QDockWidget#LogDock 那条 background-color 从未绘制，
    // 于是页签上方和左侧露出 workspace，角部面板色成了孤立的白块（看起来像框缺了一角）。
    m_logDock->setAttribute(Qt::WA_StyledBackground, true);
    m_logDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable |
                           QDockWidget::DockWidgetFloatable);

    // 创建 Tab 容器（日志 + 终端）
    m_logTerminalTabs = new QTabWidget();
    m_logTerminalTabs->setObjectName("LogTerminalTabs");
    m_logTerminalTabs->setMovable(false);
    m_logTerminalTabs->setDocumentMode(true);
    // 同上：关掉原生样式的页签底座线，否则深色主题下顶部会有一条 1px 白线。
    m_logTerminalTabs->tabBar()->setDrawBase(false);
    m_logTerminalTabs->tabBar()->setMinimumHeight(qMax(30, m_logTerminalTabs->tabBar()->fontMetrics().height() + 10));

    // 隐藏 dock 标题栏，节省空间
    m_logDock->setTitleBarWidget(new QWidget());

    // ===== Tab 1: 日志面板 =====
    QWidget* logWidget = new QWidget();
    logWidget->setObjectName(QStringLiteral("RuntimeLogTab"));
    logWidget->setStyleSheet("background-color: transparent;");
    QVBoxLayout* logLayout = new QVBoxLayout(logWidget);
    logLayout->setContentsMargins(0, 0, 0, 0);
    logLayout->setSpacing(0);

    m_logTable = new QTableWidget();
    m_logTable->setColumnCount(3);
    m_logTable->setHorizontalHeaderLabels(QStringList() << tr("时间") << tr("级别 ▼") << tr("消息"));
    m_logTable->horizontalHeader()->setStretchLastSection(true);
    m_logTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    m_logTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_logTable->setColumnWidth(0, 90);
    m_logTable->setColumnWidth(1, 70);

    // vertical header 固定宽度，替代重复的水平序号列
    const int logTextHeight = m_logTable->fontMetrics().height();
    m_logTable->horizontalHeader()->setFixedHeight(qMax(30, logTextHeight + 10));
    m_logTable->verticalHeader()->setDefaultSectionSize(qMax(26, logTextHeight + 6));
    m_logTable->verticalHeader()->setVisible(false);
    m_logTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_logTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_logTable->setObjectName("LogTable");
    m_logTable->setFrameShape(QFrame::NoFrame);
    // 设计稿 .lvl：级别列是 46px 圆角徽标，铺满整格的底色会让表格显得脏。
    m_logLevelDelegate = new LogLevelBadgeDelegate(m_logTable.data());
    m_logLevelDelegate->setTheme(ThemeManager::tokens(m_isDarkTheme), ThemeManager::layoutMetrics());
    m_logTable->setItemDelegateForColumn(1, m_logLevelDelegate);

    logLayout->addWidget(m_logTable);

    // 连接日志信号到表格
    connect(&Logger::instance(), &Logger::logAdded, this, &MainWindow::onLogAdded);
    connect(&Logger::instance(), &Logger::logsCleared, m_logTable, [this]() {
        m_logTable->setRowCount(0);
        if (m_logCountBadge)
            m_logCountBadge->setText(QStringLiteral("0"));
    });

    // 点击表头"级别"列弹出筛选菜单
    connect(m_logTable->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int logicalIndex) {
        if (logicalIndex == 1)
            showLogLevelMenu();
    });

    int logTabIndex = m_logTerminalTabs->addTab(logWidget, tr("运行日志"));

    // 设计稿 .tab .cnt：数量徽标要独立用 --raised/--border 画成胶囊，
    // QSS 的 ::tab 只能给整页签上色，做不到文本局部着色，所以挂真实 QLabel。
    auto* logBadge = new LogCountBadge(m_logTerminalTabs->tabBar());
    m_logCountBadge = logBadge;
    logBadge->setAlignment(Qt::AlignCenter);
    logBadge->setText(QString::number(m_logTable->rowCount()));
    logBadge->setTheme(ThemeManager::tokens(m_isDarkTheme));
    m_logTerminalTabs->tabBar()->setTabButton(logTabIndex, QTabBar::RightSide, logBadge);

    auto* logActions = new QWidget(m_logTerminalTabs);
    logActions->setObjectName("LogCornerActions");
    auto* logActionsLayout = new QHBoxLayout(logActions);
    logActionsLayout->setContentsMargins(0, 0, 4, 0);
    logActionsLayout->setSpacing(2);
    auto* clearLogButton = new QToolButton(logActions);
    clearLogButton->setObjectName("ClearLogButton");
    clearLogButton->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Clear, 16, QColor("#64748B")));
    clearLogButton->setToolTip(tr("清空日志"));
    clearLogButton->setAutoRaise(true);
    clearLogButton->setFixedSize(28, 28);
    connect(clearLogButton, &QToolButton::clicked, &Logger::instance(), &Logger::clearLogs);
    logActionsLayout->addWidget(clearLogButton);
    auto* collapseLogButton = new QToolButton(logActions);
    collapseLogButton->setObjectName("CollapseLogButton");
    collapseLogButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarShadeButton));
    collapseLogButton->setToolTip(tr("收起底部面板"));
    collapseLogButton->setAutoRaise(true);
    collapseLogButton->setFixedSize(28, 28);
    connect(collapseLogButton, &QToolButton::clicked, m_logDock, &QDockWidget::hide);
    logActionsLayout->addWidget(collapseLogButton);
    m_logTerminalTabs->setCornerWidget(logActions, Qt::TopRightCorner);

    // 双击日志标签打开落盘文件；单击只切换面板，避免抢焦点。
    m_logTerminalTabs->setTabToolTip(logTabIndex, tr("运行日志；双击打开日志文件"));
    connect(m_logTerminalTabs->tabBar(), &QTabBar::tabBarDoubleClicked, this, [this, logTabIndex](int index) {
        if (index == logTabIndex) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(Logger::instance().logFilePath()));
        }
    });

    // ===== Tab 2: 终端 =====
    m_terminalWidget = new TerminalWidget();
    m_terminalWidget->setObjectName(QStringLiteral("TerminalLogTab"));
    TerminalBridge::instance().initialize(m_terminalWidget);
    m_logTerminalTabs->setTabIcon(m_logTerminalTabs->addTab(m_terminalWidget, tr("终端")),
                                  logTabIcon(AppIconProvider::Icon::Terminal, ThemeManager::tokens(m_isDarkTheme)));

    // ===== Tab 3: Agent 对话 =====
    m_agentChatPanel = new AgentChatPanel(m_logTerminalTabs);
    m_agentChatTabIndex = m_logTerminalTabs->addTab(m_agentChatPanel, tr("Agent 对话"));
    m_logTerminalTabs->setTabIcon(m_agentChatTabIndex,
                                  logTabIcon(AppIconProvider::Icon::Agent, ThemeManager::tokens(m_isDarkTheme)));
    m_logTerminalTabs->setTabToolTip(m_agentChatTabIndex, tr("与 Agent 对话"));
    auto* expandChatButton = new QToolButton(logActions);
    expandChatButton->setObjectName("ExpandAgentChatButton");
    expandChatButton->setCheckable(true);
    expandChatButton->setAutoRaise(true);
    expandChatButton->setFixedSize(28, 28);
    expandChatButton->setIcon(style()->standardIcon(QStyle::SP_TitleBarMaxButton));
    expandChatButton->setToolTip(tr("展开对话"));
    expandChatButton->setAccessibleName(tr("展开对话"));
    expandChatButton->hide();
    logActionsLayout->insertWidget(1, expandChatButton);
    connect(expandChatButton, &QToolButton::toggled, this,
            [this, expandChatButton, savedSizes = QList<int>(), savedMax = 0](bool expanded) mutable {
                if (expanded) {
                    savedSizes = m_rightSplitter->sizes();
                    savedMax = m_logDock->maximumHeight();
                    const int total = savedSizes.value(0) + savedSizes.value(1);
                    m_logDock->setMaximumHeight(QWIDGETSIZE_MAX);
                    m_rightSplitter->setSizes({total / 3, total * 2 / 3});
                } else {
                    m_logDock->setMaximumHeight(savedMax);
                    m_rightSplitter->setSizes(savedSizes);
                }
                expandChatButton->setIcon(
                    style()->standardIcon(expanded ? QStyle::SP_TitleBarNormalButton : QStyle::SP_TitleBarMaxButton));
                expandChatButton->setToolTip(expanded ? tr("恢复面板高度") : tr("展开对话"));
                expandChatButton->setAccessibleName(expandChatButton->toolTip());
            });
    connect(m_logTerminalTabs, &QTabWidget::currentChanged, this,
            [this, logTabIndex, clearLogButton, expandChatButton](int index) {
                clearLogButton->setVisible(index == logTabIndex);
                expandChatButton->setVisible(index == m_agentChatTabIndex);
                if (index != m_agentChatTabIndex)
                    expandChatButton->setChecked(false);
            });
    connect(m_logDock, &QDockWidget::visibilityChanged, expandChatButton, [expandChatButton](bool visible) {
        if (!visible)
            expandChatButton->setChecked(false);
    });
    auto setAgentTabStatus = [this](const QString& tooltip, bool focus) {
        if (!m_logTerminalTabs || m_agentChatTabIndex < 0)
            return;
        m_logTerminalTabs->setTabToolTip(m_agentChatTabIndex, tooltip);
        if (focus) {
            m_logTerminalTabs->setCurrentIndex(m_agentChatTabIndex);
        }
    };
    connect(m_agentChatPanel, &AgentChatPanel::userMessageSent, this, [this, setAgentTabStatus](const QString& msg) {
        if (!m_agentChatPanel)
            return;
        setAgentTabStatus(tr("Agent 正在思考"), false);
        m_agentChatPanel->setThinking(true);
        AgentController::instance().sendUserMessage(msg);
        // 批3 复核三轮（P2-5）：校验期拒绝（未初始化/无客户端/忙碌）不会进入
        // Thinking——发送未生效，回填草稿供用户原样重试（面板为乐观 UI 已清空；
        // 已上屏的用户气泡保留，紧随的系统错误气泡说明未发送原因）
        if (AgentController::instance().state() != AgentController::AgentState::Thinking) {
            m_agentChatPanel->setThinking(false);
            m_agentChatPanel->restoreDraft(msg, {});
        }
    });
    connect(m_agentChatPanel, &AgentChatPanel::userMessageWithImagesSent, this,
            [this, setAgentTabStatus](const QString& msg, const QList<QPixmap>& images) {
                if (!m_agentChatPanel)
                    return;
                setAgentTabStatus(tr("Agent 正在思考"), false);
                m_agentChatPanel->setThinking(true);
                AgentController::instance().sendUserMessageWithImages(msg, images);
                // 批3 复核三轮（P2-5）：模型不支持图片/附件超限/未初始化等拒绝后
                // 回填草稿与附件（同上）
                if (AgentController::instance().state() != AgentController::AgentState::Thinking) {
                    m_agentChatPanel->setThinking(false);
                    m_agentChatPanel->restoreDraft(msg, images);
                }
            });
    connect(m_agentChatPanel, &AgentChatPanel::cancelRequested, this,
            []() { AgentController::instance().cancelCurrentRequest(); });
    connect(&AgentController::instance(), &AgentController::llmResponseReceived, this,
            [this, setAgentTabStatus](const QString& content, const QJsonArray& toolCalls) {
                if (!m_agentChatPanel)
                    return;
                Q_UNUSED(toolCalls);
                setAgentTabStatus(tr("Agent"), false);
                m_agentChatPanel->setThinking(false);
                m_agentChatPanel->clearToolPreview();
                // 流式：用终态文本对齐已有气泡；非流式/回退：新建气泡（设计 §5.5）
                if (m_agentChatPanel->isStreamActive()) {
                    m_agentChatPanel->finalizeStreamedMessage(content);
                } else {
                    m_agentChatPanel->addMessage(AgentMessageBubble::Sender::Agent, content);
                    // R1：非流式/回退响应也要展示 reasoning（折叠块，正文不含 reasoning）
                    m_agentChatPanel->setLastAgentReasoning(AgentController::instance().lastResponseReasoning());
                }
            });
    connect(&AgentController::instance(), &AgentController::llmErrorOccurred, this,
            [this, setAgentTabStatus](const QString& error) {
                if (!m_agentChatPanel)
                    return;
                setAgentTabStatus(tr("Agent 出错"), false);
                if (m_agentChatPanel->isStreamActive())
                    m_agentChatPanel->failStreamedMessage(tr("已中断"));
                m_agentChatPanel->setError(error);
                m_agentChatPanel->clearToolPreview();
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System, QString("Error: %1").arg(error));
                AgentActionLogEntry entry;
                entry.timestamp = QDateTime::currentDateTime();
                entry.actor = "System";
                entry.action = "LLM Error";
                entry.params = error;
                entry.result = "error";
                entry.undoable = false;
                entry.errorCategory = AgentController::instance().lastLLMErrorCategory();
                m_agentActionLogWidget->addEntry(entry);
            });
    connect(&AgentController::instance(), &AgentController::toolsPendingConfirmation, this,
            [this, setAgentTabStatus](const QJsonArray& toolCalls) {
                if (!m_agentChatPanel)
                    return;
                setAgentTabStatus(tr("等待确认"), true);
                m_agentChatPanel->setThinking(false);
                QList<AgentToolPreviewCard::ToolItem> items;
                QStringList toolSummary;
                for (const QJsonValue& v : toolCalls) {
                    QJsonObject tc = v.toObject();
                    AgentToolPreviewCard::ToolItem item;
                    item.name = tc["name"].toString();
                    if (item.name.isEmpty()) {
                        QJsonObject func = tc["function"].toObject();
                        item.name = func["name"].toString();
                        QJsonValue argsVal = func["arguments"];
                        if (argsVal.isString()) {
                            item.params = QJsonDocument::fromJson(argsVal.toString().toUtf8()).object();
                        } else if (argsVal.isObject()) {
                            item.params = argsVal.toObject();
                        }
                    } else {
                        item.params = tc["arguments"].toObject();
                    }
                    if (item.name == QLatin1String("edit_active_annotation_masks")) {
                        const QJsonObject raw = item.params;
                        QJsonObject safe{{QStringLiteral("operation"), raw.value(QStringLiteral("operation"))},
                                         {QStringLiteral("objectIds"), raw.value(QStringLiteral("objectIds"))},
                                         {QStringLiteral("strokePointCount"),
                                          raw.value(QStringLiteral("strokePoints")).toArray().size()}};
                        if (raw.contains(QStringLiteral("radiusPx")))
                            safe.insert(QStringLiteral("radiusPx"), raw.value(QStringLiteral("radiusPx")));
                        item.params = safe;
                    } else if (item.name == QLatin1String("edit_active_annotation_categories")) {
                        const QJsonObject raw = item.params;
                        QJsonObject safe{{QStringLiteral("operation"), raw.value(QStringLiteral("operation"))}};
                        for (const QString& key :
                             {QStringLiteral("category"), QStringLiteral("objectIds"), QStringLiteral("label")}) {
                            if (raw.contains(key))
                                safe.insert(key, raw.value(key));
                        }
                        item.params = safe;
                    }
                    const bool dangerous = ToolSchema::instance().findTool(item.name).dangerous;
                    toolSummary.append(QString("%1%2").arg(item.name, dangerous ? tr(" [高风险]") : QString()));
                    items.append(item);
                }
                if (!toolSummary.isEmpty()) {
                    m_agentChatPanel->addMessage(AgentMessageBubble::Sender::Tool,
                                                 tr("待确认工具：%1").arg(toolSummary.join(", ")));
                }
                // 阶段1 §4（审核整改 R2）：确认卡展示工程/摘要/副作用,并绑定 confirmationId
                AgentToolPreviewCard::ConfirmationContext context;
                const QJsonObject payload = AgentController::instance().pendingConfirmationPayload();
                context.confirmationId = payload.value(QStringLiteral("confirmationId")).toString();
                const QJsonObject ctx = payload.value(QStringLiteral("context")).toObject();
                context.summary = ctx.value(QStringLiteral("summary")).toString();
                context.reversibilityLabel = ctx.value(QStringLiteral("reversibilityLabel")).toString();
                context.projectName = ctx.value(QStringLiteral("projectName")).toString();
                context.projectPath = ctx.value(QStringLiteral("projectPath")).toString();
                for (const QJsonValue& sv : ctx.value(QStringLiteral("sideEffects")).toArray())
                    context.sideEffects.append(sv.toString());
                m_agentChatPanel->showToolPreview(items, context);
            });
    // 阶段1 审核整改 R2：批准/拒绝携带展示时绑定的 confirmationId；
    // 错配（旧批次迟到事件）返回 false——零副作用,给用户可见反馈
    connect(m_agentChatPanel, &AgentChatPanel::toolPreviewConfirmed, this, [this](const QString& confirmationId) {
        if (!m_agentChatPanel)
            return;
        if (!AgentController::instance().confirmPendingTools(confirmationId)) {
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::Tool,
                                         tr("该确认已失效或已被新批次取代，未执行任何操作"));
        }
    });
    connect(m_agentChatPanel, &AgentChatPanel::toolPreviewCancelled, this, [this](const QString& confirmationId) {
        if (!m_agentChatPanel)
            return;
        if (!AgentController::instance().rejectPendingTools(confirmationId)) {
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::Tool,
                                         tr("该取消请求对应已失效的确认批次，已忽略"));
        }
    });
    // 停止按钮 → 中止当前轮（设计 §5.6）
    connect(m_agentChatPanel, &AgentChatPanel::stopRequested, &AgentController::instance(),
            &AgentController::abortCurrentTurn);
    connect(&AgentController::instance(), &AgentController::agentTurnAborted, this, [this, setAgentTabStatus]() {
        setAgentTabStatus(tr("已停止"), false);
        m_agentChatPanel->setStopped();
    });
    connect(&AgentController::instance(), &AgentController::agentStateChanged, this,
            [this, setAgentTabStatus](AgentController::AgentState state) {
                switch (state) {
                case AgentController::AgentState::Thinking:
                    setAgentTabStatus(tr("Agent 正在思考"), false);
                    m_agentChatPanel->setThinking(true);
                    break;
                case AgentController::AgentState::Confirming:
                    setAgentTabStatus(tr("等待确认"), true);
                    break;
                case AgentController::AgentState::Executing:
                    setAgentTabStatus(tr("执行中（可停止）"), false);
                    m_agentChatPanel->setExecuting(true);
                    break;
                case AgentController::AgentState::Idle:
                    m_agentChatPanel->setExecuting(false);
                    break;
                }
            });
    // §3.7：token 用量显示
    connect(&AgentController::instance(), &AgentController::llmUsageReported, this,
            [this](int promptTokens, int completionTokens) {
                if (!m_agentTokenLabel)
                    return;
                m_agentTokenLabel->setText(tr("tokens: %1+%2").arg(promptTokens).arg(completionTokens));
                m_agentTokenLabel->show();
            });
    connect(&AgentController::instance(), &AgentController::usageStatsUpdated, m_agentChatPanel,
            &AgentChatPanel::setUsageStats);
    connect(&AgentController::instance(), &AgentController::planUpdated, m_agentChatPanel,
            &AgentChatPanel::setPlanSteps);
    connect(&AgentController::instance(), &AgentController::sessionRestored, m_agentChatPanel,
            &AgentChatPanel::restoreMessages);
    connect(&AgentController::instance(), &AgentController::checkpointRestored, this, [this]() {
        if (Project* project = ProjectManager::instance().currentProject()) {
            // 检查点回滚自带对话状态：抑制 onProjectOpened 的会话自动恢复，
            // 否则空对话检查点会被最新 session.json 回填覆盖。
            m_suppressAgentAutoRestore = true;
            onProjectOpened(project);
            m_suppressAgentAutoRestore = false;
        }
    });
    connect(m_agentChatPanel, &AgentChatPanel::compactRequested, this, [this]() {
        // Phase 3：llm 模式优先异步 LLM 摘要（不阻塞 UI 线程）；拒发/失败回退本地 digest
        if (AgentController::instance().isCompactionLlmMode() && AgentController::instance().startLlmCompaction()) {
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                         tr("已开始 LLM 摘要压缩，失败时自动回退本地摘要。"));
            return;
        }
        qint64 saved = 0;
        const int collapsed = AgentController::instance().compactConversationNow(&saved);
        if (collapsed > 0) {
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                         tr("已压缩 %1 条较早历史，节省约 %2 tokens。").arg(collapsed).arg(saved));
        } else {
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System, tr("当前对话无需压缩。"));
        }
    });
    connect(m_agentChatPanel, &AgentChatPanel::checkpointMenuRequested, this, [this](const QPoint& globalPos) {
        QMenu menu(this);
        QAction* saveCpAction = menu.addAction(tr("保存工程检查点…"));
        connect(saveCpAction, &QAction::triggered, this, [this]() {
            Project* project = ProjectManager::instance().currentProject();
            if (!project) {
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                             tr("当前未打开工程，无法保存检查点。"));
                return;
            }
            bool ok = false;
            const QString label = QInputDialog::getText(this, tr("保存检查点"), tr("检查点名称："), QLineEdit::Normal,
                                                        tr("手动检查点"), &ok);
            if (!ok)
                return;
            const QString id = AgentController::instance().createProjectCheckpoint(label);
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                         id.isEmpty() ? tr("检查点保存失败。")
                                                      : tr("已保存检查点：%1 (%2)").arg(label, id));
        });

        QAction* saveSessAction = menu.addAction(tr("保存当前会话"));
        connect(saveSessAction, &QAction::triggered, this, [this]() {
            const bool saved = AgentController::instance().saveSessionForCurrentProject(true);
            Project* p = ProjectManager::instance().currentProject();
            const bool hasSavedProject = p && !p->filePath().trimmed().isEmpty();
            if (saved) {
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                             hasSavedProject ? tr("已保存当前工程的 Agent 会话。")
                                                             : tr("已保存当前工作区的 Agent 会话。"));
            } else {
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System, tr("保存 Agent 会话失败。"));
            }
        });

        QAction* restoreSessAction = menu.addAction(tr("恢复上次会话"));
        connect(restoreSessAction, &QAction::triggered, this, [this]() {
            if (!AgentController::instance().restoreSessionForCurrentProject(true)) {
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                             tr("未找到当前工程或工作区已保存的会话。"));
            }
        });

        QAction* clearAction = menu.addAction(tr("新建/清空对话"));
        connect(clearAction, &QAction::triggered, this, [this]() {
            // 清空前先把当前对话归档进「历史会话」，避免开启新对话时丢失上下文。
            if (AgentController::instance().hasConversationHistory() &&
                ConfigManager::instance().groupBool("agent", "sessionPersistence", true)) {
                AgentController::instance().saveSessionForCurrentProject(true);
            }
            AgentController::instance().clearConversation();
            m_agentChatPanel->restoreMessages({});
        });

        // 历史会话管理：切换 / 删除已归档会话（当前会话前缀 ✓ 标记）。
        QMenu* sessionsSub = menu.addMenu(tr("历史会话"));
        const QList<AgentSessionStore::SessionSummary> sessions = AgentController::instance().listSavedSessions(true);
        const QString activeId = AgentController::instance().currentSessionId();
        if (sessions.isEmpty()) {
            QAction* emptyAct = sessionsSub->addAction(tr("暂无历史会话"));
            emptyAct->setEnabled(false);
        } else {
            for (const AgentSessionStore::SessionSummary& s : sessions) {
                const QString stamp = tr("%1 (%2条 · %3)").arg(s.title).arg(s.messageCount).arg(s.updatedAt.left(19));
                const QString label = (s.sessionId == activeId ? QStringLiteral("✓ ") : QString()) + stamp;
                QAction* act = sessionsSub->addAction(label);
                const QString targetId = s.sessionId;
                connect(act, &QAction::triggered, this, [this, targetId]() {
                    if (!AgentController::instance().switchToSavedSession(targetId, true)) {
                        m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System, tr("切换历史会话失败。"));
                    }
                });
            }
            sessionsSub->addSeparator();
            QMenu* deleteSub = sessionsSub->addMenu(tr("删除历史会话"));
            for (const AgentSessionStore::SessionSummary& s : sessions) {
                const QString title = s.title;
                const QString targetId = s.sessionId;
                const QString delLabel =
                    tr("%1 (%2条 · %3)").arg(s.title).arg(s.messageCount).arg(s.updatedAt.left(19));
                QAction* act = deleteSub->addAction(delLabel);
                connect(act, &QAction::triggered, this, [this, targetId, title]() {
                    // 仅删除归档副本；即使目标是当前激活会话也不影响内存中的对话状态。
                    if (AgentController::instance().deleteSavedSession(targetId, true)) {
                        m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                                     tr("已删除历史会话：%1").arg(title));
                    }
                });
            }
        }

        menu.addSeparator();
        QAction* memoryDialogAction = menu.addAction(tr("Agent 记忆管理…"));
        connect(memoryDialogAction, &QAction::triggered, this, [this]() {
            AgentMemoryDialog dlg(ProjectManager::instance().currentProject(), this);
            dlg.exec();
        });

        QAction* distillWorkflowAction = menu.addAction(tr("记住当前流程配方"));
        connect(distillWorkflowAction, &QAction::triggered, this, [this]() {
            Project* project = ProjectManager::instance().currentProject();
            if (!project) {
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                             tr("当前未打开工程，无法提炼流程配方。"));
                return;
            }
            const QString id = AgentMemoryStore::distillWorkflowRecipe(project, project->name(), MemoryScope::Project);
            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                         id.isEmpty() ? tr("流程配方提炼失败。")
                                                      : tr("已记住当前工程流程配方（%1）。").arg(id));
        });

        if (Project* project = ProjectManager::instance().currentProject()) {
            const QList<AgentSessionStore::CheckpointInfo> checkpoints = AgentSessionStore::listCheckpoints(project);
            if (!checkpoints.isEmpty()) {
                menu.addSeparator();
                QMenu* cpSub = menu.addMenu(tr("回滚到检查点"));
                const int count = qMin(10, checkpoints.size());
                for (int i = 0; i < count; ++i) {
                    const AgentSessionStore::CheckpointInfo& cp = checkpoints.at(i);
                    QAction* act = cpSub->addAction(
                        tr("%1 (%2模块 / %3)").arg(cp.label).arg(cp.moduleCount).arg(cp.timestamp.left(19)));
                    const QString cpId = cp.id;
                    connect(act, &QAction::triggered, this, [this, cpId]() {
                        if (!AgentController::instance().restoreProjectCheckpoint(cpId)) {
                            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                                         tr("回滚检查点失败（请确认流程未在运行）。"));
                        } else {
                            m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                                         tr("已回滚工程和对话至检查点 %1。").arg(cpId));
                        }
                    });
                }
            }
        }
        menu.exec(globalPos);
    });
    m_agentChatPanel->setMentionProvider([](QChar trigger) -> QList<AgentChatPanel::MentionEntry> {
        QList<AgentChatPanel::MentionEntry> items;
        Project* project = ProjectManager::instance().currentProject();
        if (trigger == QLatin1Char('@') && project) {
            for (const ModuleInstance& m : project->modules()) {
                const QString label = m.name.isEmpty() ? m.moduleId : m.name;
                items.append({label, QStringLiteral("@%1(id=%2)").arg(label, m.id), m.moduleId});
            }
        } else if (trigger == QLatin1Char('#') && project) {
            for (const ProjectFlow& flow : project->flows()) {
                items.append(
                    {flow.name.isEmpty() ? flow.id : flow.name, QStringLiteral("#flow:%1").arg(flow.id), flow.id});
            }
        } else if (trigger == QLatin1Char('$')) {
            for (const GlobalVariableSnapshot& var : GlobalVarManager::instance().userVariableSnapshots()) {
                items.append({var.name, QStringLiteral("$%1").arg(var.name), VarModel::dataTypeToString(var.type)});
            }
        }
        return items;
    });

    // ===== Tab 4: Agent 操作日志 =====
    m_agentActionLogWidget = new AgentActionLogWidget(m_logTerminalTabs);
    m_agentActionLogWidget->setObjectName(QStringLiteral("AgentLogTab"));
    const int agentLogTabIndex = m_logTerminalTabs->addTab(m_agentActionLogWidget, tr("Agent 日志"));
    m_logTerminalTabs->setTabToolTip(agentLogTabIndex, tr("Agent 操作日志；双击打开审计日志文件"));
    connect(m_logTerminalTabs->tabBar(), &QTabBar::tabBarDoubleClicked, this, [this, agentLogTabIndex](int index) {
        if (index != agentLogTabIndex)
            return;

        const QString auditPath = AgentAuditLog::instance().currentFilePath();
        const QString targetPath = QFileInfo::exists(auditPath) ? auditPath : PathUtils::logPath();
        QDesktopServices::openUrl(QUrl::fromLocalFile(targetPath));
    });
    connect(&AgentController::instance(), &AgentController::actionLogEntryAdded, m_agentActionLogWidget,
            &AgentActionLogWidget::addEntry);
    connect(m_agentActionLogWidget, &AgentActionLogWidget::undoRequested, this,
            [](int) { AgentController::instance().undoLastAgentAction(); });
    connect(&AgentController::instance(), &AgentController::undoRejected, this,
            [this](const QString& reason) { statusBar()->showMessage(reason, 5000); });
    connect(&AgentController::instance(), &AgentController::agentLoopIterating, this, [this, setAgentTabStatus]() {
        if (!m_agentChatPanel)
            return;
        setAgentTabStatus(tr("Agent 正在思考"), false);
        m_agentChatPanel->setThinking(true);
    });

    // ===== 流式接线（设计 §5/§4.4）=====
    connect(&AgentController::instance(), &AgentController::agentStreamStarted, this,
            [this]() { m_agentChatPanel->beginAgentStream(); });
    connect(&AgentController::instance(), &AgentController::agentStreamContentDelta, this,
            [this](const QString& text) { m_agentChatPanel->appendStreamContent(text); });
    connect(&AgentController::instance(), &AgentController::agentStreamReasoningDelta, this,
            [this](const QString& text) { m_agentChatPanel->appendStreamReasoning(text); });
    connect(&AgentController::instance(), &AgentController::agentStreamAborted, this,
            [this]() { m_agentChatPanel->abortStreamedMessage(tr("已停止")); });
    connect(&AgentController::instance(), &AgentController::agentStreamFallback, this,
            [this, setAgentTabStatus](const QString& reason) {
                setAgentTabStatus(tr("流式不可用，已回退整包响应"), false);
                m_agentChatPanel->abortStreamedMessage(tr("已回退"));
                m_agentChatPanel->addMessage(AgentMessageBubble::Sender::System,
                                             tr("流式不可用（%1），已回退为整包响应。").arg(reason));
            });
    connect(&AgentController::instance(), &AgentController::agentStreamTruncated, this,
            [setAgentTabStatus]() { setAgentTabStatus(tr("输出达到 max_tokens 上限"), false); });

    // ===== Tab 5: 全局测量结果 =====
    m_measurementResultsPanel = new MeasurementResultsPanel(m_logTerminalTabs);
    m_measurementResultsPanel->applyTheme(m_isDarkTheme);
    m_measurementResultsTabIndex = m_logTerminalTabs->addTab(m_measurementResultsPanel, tr("测量结果"));
    m_logTerminalTabs->setTabToolTip(m_measurementResultsTabIndex, tr("工程全局测量结果总表；点击行联动定位模块"));
    connect(m_measurementResultsPanel, &MeasurementResultsPanel::measurementSelected, this,
            [this](const QString& moduleId, const QString& regionId, const QString& itemId) {
                Q_UNUSED(itemId);
                if (moduleId.isEmpty()) {
                    return;
                }
                if (m_selectedModuleId == moduleId) {
                    m_selectedRegionId = regionId;
                    if (m_hasDisplayFrame && m_latestDisplayFrame.hasSnapshot()) {
                        updateFitResultOverlay3DFromSnapshot(resolvedLatestRunSnapshot());
                    }
                    return;
                }
                selectModule(moduleId, true, true);
                if (!regionId.isEmpty()) {
                    m_selectedRegionId = regionId;
                    if (m_hasDisplayFrame && m_latestDisplayFrame.hasSnapshot()) {
                        updateFitResultOverlay3DFromSnapshot(resolvedLatestRunSnapshot());
                    }
                }
            });

    // 设计稿 .log-tabs{padding:0 8px}：用外层容器整体让位，而不是只挪 QTabBar。
    // ::tab-bar{left/top} 只移动页签条，QStackedWidget 页面区仍按原矩形起算 ——
    // 终端的不透明内容会压到页签上（实测页签条 y=599..633、页面 y=629..，重叠 4px）。
    // 容器让位保证页签条与页面同一坐标系，不再重叠。
    auto* logDockHost = new QWidget(m_logDock);
    auto* logDockHostLayout = new QVBoxLayout(logDockHost);
    logDockHostLayout->setContentsMargins(ThemeManager::layoutMetrics().panelRadius +
                                              ThemeManager::layoutMetrics().borderWidth,
                                          ThemeManager::layoutMetrics().borderWidth + 3, 0, 0);
    logDockHostLayout->setSpacing(0);
    logDockHostLayout->addWidget(m_logTerminalTabs);
    m_logDock->setWidget(logDockHost);
    m_logDock->setMinimumHeight(220);

    m_rightSplitter->addWidget(m_logDock);
    m_rightSplitter->setStretchFactor(0, 7);
    m_rightSplitter->setStretchFactor(1, 3);

    // 底部面板使用 LayoutMetrics 的范围
    m_logDock->setMinimumHeight(metrics.bottomPanelMinHeight);
    m_logDock->setMaximumHeight(metrics.bottomPanelMaxHeight);
    m_rightSplitter->setSizes(QList<int>() << 620 << metrics.bottomPanelHeight);

    // 将右侧 Splitter 添加到主 Splitter
    m_mainSplitter->addWidget(m_rightSplitter);
    m_mainSplitter->setStretchFactor(0, 1);
    m_mainSplitter->setStretchFactor(1, 4);

    // 设置中央 widget
    mainContentLayout->addWidget(m_mainSplitter);
    setCentralWidget(mainContentWidget);

    // 区域圆角：五个区域各挂一层角部覆盖层（设计稿 .panel 的 8px）。
    // 视口由 DisplayManager 逐个创建，在 onViewportCreated 里补挂。
    attachPanelCorner(m_toolBoxDock);
    attachPanelCorner(processPanelWidget);
    attachPanelCorner(m_inspectorPanel);
    attachPanelCorner(m_logDock);

    // P2: 同步菜单勾选状态，自适应隐藏不设 userClosed
    // 高: setChecked 会触发 toggled → onToggleToolPanel → 设 userClosed，
    //     用 blockSignals 阻止 toggled 回调
    // 高: 不得在这里从 visibilityChanged(false) 反推 userClosed。窗口 hide/最小化时
    //     Qt 会把隐藏传播给子控件（最小化时窗口 isVisible 仍为 true，无法据此过滤），
    //     误判成用户关闭会污染 userClosed，切回窗口后自适应布局把工具面板永久隐藏。
    //     真实用户关闭路径（×按钮 / 视图菜单 / Agent 工具）都在 setVisible 之前自行
    //     写入 userClosed；自适应隐藏与聚焦模式本来就不该置 userClosed。
    //     与底部面板（m_logDock）的对称修复保持一致。
    connect(m_toolBoxDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (m_viewToolPanelAction && !m_focusMode) {
            const QSignalBlocker blocker(m_viewToolPanelAction);
            m_viewToolPanelAction->setChecked(visible);
        }
    });
    // 与工具面板对称：visibilityChanged 只同步菜单勾选状态，不能反向触发
    // toggled → onToggleBottomPanel → setVisible，否则窗口隐藏/最小化时 Qt 自动
    // 隐藏子控件会形成 feedback loop，切回窗口后底部面板被永久隐藏。
    connect(m_logDock, &QDockWidget::visibilityChanged, this, [this](bool visible) {
        if (m_viewBottomPanelAction && !m_focusMode) {
            const QSignalBlocker blocker(m_viewBottomPanelAction);
            m_viewBottomPanelAction->setChecked(visible);
        }
    });

    // 运行控制按钮已移至顶部工具栏，此处无需连接流程面板按钮信号

    // Esc 快捷键退出聚焦模式
    QShortcut* escShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(escShortcut, &QShortcut::activated, this, [this]() {
        if (m_focusMode) {
            toggleFocusMode();
        }
    });
}

QString MainWindow::toolDisplayName(const QString& pluginName, const QString& fallback) const {
    return m_toolBox ? m_toolBox->toolDisplayName(pluginName, fallback) : (fallback.isEmpty() ? pluginName : fallback);
}

void MainWindow::onToggleToolPanel(bool checked) {
    m_toolPanelUserClosed = !checked;
    if (m_toolBoxDock) {
        m_toolBoxDock->setVisible(checked);
    }
}

void MainWindow::onToggleProcessPanel(bool checked) {
    if (m_processTabWidget) {
        m_processTabWidget->setVisible(checked);
    }
}

void MainWindow::onToggleBottomPanel(bool checked) {
    if (m_logDock) {
        m_logDock->setVisible(checked);
    }
}

// ---------------------------------------------------------------------------
// 弹出独立窗口 / 归位（Phase 4）：视口与流程画布 → DetachableHostWindow
// ---------------------------------------------------------------------------

namespace {
// 画布宿主的固定 key（与视口 id 命名空间区分）。
constexpr char kFlowCanvasHostKey[] = "flowcanvas";
} // namespace

void MainWindow::handleViewportPopOutToggled(const QString& viewportId) {
    if (!m_displayManager) {
        return;
    }
    if (m_detachHosts.contains(viewportId)) {
        // 弹窗内「归位」按钮：走归位路径（宿主销毁 + 网格恢复）。
        reattachPoppedViewport(viewportId);
        return;
    }
    ViewportWidget* viewport = m_displayManager->viewport(viewportId);
    if (!viewport) {
        return;
    }
    auto* host = new DetachableHostWindow(this);
    host->setHostTitle(QString("%1 · 独立窗口").arg(viewport->title()));
    m_detachHosts.insert(viewportId, host);
    connect(host, &DetachableHostWindow::reattachRequested, this,
            [this, viewportId]() { reattachPoppedViewport(viewportId); });
    // 占位卡片先接管原网格位置，再把视口 widget 移入宿主窗口
    //（reparent 触发的 GL 上下文重建由 ViewportWidget::changeEvent 兜底重投递）。
    m_displayManager->popOutViewport(viewportId);
    host->adoptContent(viewport);
    viewport->setPoppedOut(true);
    host->show();
}

void MainWindow::reattachPoppedViewport(const QString& viewportId) {
    DetachableHostWindow* host = m_detachHosts.take(viewportId);
    if (m_displayManager) {
        // relayout 的 addWidget 把视口 reparent 回中央区网格；占位卡片销毁。
        m_displayManager->reattachViewport(viewportId);
        if (ViewportWidget* viewport = m_displayManager->viewport(viewportId)) {
            viewport->setPoppedOut(false);
        }
    }
    if (host) {
        host->deleteLater();
    }
}

void MainWindow::handleFlowCanvasPopOutToggled() {
    const QString hostKey = QString::fromLatin1(kFlowCanvasHostKey);
    if (m_detachHosts.contains(hostKey)) {
        // 归位：画布先回原 Tab 位置（reparent 离开宿主），占位页销毁，宿主随后销毁。
        DetachableHostWindow* host = m_detachHosts.take(hostKey);
        const int tabIndex = m_flowCanvasTabIndex;
        m_flowCanvasTabIndex = -1;
        if (m_processTabWidget && m_flowCanvas) {
            if (m_flowCanvasPlaceholder) {
                const int placeholderIndex = m_processTabWidget->indexOf(m_flowCanvasPlaceholder);
                if (placeholderIndex >= 0) {
                    m_processTabWidget->removeTab(placeholderIndex);
                }
                m_flowCanvasPlaceholder->deleteLater();
                m_flowCanvasPlaceholder = nullptr;
            }
            const int insertIndex =
                tabIndex >= 0 ? qMin(tabIndex, m_processTabWidget->count()) : m_processTabWidget->count();
            m_processTabWidget->insertTab(insertIndex, m_flowCanvas, tr("画布"));
        }
        if (m_flowCanvas) {
            m_flowCanvas->setPopOutActive(false);
        }
        if (host) {
            host->deleteLater();
        }
        // 归位后同步步宽状态（展开/收起布局回归）。
        syncFlowCanvasModeLayout();
        return;
    }
    if (!m_processTabWidget || !m_flowCanvas) {
        return;
    }
    const int tabIndex = m_processTabWidget->indexOf(m_flowCanvas);
    if (tabIndex < 0) {
        return;
    }
    m_processTabWidget->removeTab(tabIndex); // removeTab 不销毁页面 widget
    m_flowCanvasTabIndex = tabIndex;
    // 占位 Tab 页：原位置显示「点击归位」入口。
    m_flowCanvasPlaceholder = new QWidget(m_processTabWidget);
    m_flowCanvasPlaceholder->setObjectName(QStringLiteral("FlowCanvasPopOutPlaceholder"));
    auto* placeholderLayout = new QVBoxLayout(m_flowCanvasPlaceholder);
    placeholderLayout->setContentsMargins(12, 12, 12, 12);
    placeholderLayout->setSpacing(10);
    auto* placeholderLabel = new QLabel(tr("流程画布已弹出至独立窗口"), m_flowCanvasPlaceholder);
    placeholderLabel->setObjectName(QStringLiteral("FlowCanvasPopOutPlaceholderLabel"));
    placeholderLabel->setAlignment(Qt::AlignCenter);
    placeholderLabel->setWordWrap(true);
    auto* placeholderBtn = new QPushButton(tr("点击归位"), m_flowCanvasPlaceholder);
    placeholderBtn->setObjectName(QStringLiteral("FlowCanvasPopOutPlaceholderBtn"));
    connect(placeholderBtn, &QPushButton::clicked, this, &MainWindow::handleFlowCanvasPopOutToggled);
    placeholderLayout->addStretch();
    placeholderLayout->addWidget(placeholderLabel);
    placeholderLayout->addWidget(placeholderBtn, 0, Qt::AlignHCenter);
    placeholderLayout->addStretch();
    m_processTabWidget->insertTab(tabIndex, m_flowCanvasPlaceholder, tr("画布"));
    // 画布弹出前若处于「展开画布」状态，先收起主窗口侧栏，避免左侧继续占宽展示占位页。
    m_flowCanvasExpanded = false;
    m_flowCanvas->setCanvasExpanded(false);
    syncFlowCanvasModeLayout();

    auto* host = new DetachableHostWindow(this);
    host->setHostTitle(tr("流程画布 · 独立窗口"));
    m_detachHosts.insert(hostKey, host);
    connect(host, &DetachableHostWindow::reattachRequested, this, &MainWindow::handleFlowCanvasPopOutToggled);
    host->adoptContent(m_flowCanvas);
    m_flowCanvas->setPopOutActive(true);
    host->show();
}

void MainWindow::restoreAllDetachedContent() {
    // 关闭/析构路径：所有弹出内容归位（宿主窗口随之销毁），防悬空引用与退出残留。
    const QStringList keys = m_detachHosts.keys();
    for (const QString& key : keys) {
        if (key == QLatin1String(kFlowCanvasHostKey)) {
            handleFlowCanvasPopOutToggled();
        } else {
            reattachPoppedViewport(key);
        }
    }
    m_detachHosts.clear();
}

} // namespace DeepLux
