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

void MainWindow::displayImage(const ImageData& image, const QString& label, const QString& moduleId, int delayMs) {
    Q_UNUSED(label);
    struct DisplayRequestScope {
        QString* slot;
        ~DisplayRequestScope() {
            slot->clear();
        }
    } requestScope{&m_displayRequestModuleId};
    m_displayRequestModuleId = moduleId;
    // 如果 ImageData 元数据中包含 PointCloudData，走 3D 显示路径（不参与 2D 测量叠加绑定）
    const auto cloud = MeasurementData::pointCloudRef(image, nullptr);
    if (cloud && !cloud->isEmpty()) {
        m_displayingModuleId.clear();
        m_displayingImage2D = false;
        DisplayData data;
        data.variant() = *cloud;
        data.setTimestamp(QDateTime::currentMSecsSinceEpoch());
        if (m_displayManager) {
            const QImage preview = image.toQImage();
            if (!preview.isNull())
                m_displayManager->displayDualData(preview, data, delayMs);
            else
                m_displayManager->displayData(data, delayMs);
            // delayMs > 0 时点云要到合并器渲染后才真正上屏，由 renderDisplayFrame 同步菜单。
            if (delayMs <= 0)
                updateRenderModeComboForViewports();
        }
        return;
    }
    // 设计 §7.4：移除额外的 toQImage() 空判断，避免与 DisplayManager 内部的转换重复。
    if (!image.isValid()) {
        m_displayingModuleId.clear();
        m_displayingImage2D = false;
        return;
    }
    m_displayingModuleId = moduleId;
    m_displayingImage2D = true;
    DisplayData data(image);
    if (m_displayManager) {
        m_displayManager->displayData(data, delayMs);
        if (delayMs <= 0)
            updateRenderModeComboForViewports();
    }
}

void MainWindow::onNewSolution() {
    if (!guiUserHasPermission(QStringLiteral("NewSolution"))) {
        showGuiPermissionDenied(this, tr("新建方案"));
        return;
    }
    if (rejectBusyFlowEdit(tr("切换工程")))
        return;
    qDebug() << "onNewSolution called";
    Logger::instance().info(tr("新建方案"), "System");
    TerminalBridge::instance().onGuiAction("create-project", "new_solution");
    // 阶段1 §3 + 复审2 R2：未保存工程切换保护（保存后继续含另存为兑现/放弃后继续/取消）
    ProjectManager::UnsavedPolicy policy;
    if (!prepareUnsavedSwitch(this, tr("新建方案"), &policy))
        return; // 取消另存为或保存失败：中止,当前工程保留
    QString errorCode, errorMessage;
    Project* proj = ProjectManager::instance().newProjectChecked(policy, &errorCode, &errorMessage);
    if (proj) {
        TerminalBridge::instance().onGuiAction("create-project-done", proj->name());
        QMessageBox::information(this, tr("新建方案"), tr("方案「%1」已创建").arg(proj->name()));
    } else if (errorCode == QLatin1String("SAVE_FAILED")) {
        // 保存失败不继续，原工程保留
        QMessageBox::critical(this, tr("新建方案"), errorMessage);
        Logger::instance().error(errorMessage, "System");
    }
    // PROJECT_UNSAVED = 用户取消，静默保留当前工程
}

void MainWindow::onSolutionList() {
    if (!guiUserHasPermission(QStringLiteral("SolutionList")) || !guiUserHasPermission(QStringLiteral("Open"))) {
        showGuiPermissionDenied(this, tr("方案列表"));
        return;
    }
    if (rejectBusyFlowEdit(tr("切换工程")))
        return;
    QStringList recent = ProjectManager::instance().recentProjects();
    if (recent.isEmpty()) {
        QMessageBox::information(this, tr("方案列表"), tr("没有最近的工程"));
        return;
    }

    QStringList items;
    for (const QString& path : recent) {
        items.append(QFileInfo(path).fileName() + " - " + path);
    }

    bool ok = false;
    const QString selected = QInputDialog::getItem(this, tr("方案列表"), tr("选择工程:"), items, 0, false, &ok);
    if (!ok || selected.isEmpty()) {
        return;
    }

    const int selectedIndex = items.indexOf(selected);
    if (selectedIndex < 0 || selectedIndex >= recent.size()) {
        return;
    }

    const QString path = recent.at(selectedIndex);
    TerminalBridge::instance().onGuiAction("open-project", path);
    // 阶段1 §3 + 复审2 R2：未保存工程切换保护（保存后继续含另存为兑现）
    ProjectManager::UnsavedPolicy policy;
    if (!prepareUnsavedSwitch(this, tr("方案列表"), &policy))
        return; // 取消另存为或保存失败：中止,当前工程保留
    QString errorCode, errorMessage;
    Project* project = ProjectManager::instance().openProjectChecked(path, policy, &errorCode, &errorMessage);
    if (!project) {
        if (errorCode == QLatin1String("SAVE_FAILED"))
            QMessageBox::critical(this, tr("方案列表"), errorMessage);
        else if (errorCode != QLatin1String("PROJECT_UNSAVED")) // 用户取消则静默
            QMessageBox::warning(this, tr("方案列表"), tr("无法打开工程：%1").arg(path));
        Logger::instance().error(tr("无法打开最近工程：%1（%2）").arg(path, errorMessage), "System");
        return;
    }

    TerminalBridge::instance().onGuiAction("open-project-done", path);
    Logger::instance().info(tr("打开最近工程：%1").arg(path), "System");
}

