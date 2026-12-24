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
#include <QImageReader>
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

void MainWindow::onViewportCreated(const QString& /*viewportId*/, ViewportWidget* viewport) {
    if (!viewport)
        return;
    installViewportColorModeMenu(viewport);
    // 视口也是一块区域面板，角部同样要圆（标题条与底部状态条都是面板色）。
    attachPanelCorner(viewport);
    refreshPanelCorners();
    const QString viewportId = viewport->viewportId();
    // 来源绑定入口（Phase 2）：菜单由当前工程模块/区域清单动态提供；
    // 选择后统一走 onViewportBindingRequested（更新绑定 + 持久化 + 立即重渲）。
    viewport->setSourceEntriesProvider([this]() { return currentViewportSourceEntries(); });
    connect(viewport, &ViewportWidget::bindingRequested, this, &MainWindow::onViewportBindingRequested);
    if (m_displayManager) {
        viewport->updateSourceBindingUi(m_displayManager->viewportBinding(viewportId));
    }
    // 临时单格放大（Phase 3）：按钮点击 → DisplayManager toggle；权威状态由 soloViewportChanged 回填。
    connect(viewport, &ViewportWidget::soloRequested, this, [this](const QString& id) {
        if (m_displayManager) {
            m_displayManager->toggleSoloViewport(id);
        }
    });
    if (m_displayManager) {
        viewport->setSoloButtonChecked(m_displayManager->soloViewportId() == viewportId);
    }
    // 弹出独立窗口/归位（Phase 4）：reparent 与宿主窗口生命周期由 MainWindow 管理。
    connect(viewport, &ViewportWidget::popOutToggled, this, &MainWindow::handleViewportPopOutToggled);
    viewport->setPoppedOut(m_displayManager && m_displayManager->isViewportPoppedOut(viewportId));
    connect(viewport, &ViewportWidget::contentGenerationChanged, this, [this, viewportId](quint64 generation) {
        if (m_pendingMeasurementInputId.isEmpty() ||
            (!m_pendingMeasurementViewportId.isEmpty() && m_pendingMeasurementViewportId != viewportId))
            return;
        const auto snapshot = m_pendingMeasurementViewports.constFind(viewportId);
        if (snapshot == m_pendingMeasurementViewports.cend() || snapshot->contentGeneration == generation)
            return;

        Logger::instance().warning(tr("等待测量输入期间视口内容已改变，已取消本轮运行"), "Measurement");
        onStop();
    });
    connect(viewport, &ViewportWidget::point2DSourceClicked, this,
            [this, viewportId](const QPointF& point, const QPointF& sourcePoint, const QString& sourceImageId,
                               bool sourceCoordinateAvailable) {
                if (m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input")) {
                    if (viewportId != m_agentQuickMeasurement.viewportId ||
                        m_agentQuickMeasurement.dimension != QLatin1String("2d"))
                        return;
                    QString reason;
                    if (!agentQuickMeasurementTargetStillValid(&reason)) {
                        cancelAgentQuickMeasurement(QStringLiteral("expired"), reason);
                        return;
                    }
                    QJsonObject picked{{QStringLiteral("imageLocal"), QJsonArray{point.x(), point.y()}},
                                       {QStringLiteral("coordinateFrame"), QStringLiteral("ImageLocalPixel")},
                                       {QStringLiteral("sourceCoordinateAvailable"), sourceCoordinateAvailable}};
                    if (sourceCoordinateAvailable) {
                        picked.insert(QStringLiteral("sourceImage"), sourceImageId);
                        if (ViewportWidget* viewport = m_displayManager->viewport(viewportId)) {
                            const QSize sourceSize = viewport->imageCoordinateProvenance().sourceSize;
                            picked.insert(QStringLiteral("sourceImageSize"),
                                          QJsonArray{sourceSize.width(), sourceSize.height()});
                        }
                        picked.insert(QStringLiteral("sourceImagePixel"), QJsonArray{sourcePoint.x(), sourcePoint.y()});
                    }
                    m_agentQuickMeasurement.pickedCoordinates.append(picked);
                    ++m_agentQuickMeasurement.completedSteps;
                    onPoint2DPicked(point);
                    if (m_agentQuickMeasurement.completedSteps >= m_agentQuickMeasurement.steps.size())
                        completeAgentQuickMeasurement();
                    return;
                }
                if (!bindMeasurementPickViewport(viewportId))
                    return;
                onPoint2DPicked(point);
            });
    connect(viewport, &ViewportWidget::point3DWorldClicked, this, [this, viewportId](double x, double y, double z) {
        if (m_agentQuickMeasurement.status != QLatin1String("awaiting_user_input")) {
            if (!bindMeasurementPickViewport(viewportId))
                return;
            handlePoint3DPicked(x, y, z);
            return;
        }
        if (viewportId != m_agentQuickMeasurement.viewportId ||
            m_agentQuickMeasurement.dimension != QLatin1String("3d"))
            return;
        QString reason;
        if (!agentQuickMeasurementTargetStillValid(&reason)) {
            cancelAgentQuickMeasurement(QStringLiteral("expired"), reason);
            return;
        }
        m_agentQuickMeasurement.pickedCoordinates.append(
            QJsonObject{{QStringLiteral("coordinateFrame"), QStringLiteral("World3D")},
                        {QStringLiteral("pointCloudWorld"), QJsonArray{x, y, z}}});
        ++m_agentQuickMeasurement.completedSteps;
        handlePoint3DPicked(x, y, z);
        if (m_agentQuickMeasurement.completedSteps >= m_agentQuickMeasurement.steps.size())
            completeAgentQuickMeasurement();
    });
    // 关闭按钮：清空视口内容（单视口时不销毁）
    disconnect(viewport, &ViewportWidget::viewportClosed, this, nullptr);
    connect(viewport, &ViewportWidget::viewportClosed, this, [this](const QString& id) { closeViewportById(id); });
    // 高: 视口及其子控件也需要事件过滤器，双击进入焦点模式
    viewport->installEventFilter(this);
    if (viewport->imageWidget())
        viewport->imageWidget()->installEventFilter(this);
    // 高: 延迟创建的 3D 控件也需要安装
    connect(viewport, &ViewportWidget::contentWidgetCreated, this, [this](QWidget* w) { w->installEventFilter(this); });
}

