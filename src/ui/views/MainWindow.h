#pragma once

#include "core/common/Logger.h"
#include "core/display/DisplayData.h"
#include "core/display/ViewportBinding.h"
#include "core/engine/DisplayFrame.h"
#include "core/engine/FlowGraphAnalyzer.h"
#include "core/model/ImageData.h"
#include "core/model/Project.h"

#include <QComboBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMap>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QPushButton>
#include <QRectF>
#include <QSet>
#include <QShortcut>
#include <QSplitter>
#include <QStatusBar>
#include <QStringList>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QUndoCommand>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <QVector>
#include <memory>
#include <optional>

class QDialog;
class QMessageBox;
class QVBoxLayout;
class QFrame;
class QKeyEvent;

namespace DeepLux {
class FlowCanvas;
class DisplayManager;
class DataSourceDisplayController;
class ImageRefreshCoalescer;
class ViewportWidget;
class DetachableHostWindow;
class TerminalWidget;
class AgentActionLogWidget;
class AgentChatPanel;
class ProcessTreeController;
class FlowLayoutCoordinator;
class ModuleInspectorPanel;
class SamAnnotatorDialog;
class SystemParamView;
class TopArcDecoration;
class PanelCornerOverlay;
class ProcessNodeDelegate;
class LogLevelBadgeDelegate;
class LoginDialog;
class AgentSettingsDialog;
class KnowledgeBaseDialog;
class GlobalVarView;
class ToolBox;
class MeasurementResultsPanel;

class IModule;
struct PointCloudData;
struct PluginInfo;

class ReorderLinearChainCommand;

class MainWindow : public QMainWindow {
    Q_OBJECT

    friend class ReorderLinearChainCommand;

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

#ifdef DEEPLUX_BUILD_TESTS
    // 测试注册的模块默认由 MainWindow 持有；外部持有的模块必须使用 borrowed 变体。
    Q_INVOKABLE void registerFlowModule(const QString& instanceId, IModule* module);
    void registerBorrowedFlowModule(const QString& instanceId, IModule* module);

    // 测试辅助：Agent 聊天面板（批3 复核四轮 P2-5 草稿恢复回归）
    AgentChatPanel* agentChatPanel() const;