void MainWindow::onOpenProject() {
    if (!guiUserHasPermission(QStringLiteral("Open"))) {
        showGuiPermissionDenied(this, tr("打开工程"));
        return;
    }
    if (rejectBusyFlowEdit(tr("切换工程")))
        return;
    QString filePath = QFileDialog::getOpenFileName(this, tr("打开工程"), QString(), tr("工程文件 (*.dproj)"));
    onOpenProjectPath(filePath);
}

void MainWindow::onOpenProjectPath(const QString& filePath) {
    if (filePath.isEmpty())
        return;
    if (!guiUserHasPermission(QStringLiteral("Open"))) {
        showGuiPermissionDenied(this, tr("打开工程"));
        return;
    }
    if (rejectBusyFlowEdit(tr("切换工程")))
        return;

    TerminalBridge::instance().onGuiAction("open-project", filePath);
    // 阶段1 §3 + 复审2 R2：未保存工程切换保护;打开失败时原工程保留（先验证后替换）
    ProjectManager::UnsavedPolicy policy;
    if (!prepareUnsavedSwitch(this, tr("打开工程"), &policy))
        return; // 取消另存为或保存失败：中止,当前工程保留
    QString errorCode, errorMessage;
    if (!ProjectManager::instance().openProjectChecked(filePath, policy, &errorCode, &errorMessage) &&
        errorCode == QLatin1String("SAVE_FAILED")) {
        QMessageBox::critical(this, tr("打开工程"), errorMessage);
    }
}

void MainWindow::onSaveProject() {
    if (!guiUserHasPermission(QStringLiteral("Save"))) {
        showGuiPermissionDenied(this, tr("保存工程"));
        return;
    }
    if (!ProjectManager::instance().hasProject()) {
        QMessageBox::warning(this, tr("保存工程"), tr("没有打开的工程"));
        return;
    }

    QPointer<Project> proj = ProjectManager::instance().currentProject();
    if (!proj) {
        return;
    }

    QString filePath = proj->filePath();
    if (filePath.isEmpty()) {
        filePath = QFileDialog::getSaveFileName(this, tr("保存工程"), QString(), tr("工程文件 (*.dproj)"));
        if (filePath.isEmpty()) {
            return;
        }
        // 文件对话框嵌套事件循环返回后复检权限与工程一致性，防止悬空指针或跨工程误保存。
        if (!proj || ProjectManager::instance().currentProject() != proj.data()) {
            return;
        }
        if (!guiUserHasPermission(QStringLiteral("Save"))) {
            showGuiPermissionDenied(this, tr("保存工程"));
            return;
        }
        TerminalBridge::instance().onGuiAction("save-project", filePath);
        ProjectManager::instance().saveAsProject(filePath);
    } else {
        TerminalBridge::instance().onGuiAction("save-project", filePath);
        ProjectManager::instance().saveProject();
    }
    if (Project* current = ProjectManager::instance().currentProject()) {
        updateProjectContext(current);
    }
}

void MainWindow::onQuickMode() {
    if (!guiUserHasPermission(QStringLiteral("QuickMode"))) {
        showGuiPermissionDenied(this, tr("快捷模式"));
        return;
    }
    // 快速模式：直接运行当前流程
    executeFlowOnce();
}

void MainWindow::onQuickAnnotate() {
    // Fix P1-9: 选择最近有焦点的视口，回退到第一个有图像的视口
    ViewportWidget* targetVp = nullptr;
    ViewportWidget* fallbackVp = nullptr;
    for (ViewportWidget* vp : m_displayManager->allViewports()) {
        if (!vp || !vp->imageWidget() || !vp->imageWidget()->hasImage())
            continue;
        if (!fallbackVp)
            fallbackVp = vp;
        // 优先选择有焦点的或之前交互过的视口
        if (vp->hasFocus() || (vp->imageWidget() && vp->imageWidget()->hasFocus())) {
            targetVp = vp;
            break;
        }
    }
    if (!targetVp)
        targetVp = fallbackVp;

    if (!targetVp || !targetVp->imageWidget()) {
        Logger::instance().warning(tr("没有可用的视口图像，请先导入或采集图像"), "Annotation");
        return;
    }

    if (!m_samAnnotatorDialog) {
        m_samAnnotatorDialog = new SamAnnotatorDialog(this);
        m_samAnnotatorDialog->setAttribute(Qt::WA_DeleteOnClose);
        SamAnnotatorDialog* createdDialog = m_samAnnotatorDialog;
        connect(createdDialog, &QDialog::finished, this, [this, createdDialog](int) {
            if (m_samAnnotatorDialog == createdDialog)
                m_samAnnotatorDialog.clear();
        });
    }

    m_samAnnotatorDialog->applyTheme(m_isDarkTheme);
    // Fix 1: 不传全局 m_lastImportedImagePath，始终使用当前视口图像快照
    // 对话框会自动保存快照到临时文件供后端使用，避免处理旧文件
    m_samAnnotatorDialog->attachToImageWidget(targetVp->imageWidget(), QString());
    m_samAnnotatorDialog->show();
    m_samAnnotatorDialog->raise();
    m_samAnnotatorDialog->activateWindow();
}