QJsonObject MainWindow::closeViewportById(const QString& viewportId) {
    auto error = [](const QString& message, const QString& code) {
        return QJsonObject{{QStringLiteral("error"), message},
                           {QStringLiteral("errorCode"), code},
                           {QStringLiteral("retryable"), false}};
    };
    if (!m_displayManager)
        return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

    ViewportWidget* target = m_displayManager->viewport(viewportId);
    if (!target)
        return error(QStringLiteral("Viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));

    // Resolve the lazy primary ID before deciding whether this viewport may be destroyed.
    ViewportWidget* primary = primaryDataSourceViewport();
    if (!primary)
        return error(QStringLiteral("Primary viewport is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

    m_dataSourceDisplay->forgetViewport(viewportId);

    const bool keepViewport = target == primary || m_displayManager->viewportCount() <= 1;
    if (keepViewport) {
        target->clearDisplay();
        target->setTitle(tr("主视图"));
        return {{QStringLiteral("status"), QStringLiteral("closed")},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("disposition"), QStringLiteral("cleared")},
                {QStringLiteral("destroyed"), false}};
    }

    m_displayManager->destroyViewport(viewportId);
    return {{QStringLiteral("status"), QStringLiteral("closed")},
            {QStringLiteral("viewportId"), viewportId},
            {QStringLiteral("disposition"), QStringLiteral("destroyed")},
            {QStringLiteral("destroyed"), true}};
}

void MainWindow::onDataSourceAdded(const DataSource& ds) {
    if (m_dataSourcePanel) {
        m_dataSourcePanel->addDataSource(ds);
    }
}

void MainWindow::onDataSourceRemoved(const QString& id) {
    if (m_dataSourcePanel) {
        m_dataSourcePanel->removeDataSource(id);
    }
    m_dataSourceDisplay->forgetSource(id);
    rebuildPrimaryDataSourceDisplay();
    RunEngine::instance().clearOutputs();
    m_dirtyModuleIds.clear();
}

void MainWindow::onDataSourceVisibilityChanged(const QString& dataSourceId, bool visible) {
    QString errorCode;
    if (!setDataSourceVisibilityById(dataSourceId, visible, &errorCode)) {
        Logger::instance().warning(tr("数据源可见性修改失败：%1 (%2)").arg(dataSourceId, errorCode), "Display");
        return;
    }

    Logger::instance().info(tr("数据源%1：%2").arg(visible ? tr("显示") : tr("隐藏"), dataSourceId), "Display");
}

void MainWindow::onDisplayDataSource(const QString& dataSourceId) {
    QString errorCode;
    if (!displayDataSourceById(dataSourceId, &errorCode))
        Logger::instance().warning(tr("数据源显示失败：%1 (%2)").arg(dataSourceId, errorCode), "Display");
}

bool MainWindow::displayDataSourceById(const QString& dataSourceId, QString* errorCode) {
    auto fail = [errorCode](const QString& code) {
        if (errorCode)
            *errorCode = code;
        return false;
    };
    if (dataSourceId.trimmed().isEmpty())
        return fail(QStringLiteral("INVALID_ARGUMENT"));

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return fail(QStringLiteral("NO_PROJECT"));

    std::optional<DataSource> target;
    int matches = 0;
    for (const DataSource& source : project->dataSources()) {
        if (source.id == dataSourceId) {
            ++matches;
            if (matches == 1)
                target = source;
        }
    }
    if (matches == 0)
        return fail(QStringLiteral("DATA_SOURCE_NOT_FOUND"));
    if (matches != 1)
        return fail(QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));
    if (!target->isValid())
        return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));
    if (m_dataSourceDisplay->isHidden(dataSourceId))
        return fail(QStringLiteral("DATA_SOURCE_HIDDEN"));

    if (!m_dataSourceDisplay->hasData(dataSourceId)) {
        const QFileInfo fileInfo(target->filePath);
        if (!fileInfo.exists() || !fileInfo.isFile())
            return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));

        if (target->isImage() && !QImageReader(target->filePath).canRead())
            return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));

        bool imported = false;
        if (target->isPointCloud())
            imported = importPointCloudFile(target->filePath, dataSourceId);
        else if (target->isImage())
            imported = importImageFile(target->filePath, dataSourceId);
        if (!imported || !m_dataSourceDisplay->hasData(dataSourceId))
            return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));
    }

    rebuildPrimaryDataSourceDisplay();
    if (!m_dataSourceDisplay->hasData(dataSourceId) || !primaryDataSourceViewport())
        return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));
    if (errorCode)
        errorCode->clear();
    return true;
}