    // 测试辅助：重置检查器关闭状态
    void resetInspectorClosed();
    // 测试辅助：按 (源行, 目标插入行) 走一次真实的流程树拖动分发路径；
    // 返回空串表示成功，否则为拒绝/提交失败原因。
    Q_INVOKABLE QString reorderProcessTreeForTest(int sourceRow, int insertRow);
    // 测试辅助：在候选构造完成后、push 之前注入一次外部结构编辑，
    // 用于验证命令的 session + 指纹校验能令失效命令 obsolete 且零残留。
    Q_INVOKABLE void setInvalidateNextReorderForTest(bool enabled);
    // 测试辅助：最近一次结构编辑失败原因。
    Q_INVOKABLE QString lastStructureError() const;
    Q_INVOKABLE void setProcessItemStatusForTest(int topLevelIndex, const QString& status, const QString& timeText);
    // 测试/截图辅助：统一选择入口（同步流程树/画布/检查器）
    void selectModuleForCapture(const QString& instanceId) {
        selectModule(instanceId, true, true);
    }
    // 测试辅助：清空选择（与关闭检查器走同一 selectModule(QString()) 路径），
    // 用于"关闭检查器后测量叠加清除"回归。
    void clearSelectionForCapture() {
        selectModule(QString(), false);
    }
    void adaptInspectorLayoutForTest() {
        adaptInspectorLayout();
    }
    void setLatestDisplayFrameForTest(const DisplayFrame& frame) {
        m_latestDisplayFrame = frame;
        m_hasDisplayFrame = frame.hasSnapshot();
    }
    void updateFitResultOverlay3DForTest(const QMap<QString, QVariantMap>& snapshot) {
        updateFitResultOverlay3D(snapshot);
    }
    void renderDisplayFrameForTest(const DisplayFrame& frame) {
        renderDisplayFrame(frame);
    }
#endif

private slots:
    void onNewSolution();
    void onSolutionList();
    void onOpenProject();
    void onOpenProjectPath(const QString& filePath);
    void onSaveProject();
    void onQuickMode();
    void onQuickMeasure();
    void onQuickAnnotate();
    void onRunOnce();
    void onRunCycle();
    void onStepRun();
    void onStop();
    void executeFlowOnce();
    void resetFlowRunPresentation();
    void onUserLogin();
    void onGlobalVar();
    void onCameraSettings();
    void onCommSettings();
    void onHardwareConfig();
    void onHome();
    void onToggleTheme();
    void onDeviceSettings();
    void onSystemSettings();
    void onScreenshot();
    void onTest3DRender();
    void onAbout();
    void onLogAdded(const LogEntry& entry);
    void onLogFilterChanged(int index);
    void showLogLevelMenu();
    void onImportImage();
    void onToggleToolPanel(bool checked);
    void onToggleProcessPanel(bool checked);
    void onToggleBottomPanel(bool checked);
    void onProjectOpened(Project* project);
    void onProjectClosed();
    void onDataSourceAdded(const DataSource& ds);
    void onDataSourceRemoved(const QString& id);
    void onDataSourceVisibilityChanged(const QString& dataSourceId, bool visible);
    void onDisplayDataSource(const QString& dataSourceId);
    QJsonObject executeAgentDataSourceViewAction(const QString& toolName, const QJsonObject& params);
    void onDisplayDataSourceInNewViewport(const QString& dataSourceId);
    void onRemoveDataSource(const QString& dataSourceId);
    void onShowDataSourceInFolder(const QString& dataSourceId);
    void onCopyDataSourcePath(const QString& dataSourceId);
    void onViewportCreated(const QString& viewportId, ViewportWidget* viewport);
    void onViewportInputRequested(const QString& instanceId, const QString& key);
    void onPoint2DPicked(const QPointF& point);
    void onPoint3DPicked(const QVector3D& point);
    void _phase8_openAdvancedPluginConfig(const QString& instanceId);
    void _phase8_toggleFocusMode();

private:
    void handlePoint3DPicked(double x, double y, double z);
    void setInspectorVisibility(bool visible);
    QJsonObject closeViewportById(const QString& viewportId);
    QJsonObject copyDataSourcePathById(const QString& dataSourceId);
    QJsonObject executeAgentQuickMeasurementAction(const QString& toolName, const QJsonObject& params);
    void applyAgentSettings(const AgentSettingsDialog& dialog);
    QJsonObject quickMeasurementConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject executeAgentActiveAnnotationAction(const QString& toolName, const QJsonObject& params);
    QJsonObject activeAnnotationSessionOpenConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject activeAnnotationMaskConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject activeAnnotationCategoryConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject activeAnnotationPromptCancelConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject activeAnnotationSessionSaveConfirmationSnapshot(const QJsonObject& params) const;
    QJsonObject currentAgentQuickMeasurementStatus() const;
    bool agentQuickMeasurementTargetStillValid(QString* reason = nullptr) const;
    void cancelAgentQuickMeasurement(const QString& status, const QString& reason);
    void completeAgentQuickMeasurement();

    void setupUi();
    void setupMenuBar();
    void setupToolBar();
    void setupStatusBar();
    void setupMainLayout();
    void updateProjectContext(Project* project);
    void resetModuleParameters(const QString& instanceId);
    QString toolDisplayName(const QString& pluginName, const QString& fallback = QString()) const;

    // 创建工具栏图标
    QIcon createIcon(const QString& name);

protected:
    virtual bool openDesktopUrl(const QUrl& url) const;
    bool eventFilter(QObject* watched, QEvent* event) override;
    // Esc：优先退出临时单格放大（Phase 3 solo 态）；其余情况透传基类。
    void keyPressEvent(QKeyEvent* event) override;
    void beginPendingToolboxDrop(const QString& pluginName, int insertRow, const QPointF& canvasPosition = QPointF(),
                                 bool positionCanvasNode = false);
    void schedulePendingToolboxDrop(const QString& pluginName, const QString& instanceName, QTreeWidgetItem* item,
                                    const QString& token, Project* targetProject,
                                    const QPointF& canvasPosition = QPointF(), bool positionCanvasNode = false);
    void commitPendingToolboxDrop(const QString& pluginName, const QString& instanceName, QTreeWidgetItem* item,
                                  const QString& token, Project* targetProject,
                                  const QPointF& canvasPosition = QPointF(), bool positionCanvasNode = false);
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;