void MainWindow::setUiRunningState(bool running, bool cycleMode) {
    m_isRunning = running;
    m_isCycleMode = running && cycleMode;
    if (running) {
        // 重新进入运行态即脱离暂停态，状态胶囊据此从「已暂停」切回「运行中」。
        m_runStatePaused = false;
    }
    if (!running) {
        updateBreakpointRunControls(false);
    }
    updateRunStateChip();
    updateRunButtonStates();
}

void MainWindow::setStepMode(bool enabled) {
    m_isStepMode = enabled;
    updateRunButtonStates();
}

void MainWindow::updateRunButtonStates() {
    auto setVisualState = [this](const QString& objectName, const QString& state) {
        QToolButton* button = findChild<QToolButton*>(objectName);
        if (!button || button->property("runState").toString() == state)
            return;
        button->setProperty("runState", state);
        button->style()->unpolish(button);
        button->style()->polish(button);
    };
    setVisualState(QStringLiteral("RunStepButton"),
                   (m_isRunning && m_isStepMode) ? QStringLiteral("active") : QStringLiteral("idle"));
    setVisualState(QStringLiteral("RunCycleButton"), m_isCycleMode ? QStringLiteral("active") : QStringLiteral("idle"));
}

void MainWindow::updateBreakpointRunControls(bool paused) {
    if (QAction* action = findChild<QAction*>(QStringLiteral("RunOnceAction"))) {
        action->setText(paused ? tr("继续") : tr("单次运行"));
        action->setToolTip(paused ? tr("继续执行") : tr("单次运行"));
    }
    if (QToolButton* button = findChild<QToolButton*>(QStringLiteral("FlowRunButton"))) {
        button->setText(paused ? tr("继续") : tr("运行"));
        button->setToolTip(paused ? tr("继续执行") : tr("运行流程"));
    }
}

void MainWindow::onRunOnce() {
    RunEngine& engine = RunEngine::instance();
    FlowExecutionService& service = FlowExecutionService::instance();
    if (engine.isPausedAtBreakpoint() || service.state() == FlowExecutionService::State::Paused) {
        const bool cycleMode = m_isCycleMode || service.currentJob() == FlowExecutionService::JobType::Cycle ||
                               engine.runMode() == RunMode::RunCycle;
        const QString permission = cycleMode ? QStringLiteral("RunCycle") : QStringLiteral("RunOnce");
        if (!guiUserHasPermission(permission)) {
            showGuiPermissionDenied(this, tr("继续运行"));
            return;
        }
        if (!m_pendingUserInputPauseModuleId.isEmpty()) {
            endCropRegionPick();
            m_pendingUserInputPauseModuleId.clear();
            m_pendingStepAfterUserInput = false;
        }
        updateBreakpointRunControls(false);
        if (service.isActive())
            service.continueRun();
        else
            engine.resume();
        return;
    }
    // 活跃运行时该按钮仍承担停止操作；安全停止不受启动权限门限制。
    if (m_isRunning) {
        onStop();
        return;
    }
    if (!guiUserHasPermission(QStringLiteral("RunOnce"))) {
        showGuiPermissionDenied(this, tr("单次运行"));
        return;
    }
    if (m_processTree->topLevelItemCount() == 0) {
        if (m_processTimeLabel) {
            m_processTimeLabel->setText(tr("总耗时：0 ms"));
        }
        Logger::instance().warning(tr("流程为空，无法运行"), "System");
        return;
    }
    ++m_measurementPickContinuationGeneration;
    setUiRunningState(true, false);
    Logger::instance().info(tr("运行一次"), "System");
    if (requestMeasurementInputForRun()) {
        return;
    }
    executeFlowOnce();
}

void MainWindow::onRunCycle() {
    RunEngine& engine = RunEngine::instance();
    FlowExecutionService& service = FlowExecutionService::instance();
    if (engine.isPausedAtBreakpoint() || service.state() == FlowExecutionService::State::Paused) {
        const bool cycleMode = m_isCycleMode || service.currentJob() == FlowExecutionService::JobType::Cycle ||
                               engine.runMode() == RunMode::RunCycle;
        const QString permission = cycleMode ? QStringLiteral("RunCycle") : QStringLiteral("RunOnce");
        if (!guiUserHasPermission(permission)) {
            showGuiPermissionDenied(this, tr("继续运行"));
            return;
        }
        if (!m_pendingUserInputPauseModuleId.isEmpty()) {
            endCropRegionPick();
            m_pendingUserInputPauseModuleId.clear();
            m_pendingStepAfterUserInput = false;
        }
        updateBreakpointRunControls(false);
        if (service.isActive())
            service.continueRun();
        else
            engine.resume();
        return;
    }
    if (!m_isRunning && !service.isActive()) {
        if (!guiUserHasPermission(QStringLiteral("RunCycle"))) {
            showGuiPermissionDenied(this, tr("循环运行"));
            return;
        }
        if (m_processTree->topLevelItemCount() == 0) {
            if (m_processTimeLabel) {
                m_processTimeLabel->setText(tr("总耗时：0 ms"));
            }
            Logger::instance().warning(tr("流程为空，无法循环运行"), "System");
            return;
        }
        ++m_measurementPickContinuationGeneration;
        setUiRunningState(true, true);
        Logger::instance().info(tr("循环运行"), "System");
        const bool waitingForMeasurementPick = requestMeasurementInputForRun();
        if (!syncModulesToRunEngine()) {
            m_pendingMeasurementInputId.clear();
            setUiRunningState(false, false);
            Logger::instance().warning(tr("流程同步失败，无法循环运行"), "System");
            return;
        }
        QString sessionId;
        if (waitingForMeasurementPick) {
            if (!RunEngine::instance().startCycle(&sessionId, 1, false, true, true)) {
                m_pendingMeasurementInputId.clear();
                setUiRunningState(false, false);
                return;
            }
            m_pendingMeasurementCycleSessionId = sessionId;
            return;
        }
        if (!startRunThroughService(true)) {
            setUiRunningState(false, false);
            return;
        }
    }
}