bool MainWindow::setDataSourceVisibilityById(const QString& dataSourceId, bool visible, QString* errorCode) {
    auto fail = [errorCode](const QString& code) {
        if (errorCode)
            *errorCode = code;
        return false;
    };
    if (dataSourceId.trimmed().isEmpty())
        return fail(QStringLiteral("INVALID_ARGUMENT"));

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return fail(QStringLiteral("NO_PROJECT"));
    int matches = 0;
    for (const DataSource& source : project->dataSources())
        matches += source.id == dataSourceId ? 1 : 0;
    if (matches == 0)
        return fail(QStringLiteral("DATA_SOURCE_NOT_FOUND"));
    if (matches != 1)
        return fail(QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));

    if (!visible) {
        m_dataSourceDisplay->setHidden(dataSourceId, true);
        if (m_dataSourcePanel)
            m_dataSourcePanel->setDataSourceVisibility(dataSourceId, false);
        if (ViewportWidget* viewport =
                m_displayManager ? m_displayManager->viewport(m_dataSourceDisplay->viewportId(dataSourceId)) : nullptr)
            viewport->setVisible(false);
        rebuildPrimaryDataSourceDisplay();
    } else {
        const bool wasHidden = m_dataSourceDisplay->isHidden(dataSourceId);
        m_dataSourceDisplay->setHidden(dataSourceId, false);
        if (!m_dataSourceDisplay->hasData(dataSourceId)) {
            QString displayError;
            if (!displayDataSourceById(dataSourceId, &displayError)) {
                if (wasHidden)
                    m_dataSourceDisplay->setHidden(dataSourceId, true);
                if (ViewportWidget* viewport =
                        m_displayManager ? m_displayManager->viewport(m_dataSourceDisplay->viewportId(dataSourceId))
                                         : nullptr)
                    viewport->setVisible(!m_dataSourceDisplay->isHidden(dataSourceId));
                rebuildPrimaryDataSourceDisplay();
                return fail(displayError.isEmpty() ? QStringLiteral("DATA_SOURCE_LOAD_FAILED") : displayError);
            }
        }
        if (ViewportWidget* viewport =
                m_displayManager ? m_displayManager->viewport(m_dataSourceDisplay->viewportId(dataSourceId)) : nullptr)
            viewport->setVisible(true);
        if (m_dataSourcePanel)
            m_dataSourcePanel->setDataSourceVisibility(dataSourceId, true);
        rebuildPrimaryDataSourceDisplay();
    }

    if (errorCode)
        errorCode->clear();
    return true;
}