    // 左侧面板
    QDockWidget* m_toolBoxDock = nullptr;
    // 工具箱控件
    ToolBox* m_toolBox = nullptr;

    // 流程栏控件
    QTreeWidget* m_processTree = nullptr;
    QLabel* m_processTimeLabel = nullptr;
    QWidget* m_processStatusWidget = nullptr;
    bool m_isRunning = false;
    bool m_isCycleMode = false;
    bool m_isStepMode = false;
    bool m_closeWhenRunFinishes = false;
    bool m_closeAwaitingServiceJob = false;
    // 检查点回滚期间抑制 Agent 会话自动恢复（checkpointRestored → onProjectOpened 链路）：
    // 回滚自带对话状态，空检查点不得被最新 session.json 覆盖。
    bool m_suppressAgentAutoRestore = false;
    QMetaObject::Connection m_deferredCloseJobFinishedConn;
    QMetaObject::Connection m_deferredCloseJobFailedConn;
    bool m_closeUnsavedChangesResolved = false;
    bool m_cameraShutdownStarted = false;
    bool m_cameraShutdownReady = false;
    QMetaObject::Connection m_cameraShutdownConnection;
    QMetaObject::Connection m_cameraShutdownFailureConnection;
    QTimer* m_cycleTimer = nullptr;

    // 流程执行时间和高亮
    QMap<QString, int> m_moduleExecutionTimes;         // 模块实例名 -> 执行时间(ms)
    QTreeWidgetItem* m_currentExecutingItem = nullptr; // 当前正在执行的项目
    QString m_currentExecutingName;  // 同上，供状态胶囊显示（不解引用可能已删除的 item）
    int m_currentExecutingIndex = 0; // 当前执行索引
    ImageData m_flowInput;           // 流程执行时的输入数据
    int m_flowTotalTime = 0;         // 总耗时
    bool m_modulesNeedSync = true;   // 流程树变化后才能重新同步到 RunEngine

    // 底部面板
    QDockWidget* m_logDock = nullptr;
    QPointer<QTableWidget> m_logTable;
    // 设计稿 .tab .cnt：运行日志页签右侧的数量徽标。QTabBar 会被重建，用 QPointer 防止悬空。
    QPointer<QLabel> m_logCountBadge;
    QComboBox* m_logFilterCombo = nullptr;
    int m_logFilterLevel = 0; // 0=全部, 1=Debug, 2=Info, 3=Warning, 4=Error
    bool m_logScrollPending = false;

    // 终端面板（Tab 方案）
    QTabWidget* m_logTerminalTabs = nullptr;
    TerminalWidget* m_terminalWidget = nullptr;
    AgentActionLogWidget* m_agentActionLogWidget = nullptr;
    QPointer<AgentChatPanel> m_agentChatPanel;
    int m_agentChatTabIndex = -1;
    QPointer<MeasurementResultsPanel> m_measurementResultsPanel;
    int m_measurementResultsTabIndex = -1;

    // 顶部工程上下文与状态栏
    QLabel* m_userLabel = nullptr;
    QLabel* m_projectLabel = nullptr;
    QWidget* m_processTabContent = nullptr;
    QWidget* m_flowSelectorBar = nullptr;
    QComboBox* m_flowSelectorCombo = nullptr;
    QLabel* m_runStatusLabel = nullptr;
    QLabel* m_cameraStatusLabel = nullptr;
    QLabel* m_agentTokenLabel = nullptr; // §3.7 Agent token 用量
    QLabel* m_timeLabel = nullptr;
    // 最后导入的图像路径
    QString m_lastImportedImagePath;
    // 仅记录用户主动打开的额外视图，默认数据源都渲染在主视图。
    std::unique_ptr<DataSourceDisplayController> m_dataSourceDisplay;
    // 自动配置流程中第一个GrabImage模块的图像路径
    bool autoConfigureGrabImage(const QString& filePath);