void MainWindow::onStepRun() {
    FlowExecutionService& service = FlowExecutionService::instance();
    // 后台执行（设计 §8.1）：单步异步后由 Service 拒绝非 Idle 的重入；
    // 快速连点只保持按钮状态，不排队第二次单步。
    if (m_isRunning || service.isActive()) {
        return;
    }
    if (!guiUserHasPermission(QStringLiteral("RunOnce"))) {
        showGuiPermissionDenied(this, tr("单步执行"));
        return;
    }
    if (m_processTree->topLevelItemCount() == 0) {
        if (m_processTimeLabel) {
            m_processTimeLabel->setText(tr("总耗时：0 ms"));
        }
        Logger::instance().warning(tr("流程为空，无法单步执行"), "System");
        return;
    }
    if (!syncModulesToRunEngine()) {
        Logger::instance().warning(tr("流程同步失败，无法单步执行"), "System");
        return;
    }

    QString inputModuleId;
    if (RunEngine::instance().nextStepModuleNeedsUserInput(&inputModuleId)) {
        m_pendingStepAfterUserInput = true;
        handleUserInputPauseHit(inputModuleId);
        return;
    }

    ++m_measurementPickContinuationGeneration;
    setUiRunningState(true, false);
    setStepMode(true);
    Logger::instance().info(tr("单步执行"), "System");
    if (!service.stepOnce()) {
        setUiRunningState(false, false);
        setStepMode(false);
        Logger::instance().warning(tr("单步请求被拒绝：后台已有 job"), "Run");
    }
}

void MainWindow::onStop() {
    m_pendingUserInputPauseModuleId.clear();
    m_pendingStepAfterUserInput = false;
    endCropRegionPick();
    ++m_measurementPickContinuationGeneration;
    if (m_displayManager) {
        for (ViewportWidget* viewport : m_displayManager->allViewports()) {
            if (viewport && viewport->imageWidget())
                viewport->imageWidget()->cancelPendingPointerInput();
        }
    }
    clearPendingMeasurementPick();
    setUiRunningState(false, false);
    setStepMode(false);
    // 后台执行（设计 §5.2/§8.1）：有 Service job 时走 job 级取消；否则回退引擎停止。
    FlowExecutionService& service = FlowExecutionService::instance();
    if (service.isActive()) {
        service.stop();
    } else {
        RunEngine::instance().stop();
    }
    Logger::instance().info(tr("停止"), "System");
}

bool MainWindow::startRunThroughService(bool cycleMode) {
    endCropRegionPick();
    if (!syncModulesToRunEngine()) {
        Logger::instance().warning(tr("流程同步失败，无法运行"), "Run");
        return false;
    }
    // 后台执行（设计 §7.1/§7.5）：UI 是显示消费者，窗口可见时开启帧捕获（最小化/不可见关闭）。
    updateDisplayCaptureForVisibility();
    RunEngine::instance().setInteractiveInputPauseEnabled(true);
    if (m_imageCoalescer) {
        m_imageCoalescer->clearPending();
    }
    FlowExecutionService& service = FlowExecutionService::instance();
    const bool started = cycleMode ? service.startCycle() : service.startSingle();
    if (!started) {
        Logger::instance().warning(tr("启动请求被拒绝：后台已有 job 或引擎忙"), "Run");
        return false;
    }
    return true;
}

void MainWindow::finishRunUi() {
    m_pendingUserInputPauseModuleId.clear();
    m_pendingStepAfterUserInput = false;
    // 设计 §7.3：job 停止后不再接受迟到帧；待渲染帧在 jobFinished 前已 flush，这里清空残留。
    if (m_imageCoalescer) {
        m_imageCoalescer->clearPending();
        m_imageCoalescer->clearExpectedIdentity();
    }
    setUiRunningState(false, false);
    setStepMode(false);
    updateBreakpointRunControls(false);
    if (!m_closeWhenRunFinishes && displayCropSourceForEditing(m_selectedModuleId))
        updateCropRegionOverlay();
    if (m_closeWhenRunFinishes) {
        // jobFinished 到达时 Service 已提交 Idle：此时重试关闭不会再次被 ignore。
        m_closeWhenRunFinishes = false;
        m_closeAwaitingServiceJob = false;
        close();
    }
}