void MainWindow::onDisplayDataSourceInNewViewport(const QString& dataSourceId) {
    QString errorCode;
    if (!displayDataSourceInDedicatedViewportById(dataSourceId, &errorCode))
        Logger::instance().warning(tr("专用视口显示数据源失败：%1 (%2)").arg(dataSourceId, errorCode), "Display");
}

bool MainWindow::displayDataSourceInDedicatedViewportById(const QString& dataSourceId, QString* errorCode,
                                                          QString* viewportId, bool* created) {
    auto fail = [errorCode](const QString& code) {
        if (errorCode)
            *errorCode = code;
        return false;
    };
    if (dataSourceId.trimmed().isEmpty())
        return fail(QStringLiteral("INVALID_PARAM"));
    if (QThread::currentThread() != thread())
        return fail(QStringLiteral("THREAD_AFFINITY"));
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return fail(QStringLiteral("NO_PROJECT"));

    std::optional<DataSource> source;
    int matches = 0;
    for (const DataSource& candidate : project->dataSources()) {
        if (candidate.id == dataSourceId) {
            ++matches;
            if (matches == 1)
                source = candidate;
        }
    }
    if (matches == 0)
        return fail(QStringLiteral("DATA_SOURCE_NOT_FOUND"));
    if (matches != 1)
        return fail(QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));
    if (!source->isValid() || (!source->isImage() && !source->isPointCloud()))
        return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));
    if (m_dataSourceDisplay->isHidden(dataSourceId))
        return fail(QStringLiteral("DATA_SOURCE_HIDDEN"));

    if (!m_dataSourceDisplay->hasData(dataSourceId)) {
        bool loaded = false;
        if (source->isPointCloud())
            loaded = importPointCloudFile(source->filePath, dataSourceId, false);
        else
            loaded = importImageFile(source->filePath, dataSourceId, false);
        if (!loaded || !m_dataSourceDisplay->hasData(dataSourceId))
            return fail(QStringLiteral("DATA_SOURCE_LOAD_FAILED"));
    }

    QString id;
    bool didCreate = false;
    if (!m_dataSourceDisplay->displayInDedicatedViewport(dataSourceId, source->name, &id, &didCreate))
        return fail(QStringLiteral("GUI_UNAVAILABLE"));
    if (viewportId)
        *viewportId = id;
    if (created)
        *created = didCreate;
    if (errorCode)
        errorCode->clear();
    return true;
}

void MainWindow::onRemoveDataSource(const QString& dataSourceId) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return;
    project->removeDataSource(dataSourceId);
}

void MainWindow::onShowDataSourceInFolder(const QString& dataSourceId) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return;
    auto ds = project->findDataSource(dataSourceId);
    if (!ds || ds->filePath.isEmpty())
        return;
    openDesktopUrl(QUrl::fromLocalFile(QFileInfo(ds->filePath).absolutePath()));
}