    // 主题
    bool m_isDarkTheme = false;
    void applyTheme();
    void updateTopArcGeometry();
    // 区域圆角：面板容器自己的 border-radius 会被不透明子控件盖住，
    // 改由贴在面板之上的覆盖层补四个角（设计稿 .panel 的 --r-panel）。
    void attachPanelCorner(QWidget* host);
    /// 日志页签图标随主题重设（设计稿 svg.ic{stroke:currentColor}，选中态用 accent）。
    void refreshLogTabIcons();
    void refreshPanelCorners();
    Q_INVOKABLE void setUiRunningState(bool running, bool cycleMode);
    Q_INVOKABLE void setStepMode(bool enabled);
    void updateRunButtonStates();
    void updateBreakpointRunControls(bool paused);
    Q_INVOKABLE bool syncModulesToRunEngine();
    // 后台执行（设计 §8.1）：运行控制统一走 FlowExecutionService，
    // MainWindow 只负责同步模块、更新按钮状态与 job 级收尾。
    bool startRunThroughService(bool cycleMode);
    void finishRunUi();
    // 后台执行（设计 §7.2/§7.3/§7.4/§7.5）：显示帧合并器、帧内快照叠加与降级开关。
    void renderDisplayFrame(const DisplayFrame& frame);
    // 多视口绑定路由（Phase 1）：轮末快照帧按各视口 ViewportBinding 解析来源模块/区域并分别投递。
    void renderDisplayFrameToBoundViewports(const DisplayFrame& frame);
    // 解析视口绑定的来源模块/区域：FollowSelection→选中模块；PinnedNode→固定节点；
    // FlowOverview→共享底图模块（当前帧模块或最早媒体条目）。
    bool resolveViewportMediaSource(const ViewportBinding& binding, const DisplayFrame& frame,
                                    const QMap<QString, DisplayMediaEntry>& media, QString& moduleId, QString& regionId,
                                    bool allowExplicitViewportFrame = false) const;
    // 按解析出的来源把底图/底云投递到指定视口（媒体表身份校验 + 快照点云回退）。
    void renderViewportBaseMedia(const QString& viewportId, const QString& moduleId, const QString& regionId,
                                 const DisplayFrame& frame, const QMap<QString, DisplayMediaEntry>& media);
    // 切换选中后仅重渲 FollowSelection 视口（PinnedNode/FlowOverview 视口不被选择抢占）。
    void refreshSelectionBoundViewports(const QString& instanceId);
    // 多视口下中间帧（无快照）的目标视口：显式视口优先；"main" 落到第一个非固定视口。
    QString midRoundFrameTargetViewport(const DisplayFrame& frame) const;
    // 来源绑定入口（Phase 2）：视口菜单选择后统一更新绑定、持久化并立即重渲该视口。
    void onViewportBindingRequested(const QString& viewportId, const ViewportBinding& binding);
    // viewportBindingChanged 驱动：「主视口多区域概览」勾选态与所有视口按钮标签双向同步。
    void syncViewportBindingUi(const ViewportBinding& changed);
    // 立即从最近一次快照帧重渲指定视口（无需等待下次运行）。
    void refreshViewportFromLatestFrame(const QString& viewportId);
    // 当前工程的模块/区域清单（ViewportWidget「固定模块/区域」菜单数据源）。
    QList<ViewportSourceEntry> currentViewportSourceEntries() const;

    // 弹出独立窗口/归位（Phase 4）：视口与流程画布可 reparent 到 DetachableHostWindow；
    // 占位卡片/宿主关闭按钮/主窗口关闭三条路径都收敛到同一归位入口。
    void handleViewportPopOutToggled(const QString& viewportId);
    void handleFlowCanvasPopOutToggled();
    void reattachPoppedViewport(const QString& viewportId);
    // 主窗口关闭/析构前把所有弹出内容归位并销毁宿主窗口（防悬空引用与退出残留）。
    void restoreAllDetachedContent();
    void updateDisplayCaptureForVisibility();
    void clearExecutionHighlight(QTreeWidgetItem* item);
    void showProcessModuleOutput(QTreeWidgetItem* item, bool userInitiated = false);
    Q_INVOKABLE void displayImage(const ImageData& image, const QString& label = QString(),
                                  const QString& moduleId = QString(), int delayMs = 0);
    bool importFile(const QString& filePath);
    bool importImageFile(const QString& filePath, const QString& existingDataSourceId = QString(),
                         bool rebuildPrimaryDisplay = true);
    bool importPointCloudFile(const QString& filePath, const QString& existingDataSourceId = QString(),
                              bool rebuildPrimaryDisplay = true);
    bool displayDataSourceById(const QString& dataSourceId, QString* errorCode = nullptr);
    bool displayDataSourceInDedicatedViewportById(const QString& dataSourceId, QString* errorCode = nullptr,
                                                  QString* viewportId = nullptr, bool* created = nullptr);
    bool setDataSourceVisibilityById(const QString& dataSourceId, bool visible, QString* errorCode = nullptr);
    void clearCentralDisplay();
    ViewportWidget* primaryDataSourceViewport();
    void rebuildPrimaryDataSourceDisplay();
    QString ensureDataSourceViewport(const QString& dataSourceId, const QString& title);
    void clearDataSourceViewports();