void MainWindow::renderDisplayFrame(const DisplayFrame& frame) {
    // 设计 §7.2/§7.3：合并器是唯一的大图刷新入口；叠加只读帧内快照，禁止回读实时 moduleOutput。
    if (frame.runId != RunEngine::instance().lastRunId())
        return;
    const QString cropSourceId = cropSourceModuleIdForSelection();
    if (!cropSourceId.isEmpty() && frame.moduleId != cropSourceId)
        return;
    struct DisplayRequestScope {
        QString* slot;
        ~DisplayRequestScope() {
            slot->clear();
        }
    } requestScope{&m_displayRequestModuleId};
    m_displayRequestModuleId = frame.moduleId;
    m_latestDisplayFrame = frame;
    m_hasDisplayFrame = true;
    if (frame.hasSnapshot() && m_measurementResultsPanel) {
        m_measurementResultsPanel->setSnapshot(resolvedLatestRunSnapshot());
    }
    // 多视口绑定路由（Phase 1）：viewportCount>1 时按各视口 ViewportBinding 分别投递底图/底云，
    // PinnedNode 视口不被选择切换或其它模块的帧抢占；单视口沿用下方遗留路径（行为不变）。
    if (m_displayManager && m_displayManager->viewportCount() > 1) {
        if (frame.hasImage() && frame.hasSnapshot()) {
            renderDisplayFrameToBoundViewports(frame);
        } else if (frame.hasImage()) {
            // 中间帧：显式视口（preferredViewport）优先；"main" 落到第一个非固定视口。
            const QString targetViewport = midRoundFrameTargetViewport(frame);
            m_displayingModuleId = frame.moduleId;
            m_displayingImage2D = true;
            m_displayManager->displayImage(frame.image, targetViewport, /*preserveView=*/true,
                                           frame.coordinateProvenance);
        } else if (frame.hasSnapshot()) {
            // 仅快照帧（本轮无 2D 图像）：仍按绑定重解析底媒体，叠加在末尾统一刷新。
            renderDisplayFrameToBoundViewports(frame);
        }
        // 同步显示（delayMs=0），此刻视口内容已是这一帧。
        updateRenderModeComboForViewports();
        if (frame.hasSnapshot()) {
            updateMeasurementResultOnOverlay();
        } else {
            clearMeasurementOverlays();
        }
        return;
    }
    if (frame.hasImage() && m_displayManager) {
        m_displayingModuleId = frame.moduleId;
        m_displayingImage2D = true;
        bool displayedDualData = false;
        if (frame.hasSnapshot()) {
            const QVariant pointCloudValue =
                frame.moduleDataSnapshot.value(frame.moduleId).value(QString::fromLatin1(MeasurementKeys::PointCloud));
            const auto cloud = MeasurementData::pointCloudRef(pointCloudValue, nullptr);
            if (cloud && !cloud->isEmpty()) {
                DisplayData cloudData;
                cloudData.variant() = *cloud;
                m_displayManager->displayDualData(frame.image, cloudData, 0, /*preserveView=*/true);
                displayedDualData = true;
            }
        }
        if (displayedDualData) {
            if (frame.hasSnapshot())
                updateMeasurementResultOnOverlay();
            return;
        }
        // 后台/周期刷新保留用户缩放与 ROI（设计 §7.4）。
        m_displayManager->displayImage(frame.image, frame.viewportId, /*preserveView=*/true,
                                       frame.coordinateProvenance);
    }
    // 同步显示（delayMs=0），此刻视口内容已是这一帧：菜单的可见项与视口里实际显示的点云一致。
    updateRenderModeComboForViewports();
    if (frame.hasSnapshot()) {
        updateMeasurementResultOnOverlay();
    } else {
        // 中间帧无同轮快照：清除叠加，避免 A 帧图像搭配 B 轮结果（设计 §7.3）。
        clearMeasurementOverlays();
    }
}

// ---------------------------------------------------------------------------
// 多视口绑定路由（Phase 1）：轮末快照帧按 ViewportBinding 分视口投递底图/底云
// ---------------------------------------------------------------------------

void MainWindow::renderDisplayFrameToBoundViewports(const DisplayFrame& frame) {
    if (!m_displayManager) {
        return;
    }
    // 媒体表一次取出（互斥锁保护下的拷贝）；条目身份在 renderViewportBaseMedia 内校验。
    const QMap<QString, DisplayMediaEntry> media = RunEngine::instance().latestDisplayMedia();
    for (const QString& viewportId : m_displayManager->viewportOrder()) {
        ViewportWidget* viewport = m_displayManager->viewport(viewportId);
        if (!viewport || !viewport->isVisible()) {
            continue;
        }
        const ViewportBinding binding = m_displayManager->viewportBinding(viewportId);
        QString moduleId;
        QString regionId;
        if (!resolveViewportMediaSource(binding, frame, media, moduleId, regionId,
                                        /*allowExplicitViewportFrame=*/true)) {
            continue; // 无可解析来源：保持视口现有内容，不清屏
        }
        renderViewportBaseMedia(viewportId, moduleId, regionId, frame, media);
    }
}