bool MainWindow::openDesktopUrl(const QUrl& url) const {
    return QDesktopServices::openUrl(url);
}

void MainWindow::onCopyDataSourcePath(const QString& dataSourceId) {
    copyDataSourcePathById(dataSourceId);
}

QJsonObject MainWindow::copyDataSourcePathById(const QString& dataSourceId) {
    auto error = [](const QString& message, const QString& code) {
        return QJsonObject{{QStringLiteral("error"), message},
                           {QStringLiteral("errorCode"), code},
                           {QStringLiteral("retryable"), false}};
    };
    if (QThread::currentThread() != thread())
        return error(QStringLiteral("Clipboard update must run on the main window thread"),
                     QStringLiteral("THREAD_AFFINITY"));
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return error(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));
    if (dataSourceId.trimmed().isEmpty())
        return error(QStringLiteral("A non-empty data source ID is required"), QStringLiteral("INVALID_PARAM"));

    const QList<DataSource> sources = project->dataSources();
    const DataSource* match = nullptr;
    for (const DataSource& source : sources) {
        if (source.id != dataSourceId)
            continue;
        if (match)
            return error(QStringLiteral("Data source ID is ambiguous"), QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));
        match = &source;
    }
    if (!match)
        return error(QStringLiteral("Data source was not found"), QStringLiteral("DATA_SOURCE_NOT_FOUND"));
    if (match->filePath.isEmpty())
        return error(QStringLiteral("Data source has no file path"), QStringLiteral("DATA_SOURCE_PATH_UNAVAILABLE"));

    QClipboard* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return error(QStringLiteral("System clipboard is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
    clipboard->setText(match->filePath);
    return {{QStringLiteral("status"), QStringLiteral("copied")},
            {QStringLiteral("dataSourceId"), dataSourceId},
            {QStringLiteral("path"), match->filePath}};
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    // 只接受文件拖入
    if (event->mimeData()->hasUrls()) {
        QList<QUrl> urls = event->mimeData()->urls();
        if (!urls.isEmpty()) {
            QString filePath = urls.first().toLocalFile();
            QFileInfo fileInfo(filePath);
            QString ext = fileInfo.suffix().toLower();
            QStringList supportedExts = {"png", "jpg", "jpeg", "bmp", "tif", "tiff", "ply"};
            if (supportedExts.contains(ext)) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    event->ignore();
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QMimeData* mimeData = event->mimeData();
    if (mimeData->hasUrls()) {
        QList<QUrl> urls = mimeData->urls();
        if (!urls.isEmpty()) {
            QString filePath = urls.first().toLocalFile();
            if (importFile(filePath)) {
                Logger::instance().info(tr("拖放导入文件：%1").arg(QFileInfo(filePath).fileName()), "System");
            }
        }
    }
    event->acceptProposedAction();
}

// TIFF 大文件阈值与跳采样步长（避免 UI 卡顿）
static constexpr qint64 LARGE_TIFF_THRESHOLD = 100 * 1024 * 1024; // 100MB
static constexpr int TIFF_STEP_LARGE = 2;
static constexpr int TIFF_STEP_NORMAL = 1;

bool MainWindow::importFile(const QString& filePath) {
    if (filePath.isEmpty())
        return false;

    QFileInfo fileInfo(filePath);
    if (!fileInfo.exists()) {
        Logger::instance().error(tr("文件不存在：%1").arg(filePath), "System");
        return false;
    }

    const QString ext = fileInfo.suffix().toLower();
    if (ext != "ply" && ext != "tif" && ext != "tiff" && rejectBusyFlowEdit(tr("导入图像并配置流程")))
        return false;

    if (!ProjectManager::instance().hasProject()) {
        ProjectManager::instance().newProject();
        Logger::instance().info(tr("自动创建项目"), "System");
    }

    m_lastImportedImagePath = filePath;
    Logger::instance().info(QString("[importFile] %1 ext=%2").arg(fileInfo.fileName()).arg(ext), "3D");

    if (ext == "ply" || ext == "tif" || ext == "tiff") {
        Logger::instance().info("[importFile] → importPointCloudFile", "3D");
        return importPointCloudFile(filePath);
    }
    Logger::instance().info("[importFile] → importImageFile", "3D");
    return importImageFile(filePath);
}

bool MainWindow::importPointCloudFile(const QString& filePath, const QString& existingDataSourceId,
                                      bool rebuildPrimaryDisplay) {
    QFileInfo fileInfo(filePath);
    QString ext = fileInfo.suffix().toLower();
    Logger::instance().info(
        QString("[imp3D] file=%1 size=%2 ext=%3").arg(fileInfo.fileName()).arg(fileInfo.size()).arg(ext), "3D");
    PointCloudData pc;
    QString error;
    bool ok = false;
#ifdef DEEPLUX_HAS_OPENCV
    cv::Mat tiffMat;
#endif

    if (ext == "ply") {
        ok = PlyLoader::load(filePath, pc, error);
    } else if (ext == "tif" || ext == "tiff") {
        TiffLoader::Config cfg;
        cfg.step = (fileInfo.size() > LARGE_TIFF_THRESHOLD) ? TIFF_STEP_LARGE : TIFF_STEP_NORMAL;
#ifdef DEEPLUX_HAS_OPENCV
        tiffMat = cv::imread(filePath.toStdString(), cv::IMREAD_UNCHANGED);
        if (tiffMat.empty()) {
            error = QString("Cannot open TIFF file: %1").arg(filePath);
            ok = false;
        } else {
            ok = TiffLoader::fromMat(tiffMat, pc, error, cfg, filePath);
        }
#else
        ok = TiffLoader::load(filePath, pc, error, cfg);
#endif
    } else {
        Logger::instance().error(tr("不支持的点云格式：%1").arg(ext), "System");
        return false;
    }

    if (!ok) {
        QString reason = error.isEmpty() ? tr("未知错误") : error;
        Logger::instance().error(tr("3D 文件加载失败：%1 (%2)").arg(fileInfo.fileName()).arg(reason), "3D");
        return false;
    }

    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return false;
    }

    DataSource ds;
    if (!existingDataSourceId.isEmpty()) {
        const auto existing = project->findDataSource(existingDataSourceId);
        if (!existing) {
            return false;
        }
        ds = *existing;
    } else {
        for (const DataSource& source : project->dataSources()) {
            if (source.filePath == fileInfo.absoluteFilePath()) {
                ds = source;
                break;
            }
        }
        if (ds.id.isEmpty()) {
            ds.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            ds.name = fileInfo.fileName();
            ds.filePath = fileInfo.absoluteFilePath();
            ds.type = "pointcloud";
            ds.metadata["pointCount"] = static_cast<qint64>(pc.size());
            ds.metadata["fileSize"] = fileInfo.size();
            ds.importTime = QDateTime::currentMSecsSinceEpoch();
            project->addDataSource(ds);
        }
    }

    Logger::instance().info(QString("[imp3D] loaded %1 points").arg(pc.size()), "3D");

    size_t pointCount = pc.size();
    DisplayData data;
    data.variant() = std::move(pc);
    data.setTimestamp(QDateTime::currentMSecsSinceEpoch());
    data.setMetadata(QVariantMap{{"dataSourceId", ds.id}, {"dataSourceName", ds.name}});
    QImage previewImage;
    if (ext == "tif" || ext == "tiff") {
#ifdef DEEPLUX_HAS_OPENCV
        const cv::Mat& mat = tiffMat;
        Logger::instance().info(QString("[imp3D] tiffMat: empty=%1, type=%2, channels=%3")
                                    .arg(mat.empty() ? "true" : "false")
                                    .arg(mat.type())
                                    .arg(mat.channels()),
                                "3D");
        if (!mat.empty()) {
            if (mat.channels() == 1) {
                cv::Mat mat8u;
                if (mat.type() != CV_8U) {
                    cv::normalize(mat, mat8u, 0, 255, cv::NORM_MINMAX, CV_8U);
                } else {
                    mat8u = mat;
                }
                cv::Mat colored;
                cv::applyColorMap(mat8u, colored, cv::COLORMAP_JET);
                previewImage = QImage(colored.data, colored.cols, colored.rows, static_cast<int>(colored.step),
                                      QImage::Format_RGB888)
                                   .copy();
            } else {
                cv::Mat rgb;
                cv::cvtColor(mat, rgb, cv::COLOR_BGR2RGB);
                previewImage =
                    QImage(rgb.data, rgb.cols, rgb.rows, static_cast<int>(rgb.step), QImage::Format_RGB888).copy();
            }
        } else {
            Logger::instance().warning("[imp3D] cv::imread returned empty, falling back to 3D only", "3D");
        }
#endif
    }
    m_dataSourceDisplay->setData(ds.id, std::move(data), previewImage);
    if (rebuildPrimaryDisplay)
        rebuildPrimaryDataSourceDisplay();
    Logger::instance().info(tr("导入 3D 点云：%1 (%2 点)").arg(fileInfo.fileName()).arg(pointCount), "System");

    if (rebuildPrimaryDisplay && m_processTabWidget && m_dataSourcePanel) {
        m_processTabWidget->setCurrentWidget(m_dataSourcePanel);
    }

    return true;
}

bool MainWindow::importImageFile(const QString& filePath, const QString& existingDataSourceId,
                                 bool rebuildPrimaryDisplay) {
    Logger::instance().info(tr("导入图像：%1").arg(filePath), "System");

    if (existingDataSourceId.isEmpty() && rejectBusyFlowEdit(tr("导入图像并配置流程")))
        return false;

    QFileInfo fileInfo(filePath);
    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return false;
    }

    DataSource ds;
    if (!existingDataSourceId.isEmpty()) {
        const auto existing = project->findDataSource(existingDataSourceId);
        if (!existing) {
            return false;
        }
        ds = *existing;
    } else {
        for (const DataSource& source : project->dataSources()) {
            if (source.filePath == fileInfo.absoluteFilePath()) {
                ds = source;
                break;
            }
        }
        if (ds.id.isEmpty()) {
            ds.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            ds.name = fileInfo.fileName();
            ds.filePath = fileInfo.absoluteFilePath();
            ds.type = "image";
            ds.metadata["fileSize"] = fileInfo.size();
            ds.importTime = QDateTime::currentMSecsSinceEpoch();
            project->addDataSource(ds);
        }
    }

    const bool configuredGrabImage = existingDataSourceId.isEmpty() && autoConfigureGrabImage(filePath);

    QImage image(filePath);
    if (!image.isNull()) {
        DisplayData data;
        data.variant() = ImageData(image);
        data.setMetadata(QVariantMap{{"dataSourceId", ds.id}, {"dataSourceName", ds.name}});
        m_dataSourceDisplay->setData(ds.id, std::move(data));
        if (rebuildPrimaryDisplay && !configuredGrabImage)
            rebuildPrimaryDataSourceDisplay();
    }

    if (rebuildPrimaryDisplay && m_processTabWidget && m_dataSourcePanel) {
        m_processTabWidget->setCurrentWidget(m_dataSourcePanel);
    }

    return true;
}

QStringList MainWindow::renderModeNames() {
    // 下标与 IPointCloudRenderer::ColorMode 的枚举值一一对应。
    return {tr("统一色"), tr("RGB"), tr("高度"), tr("强度"), tr("法向"), tr("BlinnPhong")};
}

void MainWindow::installViewportColorModeMenu(ViewportWidget* viewport) {
    if (!viewport || !m_renderActions[0])
        return;
    auto* colorModeMenu = new QMenu(viewport);
    for (QAction* action : m_renderActions) {
        if (action)
            colorModeMenu->addAction(action);
    }
    viewport->setRenderModeMenu(colorModeMenu, renderModeNames());
}

void MainWindow::updateRenderModeComboForViewports() {
    // 渲染模式菜单的可见性只取决于「视口里现在显示的点云」：显示、切换、关闭视口都走这里，
    // 不再依赖每条显示路径各自记得去刷新菜单（曾经只有合并器一条路径会刷新，
    // 选中节点回显 2.5D 输出时「高度」等选项就一直不出现）。
    if (m_displayManager) {
        for (ViewportWidget* viewport : m_displayManager->allViewports()) {
            if (!viewport || !viewport->hasCachedPointCloud())
                continue;
            if (const PointCloudData* cloud = viewport->cachedPointCloud()) {
                updateRenderModeComboForData(*cloud);
                return;
            }
        }
    }
    updateRenderModeCombo();
}

void MainWindow::onRenderModeChanged(int index) {
    auto viewports = m_displayManager->allViewports();
    for (auto* vp : viewports) {
        if (vp)
            vp->setRenderMode(index);
    }
}

void MainWindow::updateRenderModeCombo() {
    if (m_renderSeparator) {
        m_renderSeparator->setVisible(false);
    }
    for (QAction* action : m_renderActions) {
        if (action) {
            action->setVisible(false);
        }
    }
}

void MainWindow::updateRenderModeComboForData(const PointCloudData& pc) {
    const bool supports[] = {
        true, pc.hasColors(), true, pc.intensities.size() == pc.size(), pc.hasNormals(), pc.hasNormals(),
    };

    if (m_renderSeparator) {
        m_renderSeparator->setVisible(true);
    }

    bool selectedModeSupported = false;
    for (int i = 0; i < 6; ++i) {
        QAction* action = m_renderActions[i];
        if (!action) {
            continue;
        }
        action->setVisible(supports[i]);
        action->setEnabled(supports[i]);
        selectedModeSupported = selectedModeSupported || (supports[i] && action->isChecked());
    }

    if (!selectedModeSupported) {
        m_renderActions[0]->setChecked(true);
        onRenderModeChanged(0);
    }
}

bool MainWindow::autoConfigureGrabImage(const QString& filePath) {
    // 查找流程中第一个 GrabImage 模块
    for (auto it = m_flowModules.begin(); it != m_flowModules.end(); ++it) {
        IModule* module = it.value();
        if (module && module->moduleId().contains("GrabImage", Qt::CaseInsensitive)) {
            module->setParam("filePath", filePath);
            module->setParam("grabSource", "Path");
            if (Project* project = ProjectManager::instance().currentProject()) {
                project->setModuleParam(it.key(), QStringLiteral("filePath"), filePath);
                project->setModuleParam(it.key(), QStringLiteral("grabSource"), QStringLiteral("Path"));
            } else {
                markModuleDirty(it.key());
            }
            m_modulesNeedSync = true;
            Logger::instance().info(tr("已自动配置 GrabImage 模块使用文件：%1").arg(filePath), "System");
            return true;
        }
    }
    return false;
}

void MainWindow::clearCentralDisplay() {
    if (m_displayManager) {
        m_displayManager->clearAll();
    }
    updateRenderModeCombo();
}

ViewportWidget* MainWindow::primaryDataSourceViewport() {
    return m_dataSourceDisplay ? m_dataSourceDisplay->primaryViewport() : nullptr;
}

void MainWindow::rebuildPrimaryDataSourceDisplay() {
    if (!m_dataSourceDisplay)
        return;
    m_dataSourceDisplay->rebuildPrimary(
        ProjectManager::instance().currentProject(), tr("主视图"), [this]() { updateRenderModeCombo(); },
        [this](const PointCloudData& cloud) { updateRenderModeComboForData(cloud); });
}

QString MainWindow::ensureDataSourceViewport(const QString& dataSourceId, const QString& title) {
    return m_dataSourceDisplay ? m_dataSourceDisplay->ensureViewport(dataSourceId, title) : QString();
}

void MainWindow::clearDataSourceViewports() {
    if (m_dataSourceDisplay)
        m_dataSourceDisplay->clearViewports(tr("主视图"), [this]() { updateRenderModeCombo(); });
}

} // namespace DeepLux