    // 阶段 7: 流程树 data-role 高亮（替代 setBackground）
    void setProcessItemStatus(QTreeWidgetItem* item, const QString& status, const QString& timeText = QString());
    /// 运行中的阶段文字（如「等待拾取 1/2」），与状态点分开写入右列。
    void setProcessItemStageText(QTreeWidgetItem* item, const QString& text);
    // 阶段 8: 提取高级配置弹窗
    void openAdvancedPluginConfig(const QString& instanceId);
    // 阶段 8: 聚焦模式
    void toggleFocusMode();
    bool m_focusMode = false;
    bool m_focusSavedLogVisible = false;
    void addMeasurementConfigAction(QVBoxLayout* layout, const QString& consumerModuleId,
                                    const QString& consumerInstanceId, QDialog* dialog);
    QString ensureMeasurementInputForMode(const QString& mode, const QString& consumerInstanceId);
    IModule* measurementInputForPicking(QString& instanceId);
    bool requestMeasurementInputForRun();
    bool bindMeasurementPickViewport(const QString& viewportId);
    void clearPendingMeasurementPick();
    void finishMeasurementPick(const QString& instanceId, const QJsonObject& params, bool is3D);
    void refreshMeasurementOverlay(const QJsonObject& params, int visibleSteps);
    void refreshMeasurementOverlay3D(const QJsonObject& params, int visibleSteps);
    void updateMeasurementResultOnOverlay();
    // CropImage 视窗框选会话：检查器「在主视窗中框选」或运行遇到空裁剪框时自动启动；选中矩形写回 rectangles。
    void handleUserInputPauseHit(const QString& moduleName);
    bool isAwaitingUserInputPause(const QString& instanceId) const;
    void beginCropRegionPick(const QString& instanceId, bool forPausedRun = false);
    void endCropRegionPick(const QString& message = QString());
    void handleCropRegionSelected(const QRectF& rect, bool isRasterBounds);
    void handleCropRegionEdited(int index, const QPolygonF& imagePolygon);
    void updateCropRegionOverlay();
    bool displayCropSourceForEditing(const QString& instanceId);
    QString cropSourceModuleIdForSelection();
    bool resolveCropInput(const QString& instanceId, QString* upstreamId, ImageData* output);
    ViewportWidget* viewportShowingModuleOutput(const QString& upstreamId) const;
    ViewportWidget* pickableViewportForCrop(QString* reason) const;
    bool cropPickValid() const;
    // 拟合模块（Plane3D 输出）驱动的 3D 叠加：通过 RunSnapshot::sceneItems 统一消费。
    void updateFitResultOverlay3D(const QMap<QString, QVariantMap>& snapshot);
    void updateFitResultOverlay3DFromSnapshot(const RunSnapshot& snapshot);
    RunSnapshot buildFallbackRunSnapshot(const Project* project, const QMap<QString, QVariantMap>& rawSnapshot) const;
    RunSnapshot resolvedLatestRunSnapshot() const;
    void clearMeasurementOverlays();

    // 统一选择入口 — 同步流程树、画布和检查器
    void selectModule(const QString& instanceId, bool revealInspector, bool force = false,
                      bool refreshInspector = true);

    // 流程中的插件实例
    QMap<QString, IModule*> m_flowModules;
#ifdef DEEPLUX_BUILD_TESTS
    QSet<IModule*> m_borrowedFlowModulesForTest;
    QHash<IModule*, QPointer<QObject>> m_flowModuleGuardsForTest;
#endif
    QMap<QString, int> m_measurementPickCursor;
    QMap<QString, int> m_measurementPickCount;
    QString m_activeMeasurementInputId;
    QString m_pendingMeasurementInputId;
    QString m_pendingMeasurementViewportId;
    struct MeasurementViewportSnapshot {
        QPointer<ViewportWidget> viewport;
        quint64 contentGeneration = 0;
    };
    QHash<QString, MeasurementViewportSnapshot> m_pendingMeasurementViewports;
    QString m_pendingMeasurementCycleSessionId;
    quint64 m_measurementPickContinuationGeneration = 0;
    QString m_pendingUserInputPauseModuleId;
    bool m_pendingStepAfterUserInput = false;