bool MainWindow::resolveViewportMediaSource(const ViewportBinding& binding, const DisplayFrame& frame,
                                            const QMap<QString, DisplayMediaEntry>& media, QString& moduleId,
                                            QString& regionId, bool allowExplicitViewportFrame) const {
    moduleId.clear();
    regionId.clear();
    // 绑定里的区域 id 兼容 "region:rect_1" 写法（与端口 id 一致），统一剥前缀。
    const auto stripRegionPrefix = [](QString region) {
        return region.startsWith(QStringLiteral("region:")) ? region.section(QLatin1Char(':'), 1) : region;
    };
    switch (binding.sourceMode) {
    case ViewportSourceMode::PinnedNode:
        // 固定视口只响应对应节点/区域；切换主选择时不被抢占。
        moduleId = binding.pinnedNodeId;
        regionId = stripRegionPrefix(binding.pinnedRegionId);
        break;
    case ViewportSourceMode::FlowOverview: {
        // 全流程共享底图/底云：优先当前帧归属模块；否则取生产序最早的同轮媒体条目。
        if (!frame.moduleId.isEmpty()) {
            moduleId = frame.moduleId;
            break;
        }
        bool found = false;
        quint64 earliestFrameId = 0;
        for (auto it = media.constBegin(); it != media.constEnd(); ++it) {
            if (it.key().contains(QStringLiteral("::"))) {
                continue; // 区域条目不作共享底图
            }
            const DisplayMediaEntry& entry = it.value();
            if (!entry.matchesIdentity(frame.jobId, frame.runId) || !entry.hasImage()) {
                continue;
            }
            if (!found || entry.frameId < earliestFrameId) {
                found = true;
                earliestFrameId = entry.frameId;
                moduleId = it.key();
            }
        }
        break;
    }
    case ViewportSourceMode::FollowSelection:
    default:
        // Phase 1 × Phase 5 协同：轮末快照结算时，若本轮已有展示模块通过 preferredViewport()
        // 显式直投该视口（且有有效图像并匹配当前 (jobId, runId)），保留该直投画面，
        // 防止默认 FollowSelection 把其它选中模块覆写上去。
        if (allowExplicitViewportFrame && !binding.viewportId.isEmpty()) {
            const DisplayFrame explicitFrame = RunEngine::instance().latestDisplayFrame(binding.viewportId);
            if (explicitFrame.hasImage() && !explicitFrame.moduleId.isEmpty() &&
                explicitFrame.matchesIdentity(frame.jobId, frame.runId)) {
                moduleId = explicitFrame.moduleId;
                break;
            }
        }
        if (!m_selectedModuleId.isEmpty()) {
            moduleId = m_selectedModuleId;
            regionId = stripRegionPrefix(m_selectedRegionId);
        } else if (!frame.moduleId.isEmpty()) {
            moduleId = frame.moduleId; // 无选择：跟随当前帧（遗留语义）
        }
        break;
    }
    return !moduleId.isEmpty();
}

void MainWindow::renderViewportBaseMedia(const QString& viewportId, const QString& moduleId, const QString& regionId,
                                         const DisplayFrame& frame, const QMap<QString, DisplayMediaEntry>& media) {
    if (!m_displayManager) {
        return;
    }
    ViewportWidget* viewport = m_displayManager->viewport(viewportId);
    if (!viewport) {
        return;
    }
    // --- 底图：媒体表条目（身份校验：旧 job/旧轮条目丢弃）→ 当前帧图像（来源即帧归属模块时）---
    const auto findMedia = [&](const QString& key) -> const DisplayMediaEntry* {
        auto it = media.constFind(key);
        if (it == media.constEnd()) {
            return nullptr;
        }
        const DisplayMediaEntry& entry = it.value();
        if (!entry.matchesIdentity(frame.jobId, frame.runId) || !entry.hasImage()) {
            return nullptr;
        }
        return &it.value();
    };
    const DisplayMediaEntry* entry =
        regionId.isEmpty() ? nullptr : findMedia(RunEngine::displayMediaKey(moduleId, regionId));
    if (!entry) {
        entry = findMedia(RunEngine::displayMediaKey(moduleId));
    }
    QImage image;
    ImageCoordinateProvenance provenance;
    if (entry) {
        image = entry->media.toQImage();
        provenance = entry->coordinateProvenance;
    } else if (moduleId == frame.moduleId && frame.hasImage()) {
        image = frame.image;
        provenance = frame.coordinateProvenance;
    }
    // --- 底云：轮末快照的每模块 PointCloud → 区域/主输出图像附带的点云 ---
    QVariant cloudVariant;
    if (frame.hasSnapshot()) {
        cloudVariant = frame.moduleDataSnapshot.value(moduleId).value(QString::fromLatin1(MeasurementKeys::PointCloud));
    }
    const auto cloud = MeasurementData::pointCloudRef(cloudVariant, nullptr);
    const bool hasCloud = cloud && !cloud->isEmpty();
    // --- 投递：双数据/仅图像/仅点云三分支，全部显式路由到目标视口 ---
    if (!image.isNull() && hasCloud) {
        DisplayData cloudData;
        cloudData.variant() = *cloud;
        m_displayRequestModuleId = moduleId; // dataDisplayed 按请求者记录模块→视口归属
        m_displayingModuleId = moduleId;
        m_displayingImage2D = false;
        m_displayManager->displayDualDataToViewport(image, cloudData, viewportId, /*delayMs=*/0,
                                                    /*preserveView=*/true);
    } else if (!image.isNull()) {
        m_displayRequestModuleId = moduleId;
        m_displayingModuleId = moduleId;
        m_displayingImage2D = true;
        m_displayManager->displayImage(image, viewportId, /*preserveView=*/true, provenance);
    } else if (hasCloud) {
        DisplayData cloudData;
        cloudData.variant() = *cloud;
        m_displayRequestModuleId = moduleId;
        m_displayingModuleId.clear(); // 云视口无 2D 模块归属（与 displayImage 双数据分支一致）
        m_displayingImage2D = false;
        m_displayManager->displayToViewport(cloudData, viewportId, /*delayMs=*/0, /*preserveView=*/true);
    }
    // 来源既无图像也无点云：保持视口现有内容（空帧不清屏，等待下一次有效帧）。
}