    // 快速测量（无需流程）
    bool m_quickMeasureActive = false;
    int m_quickMeasureType = 0;
    QList<QPointF> m_quickMeasurePoints;
    QList<Eigen::Vector3d> m_quickMeasurePoints3D;
    QAction* m_quickMeasureAction = nullptr;
    struct AgentQuickMeasurementRequest {
        QString requestId;
        QString status;
        QString reason;
        QString viewportId;
        QString dimension;
        QString measurementType;
        QString coordinateSystem;
        QStringList steps;
        QJsonArray pickedCoordinates;
        int completedSteps = 0;
        int measurementTypeIndex = -1;
        quintptr viewportIdentity = 0;
        quint64 projectRuntimeIdentity = 0;
        quint64 viewportContentGeneration = 0;
    };
    AgentQuickMeasurementRequest m_agentQuickMeasurement;
    QMetaObject::Connection m_agentQuickMeasureRoiConnection;
    QList<QMetaObject::Connection> m_guiQuickMeasureRoiConnections;

    // 流程画布（图形化节点编辑器）
    FlowCanvas* m_flowCanvas = nullptr;
    // 按执行计划维护画布布局（B2）
    FlowLayoutCoordinator* m_flowLayoutCoordinator = nullptr;

    // 主 Splitter 成员（提升自局部变量）
    QSplitter* m_mainSplitter = nullptr;
    QSplitter* m_rightSplitter = nullptr;
    QSplitter* m_rightTopSplitter = nullptr;
    QToolBar* m_mainToolbar = nullptr;
    TopArcDecoration* m_topArcDecoration = nullptr;

    // 聚焦模式：保存/恢复 splitter 尺寸
    QList<int> m_focusSavedMainSizes;
    QList<int> m_focusSavedRightTopSizes;
    QList<int> m_focusSavedRightSplitterSizes;

    // 右侧检查器面板
    QPointer<ModuleInspectorPanel> m_inspectorPanel;

    // 当前唯一选中的模块实例 ID
    QString m_selectedModuleId;

    // 测量叠加按模块身份绑定视口：模块实例 ID → 视口 ID（由 dataDisplayed 记录）。
    // 不使用"最近一次显示"的全局值，避免把叠加画到无关支路的视口。
    QHash<QString, QString> m_moduleViewportIds;
    // 反向归属：viewportId → 最近一次投递到该视口的来源模块（Phase 1 叠加资格判定用）。
    QHash<QString, QString> m_viewportSourceModules;
    QString m_displayingModuleId;     // 正在显示图像的模块（用于记录视口归属）
    QString m_displayRequestModuleId; // displayImage/renderDisplayFrame 的请求者（含双数据路径）
    // 每视口拟合叠加应用状态（Phase 1 多视口路由）：viewportId → 应用时的云范围。
    // 同视口范围变化时重算，相同帧的重触发不重复重建；无叠加的视口不保留条目。
    QHash<QString, std::optional<QRectF>> m_fitOverlayAppliedByViewport;
    bool m_displayingImage2D = false;

    // 模块输出所在视口 + 图像缓存键：框选会话用它定位并检查内容身份。
    struct ModuleViewportImage {
        QString viewportId;
        qint64 imageCacheKey = 0;
    };
    QHash<QString, ModuleViewportImage> m_moduleViewportImages;

    struct CropRegionPickSession {
        QString instanceId;
        QString upstreamId;
        QPointer<ViewportWidget> viewport;
        qint64 imageCacheKey = 0;
        const void* cloudData = nullptr;
        QList<QMetaObject::Connection> connections;
        QPointer<QShortcut> escapeShortcut;
        bool active() const {
            return !instanceId.isEmpty();
        }
    };
    CropRegionPickSession m_cropRegionPick;