QString MainWindow::midRoundFrameTargetViewport(const DisplayFrame& frame) const {
    if (!m_displayManager) {
        return frame.viewportId;
    }
    // 显式视口（展示模块 preferredViewport()）优先。
    if (!frame.viewportId.isEmpty() && frame.viewportId != QStringLiteral("main")) {
        return frame.viewportId;
    }
    // "main" 中间帧：落到第一个可见的非固定视口，不抢占 PinnedNode 视口内容。
    QString firstFallback;
    for (const QString& viewportId : m_displayManager->viewportOrder()) {
        ViewportWidget* viewport = m_displayManager->viewport(viewportId);
        if (!viewport || !viewport->isVisible()) {
            continue;
        }
        if (firstFallback.isEmpty()) {
            firstFallback = viewportId;
        }
        if (m_displayManager->viewportBinding(viewportId).sourceMode != ViewportSourceMode::PinnedNode) {
            return viewportId;
        }
    }
    // 全部被固定（或无可见视口）：回退第一个可见视口，保持遗留「总要有地方显示」语义。
    return firstFallback.isEmpty() ? QStringLiteral("main") : firstFallback;
}

void MainWindow::refreshSelectionBoundViewports(const QString& instanceId) {
    // 仅多视口有意义：单视口沿用遗留选择显示路径（IDisplayPort 门控）。
    if (!m_displayManager || m_displayManager->viewportCount() <= 1) {
        return;
    }
    // 归属请求者只在本次刷新内有效（RAII 清理，见 refreshViewportFromLatestFrame）。
    struct DisplayRequestScope {
        QString* slot;
        ~DisplayRequestScope() {
            slot->clear();
        }
    } requestScope{&m_displayRequestModuleId};
    // CropImage 框选编辑会话期间不介入（遗留路径负责源图与区域叠加）。
    if (displayCropSourceForEditing(instanceId)) {
        return;
    }
    // 无同轮快照帧：不刷新底媒体（避免旧图配新选择），叠加链由 selectModule 末尾统一处理。
    if (!m_hasDisplayFrame || !m_latestDisplayFrame.hasSnapshot()) {
        return;
    }
    const DisplayFrame frame = m_latestDisplayFrame;
    const QMap<QString, DisplayMediaEntry> media = RunEngine::instance().latestDisplayMedia();
    for (const QString& viewportId : m_displayManager->viewportOrder()) {
        ViewportWidget* viewport = m_displayManager->viewport(viewportId);
        if (!viewport || !viewport->isVisible()) {
            continue;
        }
        const ViewportBinding binding = m_displayManager->viewportBinding(viewportId);
        if (binding.sourceMode != ViewportSourceMode::FollowSelection) {
            continue; // 固定/概览视口不被选择切换抢占
        }
        QString moduleId;
        QString regionId;
        if (!resolveViewportMediaSource(binding, frame, media, moduleId, regionId)) {
            continue;
        }
        renderViewportBaseMedia(viewportId, moduleId, regionId, frame, media);
    }
    updateRenderModeComboForViewports();
}

// ---------------------------------------------------------------------------
// 来源绑定入口（Phase 2）：菜单选择 → 绑定更新 + 持久化 + 立即重渲
// ---------------------------------------------------------------------------

void MainWindow::onViewportBindingRequested(const QString& viewportId, const ViewportBinding& binding) {
    if (!m_displayManager || viewportId.isEmpty()) {
        return;
    }
    ViewportBinding normalized = binding;
    normalized.viewportId = viewportId;
    if (normalized.flowId.isEmpty()) {
        normalized.flowId = QStringLiteral("main");
    }
    // setViewportBinding 触发 viewportBindingChanged → syncViewportBindingUi（菜单勾选态 + 标签）。
    m_displayManager->setViewportBinding(normalized);
    if (Project* project = ProjectManager::instance().currentProject()) {
        project->setViewportBindings(m_displayManager->allViewportBindings());
    }
    // 立即从最近一次快照重渲染该视口（无需等待下次运行）。
    refreshViewportFromLatestFrame(viewportId);
}

void MainWindow::syncViewportBindingUi(const ViewportBinding& changed) {
    Q_UNUSED(changed);
    if (!m_displayManager) {
        return;
    }
    // 双向同步：第一视口的 FlowOverview ⇄ 「主视口多区域概览」菜单勾选态。
    const QStringList order = m_displayManager->viewportOrder();
    if (m_viewportOverviewAction && !order.isEmpty()) {
        const ViewportBinding primary = m_displayManager->viewportBinding(order.first());
        const bool checked = primary.sourceMode == ViewportSourceMode::FlowOverview;
        if (m_viewportOverviewAction->isChecked() != checked) {
            const QSignalBlocker blocker(m_viewportOverviewAction);
            m_viewportOverviewAction->setChecked(checked);
        }
    }
    // 刷新所有视口的来源按钮文案/勾选态。
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        if (viewport) {
            viewport->updateSourceBindingUi(m_displayManager->viewportBinding(viewport->viewportId()));
        }
    }
}

void MainWindow::refreshViewportFromLatestFrame(const QString& viewportId) {
    if (!m_displayManager) {
        return;
    }
    // 归属请求者只在本次刷新内有效（与 renderDisplayFrame 同一 RAII 约定），
    // 防止陈旧值污染后续 dataDisplayed 的模块→视口归属。
    struct DisplayRequestScope {
        QString* slot;
        ~DisplayRequestScope() {
            slot->clear();
        }
    } requestScope{&m_displayRequestModuleId};
    if (!m_hasDisplayFrame || !m_latestDisplayFrame.hasSnapshot()) {
        // 无同轮快照帧：底媒体不动，只走叠加链（无快照时表现为清除叠加）。
        updateMeasurementResultOnOverlay();
        return;
    }
    const DisplayFrame frame = m_latestDisplayFrame;
    const QMap<QString, DisplayMediaEntry> media = RunEngine::instance().latestDisplayMedia();
    const ViewportBinding binding = m_displayManager->viewportBinding(viewportId);
    QString moduleId;
    QString regionId;
    if (resolveViewportMediaSource(binding, frame, media, moduleId, regionId)) {
        renderViewportBaseMedia(viewportId, moduleId, regionId, frame, media);
    }
    // 叠加按各视口绑定重新解析（含本视口）；渲染模式菜单与视口内容同步。
    updateMeasurementResultOnOverlay();
    updateRenderModeComboForViewports();
}

QList<ViewportSourceEntry> MainWindow::currentViewportSourceEntries() const {
    QList<ViewportSourceEntry> entries;
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return entries;
    }
    for (const ModuleInstance& instance : project->modules()) {
        if (instance.id.isEmpty()) {
            continue;
        }
        ViewportSourceEntry entry;
        entry.nodeId = instance.id;
        entry.nodeLabel = instance.name;
        if (entry.nodeLabel.isEmpty()) {
            entry.nodeLabel = PluginManager::instance().pluginInfo(instance.moduleId).name;
        }
        if (entry.nodeLabel.isEmpty()) {
            entry.nodeLabel = instance.id;
        }
        // 多区域模块（CropImage 等）：regionSpecs 提供动态区域清单（id + label）。
        const QJsonArray specs = instance.params.value(QStringLiteral("regionSpecs")).toArray();
        for (const QJsonValue& specValue : specs) {
            const QJsonObject spec = specValue.toObject();
            const QString regionId = spec.value(QStringLiteral("id")).toString();
            if (regionId.isEmpty()) {
                continue;
            }
            entry.regions.append(qMakePair(regionId, spec.value(QStringLiteral("label")).toString()));
        }
        entries.append(std::move(entry));
    }
    return entries;
}

void MainWindow::updateDisplayCaptureForVisibility() {
    // 设计 §7.5：窗口不可见/最小化或没有显示消费者时关闭帧捕获，工作线程不做快照与合并调度。
    RunEngine::instance().setDisplayCaptureEnabled(isVisible() && !isMinimized());
}

void MainWindow::executeFlowOnce() {
    if (FlowExecutionService::instance().isActive())
        return;
    resetFlowRunPresentation();

    // 如果没有模块，直接返回
    if (m_processTreeController->topLevelItemCount() == 0) {
        if (m_processTimeLabel) {
            m_processTimeLabel->setText(tr("总耗时：0 ms"));
        }
        return;
    }

    // 通过后台服务执行，统一在启动入口同步工程。
    if (!startRunThroughService(false))
        setUiRunningState(false, false);
}

void MainWindow::resetFlowRunPresentation() {
    // 清空之前的执行时间和所有高亮
    m_moduleExecutionTimes.clear();
    m_flowTotalTime = 0;
    m_flowInput = ImageData();
    m_currentExecutingIndex = 0;

    // 清除选中状态和所有项目的高亮
    m_processTreeController->clearSelection();
    m_processTreeController->setCurrentItem(nullptr);
    for (int i = 0; i < m_processTreeController->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_processTreeController->topLevelItem(i);
        const QString instanceId = item->data(0, Qt::UserRole + 1).toString();
        if (m_dirtyModuleIds.contains(instanceId)) {
            setProcessItemStatus(item, QStringLiteral("dirty"), tr("待运行"));
        } else {
            clearExecutionHighlight(item);
            item->setText(1, QString());
        }
    }
    m_currentExecutingItem = nullptr;
}

} // namespace DeepLux