    // 视图菜单动作
    QAction* m_viewToolPanelAction = nullptr;
    QAction* m_viewProcessPanelAction = nullptr;
    QAction* m_viewBottomPanelAction = nullptr;
    QAction* m_focusModeAction = nullptr;
    // 与 splitOptions 顺序一致：Single / Split2 / Split3 / Grid4。
    QAction* m_viewportLayoutActions[4] = {};
    QAction* m_viewportOverviewAction = nullptr;

    // 弹出独立窗口（Phase 4）：宿主窗口按 key（viewportId / "flowcanvas"）管理；
    // 画布弹出前记录原 Tab 序号与占位页，归位时原位恢复。
    QHash<QString, DetachableHostWindow*> m_detachHosts;
    QWidget* m_flowCanvasPlaceholder = nullptr;
    int m_flowCanvasTabIndex = -1;

    // Agent 菜单动作
    QAction* m_agentPermissionAction = nullptr;

    // 启动画面
    class SplashScreen* m_splashScreen = nullptr;
    QVector<QMetaObject::Connection> m_splashPluginConnections;
    QStringList m_failedPlugins;
    void showSplashScreen();
    void hideSplashScreen();
    void loadPluginsWithProgress();
    void loadAgentSettings();
    void updateAgentPermissionDisplay();

    class DataSourcePanel* m_dataSourcePanel = nullptr;
    QTabWidget* m_processTabWidget = nullptr;

    // 显示管理
    DisplayManager* m_displayManager = nullptr;
    // 后台执行（设计 §7.2）：唯一的大图刷新入口（50ms latest-wins 合并器）。
    ImageRefreshCoalescer* m_imageCoalescer = nullptr;
    // 最近一次经合并器渲染的帧（含 run 级 moduleDataSnapshot，供测量叠加只读消费）。
    DisplayFrame m_latestDisplayFrame;
    bool m_hasDisplayFrame = false;
    QPointer<SamAnnotatorDialog> m_samAnnotatorDialog;
    QPointer<SystemParamView> m_agentSystemSettingsDialog;
    QPointer<LoginDialog> m_agentLoginDialog;
    QPointer<AgentSettingsDialog> m_agentPreferencesDialog;
    QPointer<QMessageBox> m_agentAboutDialog;
    QPointer<KnowledgeBaseDialog> m_agentKnowledgeBaseDialog;
    QPointer<GlobalVarView> m_agentGlobalVarDialog;

    // 3D 渲染模式（视图菜单内）
    QAction* m_renderSeparator = nullptr;
    QAction* m_renderActions[6] = {};
    void updateRenderModeCombo();
    void updateRenderModeComboForData(const PointCloudData& pc);
    // 按视口里当前显示的点云同步渲染模式菜单；没有任何视口显示点云时全部隐藏。
    void updateRenderModeComboForViewports();
    static QStringList renderModeNames();
    void installViewportColorModeMenu(ViewportWidget* viewport);
    void onRenderModeChanged(int index);

    // 流程树控制器
    ProcessTreeController* m_processTreeController = nullptr;

    // 设计稿 v2.5 结构项：流程节点状态点/选中竖条、日志级别徽标（自绘委托）
    ProcessNodeDelegate* m_processNodeDelegate = nullptr;
    LogLevelBadgeDelegate* m_logLevelDelegate = nullptr;
    void refreshItemDelegateThemes();
    // 流程面板四态图例色点：全局 QSS 背景对该组 QLabel 不渲染，逐点写局部样式表
    void refreshLegendDots();

    // 设计稿 .runstate：工具栏右侧常驻运行状态胶囊（圆点 + 当前执行节点）
    QFrame* m_runStateChip = nullptr;
    QLabel* m_runStateDot = nullptr;
    QLabel* m_runStateText = nullptr;
    bool m_runStatePaused = false;
    // 上一次写进色点的颜色，用来避免每次刷新都重设样式（会触发子树 repolish）
    QString m_runStateDotColor;
    void updateRunStateChip();
    void refreshFlowSelectorBar();
    void onAddProjectFlow();
    void syncFlowCanvasModeLayout();
    void refreshInspectorInputSources(const QString& instanceId);
    void onInspectorInputSourceChanged(const QString& instanceId, const QString& toPortId, const QString& fromModuleId,
                                       const QString& fromPortId);
    bool m_flowCanvasExpanded = false;
    QString m_selectedRegionId;

    // ===== 阶段 5: 参数编辑撤销栈 =====
    // 仅服务手动 UI 编辑的撤销栈（不合并 Agent 自己的撤销栈）
    QUndoStack* m_paramUndoStack = nullptr;
    QPointer<Project> m_positionDragProject;
    QString m_positionDragInstanceId;
    int m_positionDragStartX = 0;
    int m_positionDragStartY = 0;
    quint64 m_positionDragGuiGeneration = 0;
    bool m_positionDragActive = false;
    // 参数修改后标记为脏的模块集合
    QSet<QString> m_dirtyModuleIds;

    // 参数菜单动作
    QAction* m_undoAction = nullptr;
    QAction* m_redoAction = nullptr;

    // 设置参数并推入撤销栈
    void pushParamCommand(const QString& instanceId, const QString& key, const QVariant& value);
    bool rejectBusyFlowEdit(const QString& action);
    void markModuleDirty(const QString& instanceId);

    // ===== 阶段 9: 自适应布局与状态保存 =====
    void saveSettings();
    void loadSettings();
    void updateToolPanelResponsiveVisibility();
    void adaptInspectorLayout();
    bool m_inspectorClosed = false;
    // 用户显式关闭工具面板的意图（×按钮/视图菜单/Agent 工具在 setVisible 前写入）。
    // 不得从 visibilityChanged 反推：窗口 hide/最小化传播的隐藏不是用户意图。
    bool m_toolPanelUserClosed = false;

signals:
    void structureEditFailed(const QString& error);

private:
    // ===== B3：流程树拖动、事务刷新与跨栈撤销失效 =====
    QString handleProcessTreeReorder(int sourceRow, int insertRow);
    void refreshAfterStructureTransaction(const FlowOrderPlan& plan, const QHash<QString, QPoint>& positions);
    void reportStructureEditError(const QString& error);
    void invalidateReorderCommands(StructureEditOrigin origin, Project* project);
    FlowOrderPlan currentStructurePlan() const;
    FlowGraphCatalog currentStructureCatalog() const;
    QStringList currentDisplayOrder() const;
    QHash<QString, QPoint> captureModulePositions() const;

    bool m_refreshingStructure = false;
    QString m_lastStructureError;
#ifdef DEEPLUX_BUILD_TESTS
    bool m_invalidateNextReorderForTest = false;
#endif
};

/**
 * @brief 线性链/顺序列表重排的撤销命令（B3.3）
 *
 * 首次提交只发生在 redo() 内（QUndoStack::push 会立即调用一次 redo）。
 * redo/undo 都通过 sessionToken + before/after 结构指纹校验；不匹配时
 * 只 setObsolete(true)，不修改工程，避免覆盖外部（Agent/System）结构编辑。
 */
class ReorderLinearChainCommand : public QUndoCommand {
public:
    ReorderLinearChainCommand(MainWindow* window, Project* project, const FlowGraphCandidate& before,
                              const FlowGraphCandidate& after, const QHash<QString, QPoint>& beforePositions,
                              const QHash<QString, QPoint>& afterPositions, const FlowOrderPlan& beforePlan,
                              const FlowOrderPlan& afterPlan, const QUuid& sessionToken,
                              const QString& beforeFingerprint, const QString& afterFingerprint,
                              bool* firstRedoCommitted, QUndoCommand* parent = nullptr);

    void redo() override;
    void undo() override;

    const QString& beforeFingerprint() const {
        return m_beforeFingerprint;
    }
    const QString& afterFingerprint() const {
        return m_afterFingerprint;
    }
    QUuid sessionToken() const {
        return m_sessionToken;
    }

private:
    bool applyCandidate(const FlowGraphCandidate& candidate, const QHash<QString, QPoint>& positions,
                        const FlowOrderPlan& plan, const QString& expectedFingerprint, QString* error);

    MainWindow* m_window = nullptr;
    QPointer<Project> m_project;
    FlowGraphCandidate m_before;
    FlowGraphCandidate m_after;
    QHash<QString, QPoint> m_beforePositions;
    QHash<QString, QPoint> m_afterPositions;
    FlowOrderPlan m_beforePlan;
    FlowOrderPlan m_afterPlan;
    QUuid m_sessionToken;
    QString m_beforeFingerprint;
    QString m_afterFingerprint;
    bool* m_firstRedoCommitted = nullptr;
    bool m_firstRedo = true;
};

} // namespace DeepLux
