#include "../ThemeManager.h"
#include "../bridge/TerminalBridge.h"
#include "../controllers/DataSourceDisplayController.h"
#include "../controllers/FlowLayoutCoordinator.h"
#include "../controllers/ProcessTreeController.h"
#include "../dialogs/AgentSettingsDialog.h"
#include "../dialogs/KnowledgeBaseDialog.h"
#include "../dialogs/LoginDialog.h"
#include "../dialogs/SamAnnotatorDialog.h"
#include "../display/3d/FitResultOverlay.h"
#include "../display/3d/Viewport3DContent.h"
#include "../display/DisplayManager.h"
#include "../display/ImageRefreshCoalescer.h"
#include "../panels/DataSourcePanel.h"
#include "../widgets/AgentActionLogWidget.h"
#include "../widgets/AgentChatPanel.h"
#include "../widgets/AppIconProvider.h"
#include "../widgets/FlowCanvas.h"
#include "../widgets/HImageWidget.h"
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
#include <QPolygonF>
#include <QPushButton>
#include <QRegularExpression>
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

bool isCropImageInstance(const ModuleInstance& instance) {
    if (instance.moduleId.compare(QLatin1String("CropImage"), Qt::CaseInsensitive) == 0)
        return true;
    return PluginManager::instance()
               .pluginInfo(instance.moduleId)
               .id.compare(QLatin1String("com.deeplux.plugin.cropimage"), Qt::CaseInsensitive) == 0;
}

QString measurementInputModeForConsumer(const QString& moduleId) {
    if (moduleId == QStringLiteral("com.deeplux.plugin.fitcircle")) {
        return QStringLiteral("point_set");
    }
    if (moduleId == QStringLiteral("com.deeplux.plugin.distancepp")) {
        return QStringLiteral("point_pair");
    }
    if (moduleId == QStringLiteral("com.deeplux.plugin.measuregap")) {
        return QStringLiteral("line_pair");
    }
    if (moduleId == QStringLiteral("com.deeplux.plugin.distancepl")) {
        return QStringLiteral("point_line");
    }
    if (moduleId == QStringLiteral("com.deeplux.plugin.linesdistance")) {
        return QStringLiteral("line_pair");
    }
    if (moduleId == QStringLiteral("com.deeplux.plugin.pointsurfacedistance")) {
        return QStringLiteral("point_plane");
    }
    return QString();
}

QString measurementInputModeText(const QString& mode) {
    if (mode == QStringLiteral("point_pair")) {
        return QStringLiteral("点1、点2");
    }
    if (mode == QStringLiteral("point_line")) {
        return QStringLiteral("点、线段两端点");
    }
    if (mode == QStringLiteral("line_pair")) {
        return QStringLiteral("线1两端点、线2两端点");
    }
    if (mode == QStringLiteral("point_plane")) {
        return QStringLiteral("点、平面三点");
    }
    if (mode == QStringLiteral("point_set")) {
        return QStringLiteral("圆周上的 3 个点");
    }
    return mode;
}

int measurementPickCountForMode(const QString& mode) {
    if (mode == QStringLiteral("point_pair")) {
        return 2;
    }
    if (mode == QStringLiteral("point_line") || mode == QStringLiteral("point_set")) {
        return 3;
    }
    if (mode == QStringLiteral("line_pair") || mode == QStringLiteral("point_plane")) {
        return 4;
    }
    return 0;
}

QJsonArray pointArray2D(const QPointF& point) {
    QJsonArray arr;
    arr.append(point.x());
    arr.append(point.y());
    return arr;
}

QJsonArray pointArray3D(double x, double y, double z) {
    QJsonArray arr;
    arr.append(x);
    arr.append(y);
    arr.append(z);
    return arr;
}

QString pointText2D(const QPointF& point) {
    return QString("%1,%2").arg(point.x(), 0, 'f', 2).arg(point.y(), 0, 'f', 2);
}

QString pointText3D(const Eigen::Vector3d& point) {
    return QString("%1,%2,%3").arg(point.x(), 0, 'f', 3).arg(point.y(), 0, 'f', 3).arg(point.z(), 0, 'f', 3);
}

QPointF pointFromArray2D(const QJsonArray& arr, int offset = 0) {
    return QPointF(arr.at(offset).toDouble(), arr.at(offset + 1).toDouble());
}

Eigen::Vector3d pointFromArray3D(const QJsonArray& arr, int offset = 0) {
    const double z = arr.size() > offset + 2 ? arr.at(offset + 2).toDouble() : 0.0;
    return Eigen::Vector3d(arr.at(offset).toDouble(), arr.at(offset + 1).toDouble(), z);
}

Eigen::Vector3d linePointFromArray3D(const QJsonArray& arr, int offset = 0) {
    return Eigen::Vector3d(arr.at(offset).toDouble(), arr.at(offset + 1).toDouble(), 0.0);
}

QJsonArray updatedLineArray(const QJsonArray& existing, const QPointF& point, bool firstPoint) {
    QJsonArray line = existing;
    while (line.size() < 4) {
        line.append(0.0);
    }

    const int offset = firstPoint ? 0 : 2;
    line[offset] = point.x();
    line[offset + 1] = point.y();
    return line;
}

QJsonArray updatedPlaneArray(const QJsonArray& existing, const QJsonArray& point, int planePointIndex) {
    QJsonArray plane = existing;
    while (plane.size() < 9) {
        plane.append(0.0);
    }

    const int offset = qBound(0, planePointIndex, 2) * 3;
    for (int i = 0; i < 3; ++i) {
        plane[offset + i] = point[i];
    }
    return plane;
}

} // namespace

QJsonObject MainWindow::quickMeasurementConfirmationSnapshot(const QJsonObject& params) const {
    const QString viewportId = params.value(QStringLiteral("viewportId")).toString();
    const QString dimension = params.value(QStringLiteral("dimension")).toString();
    const QString measurementType = params.value(QStringLiteral("measurementType")).toString();
    ViewportWidget* viewport = m_displayManager ? m_displayManager->viewport(viewportId) : nullptr;
    const bool is2D = dimension == QLatin1String("2d");
    const bool is3D = dimension == QLatin1String("3d");
    const bool typeValid =
        measurementType == QLatin1String("distance_2_points") || measurementType == QLatin1String("point_to_line") ||
        measurementType == QLatin1String("segment_gap") || measurementType == QLatin1String("angle_3_points") ||
        measurementType == QLatin1String("circle_3_points") || measurementType == QLatin1String("rectangle_area");
    const bool dimensionSupported = is2D || (is3D && measurementType != QLatin1String("rectangle_area"));
    const bool modeMatches =
        viewport &&
        ((is2D && viewport->displayMode() == ViewportWidget::DisplayMode::Auto2D && viewport->imageWidget() &&
          viewport->imageWidget()->hasImage()) ||
         (is3D && viewport->displayMode() == ViewportWidget::DisplayMode::Auto3D && viewport->hasCachedPointCloud()));
    Project* project = ProjectManager::instance().currentProject();
    return {{QStringLiteral("viewportId"), viewportId},
            {QStringLiteral("viewportIdentity"),
             viewport ? QString::number(reinterpret_cast<quintptr>(viewport)) : QString()},
            {QStringLiteral("viewportContentGeneration"),
             viewport ? QString::number(viewport->contentGeneration()) : QStringLiteral("missing")},
            {QStringLiteral("projectRuntimeIdentity"),
             project ? QString::number(project->runtimeIdentity()) : QStringLiteral("0")},
            {QStringLiteral("dimension"), dimension},
            {QStringLiteral("measurementType"), measurementType},
            {QStringLiteral("targetAvailable"),
             viewport && typeValid && dimensionSupported && modeMatches && !m_quickMeasureActive &&
                 m_agentQuickMeasurement.status != QLatin1String("awaiting_user_input")}};
}

bool MainWindow::agentQuickMeasurementTargetStillValid(QString* reason) const {
    auto invalidate = [reason](const QString& message) {
        if (reason)
            *reason = message;
        return false;
    };
    const AgentQuickMeasurementRequest& request = m_agentQuickMeasurement;
    if (request.status != QLatin1String("awaiting_user_input"))
        return invalidate(QStringLiteral("Measurement request is no longer waiting"));
    ViewportWidget* viewport = m_displayManager ? m_displayManager->viewport(request.viewportId) : nullptr;
    if (!viewport)
        return invalidate(QStringLiteral("Target viewport was closed"));
    if (reinterpret_cast<quintptr>(viewport) != request.viewportIdentity)
        return invalidate(QStringLiteral("Target viewport identity changed"));
    if (viewport->contentGeneration() != request.viewportContentGeneration)
        return invalidate(QStringLiteral("Target viewport content or display mode changed"));
    Project* project = ProjectManager::instance().currentProject();
    const quint64 currentProjectIdentity = project ? project->runtimeIdentity() : 0;
    if (currentProjectIdentity != request.projectRuntimeIdentity)
        return invalidate(QStringLiteral("The active project changed"));
    const bool compatible = request.dimension == QLatin1String("2d")
                                ? viewport->displayMode() == ViewportWidget::DisplayMode::Auto2D &&
                                      viewport->imageWidget() && viewport->imageWidget()->hasImage()
                                : request.dimension == QLatin1String("3d") &&
                                      viewport->displayMode() == ViewportWidget::DisplayMode::Auto3D &&
                                      viewport->hasCachedPointCloud();
    if (!compatible)
        return invalidate(QStringLiteral("Target viewport no longer has compatible measurement content"));
    return true;
}

QJsonObject MainWindow::currentAgentQuickMeasurementStatus() const {
    const AgentQuickMeasurementRequest& request = m_agentQuickMeasurement;
    if (request.requestId.isEmpty())
        return {{QStringLiteral("error"), QStringLiteral("No quick measurement request exists")},
                {QStringLiteral("errorCode"), QStringLiteral("QUICK_MEASURE_REQUEST_NOT_FOUND")},
                {QStringLiteral("retryable"), false}};
    if (request.status == QLatin1String("awaiting_user_input")) {
        QString reason;
        if (!agentQuickMeasurementTargetStillValid(&reason))
            const_cast<MainWindow*>(this)->cancelAgentQuickMeasurement(QStringLiteral("expired"), reason);
    }
    const AgentQuickMeasurementRequest& current = m_agentQuickMeasurement;
    const int remaining = qMax(0, current.steps.size() - current.completedSteps);
    QJsonArray steps;
    for (const QString& step : current.steps)
        steps.append(step);
    QJsonObject response{{QStringLiteral("requestId"), current.requestId},
                         {QStringLiteral("status"), current.status},
                         {QStringLiteral("viewportId"), current.viewportId},
                         {QStringLiteral("dimension"), current.dimension},
                         {QStringLiteral("measurementType"), current.measurementType},
                         {QStringLiteral("coordinateSystem"), current.coordinateSystem},
                         {QStringLiteral("pickedCoordinates"), current.pickedCoordinates},
                         {QStringLiteral("steps"), steps},
                         {QStringLiteral("completedSteps"), current.completedSteps},
                         {QStringLiteral("remainingSteps"), remaining}};
    if (!current.reason.isEmpty())
        response.insert(QStringLiteral("reason"), current.reason);
    if (current.status == QLatin1String("awaiting_user_input") && remaining > 0)
        response.insert(QStringLiteral("nextStep"), current.steps.at(current.completedSteps));
    return response;
}

void MainWindow::cancelAgentQuickMeasurement(const QString& status, const QString& reason) {
    if (m_agentQuickMeasurement.status != QLatin1String("awaiting_user_input"))
        return;
    QObject::disconnect(m_agentQuickMeasureRoiConnection);
    m_agentQuickMeasureRoiConnection = {};
    if (m_displayManager) {
        if (ViewportWidget* viewport = m_displayManager->viewport(m_agentQuickMeasurement.viewportId)) {
            viewport->setPickMode(false);
            viewport->unsetCursor();
            if (HImageWidget* image = viewport->imageWidget()) {
                image->cancelPendingPointerInput();
                if (m_agentQuickMeasurement.measurementTypeIndex == 5) {
                    image->setRoiMode(RoiType::None);
                    image->clearRois();
                }
                // A request that has not accepted a pick has not created a measurement overlay.
                // Preserve any result the user already had in this viewport.
                if (m_agentQuickMeasurement.completedSteps > 0)
                    image->clearMeasurementOverlay();
            }
            if (m_agentQuickMeasurement.completedSteps > 0) {
                if (Viewport3DContent* content = viewport->viewport3D()) {
                    content->clearMeasurementOverlay();
                    content->clearMeasurementInfoPanel();
                }
            }
        }
    }
    m_quickMeasureActive = false;
    m_quickMeasurePoints.clear();
    m_quickMeasurePoints3D.clear();
    if (m_quickMeasureAction)
        m_quickMeasureAction->setChecked(false);
    m_agentQuickMeasurement.status = status;
    m_agentQuickMeasurement.reason = reason;
}

void MainWindow::completeAgentQuickMeasurement() {
    if (m_agentQuickMeasurement.status != QLatin1String("awaiting_user_input"))
        return;
    QObject::disconnect(m_agentQuickMeasureRoiConnection);
    m_agentQuickMeasureRoiConnection = {};
    if (ViewportWidget* viewport = m_displayManager->viewport(m_agentQuickMeasurement.viewportId)) {
        viewport->setPickMode(false);
        viewport->unsetCursor();
        if (HImageWidget* image = viewport->imageWidget())
            image->setRoiMode(RoiType::None);
    }
    m_quickMeasureActive = false;
    if (m_quickMeasureAction)
        m_quickMeasureAction->setChecked(false);
    m_agentQuickMeasurement.status = QStringLiteral("completed");
    m_agentQuickMeasurement.reason.clear();
}

QJsonObject MainWindow::executeAgentQuickMeasurementAction(const QString& toolName, const QJsonObject& params) {
    auto error = [](const QString& message, const QString& code) {
        return QJsonObject{{QStringLiteral("error"), message},
                           {QStringLiteral("errorCode"), code},
                           {QStringLiteral("retryable"), false}};
    };
    if (QThread::currentThread() != thread())
        return error(QStringLiteral("Quick measurement GUI action must run on the owner thread"),
                     QStringLiteral("THREAD_AFFINITY"));
    if (toolName == QLatin1String("__quick_measurement_confirmation_snapshot"))
        return quickMeasurementConfirmationSnapshot(params);
    if (toolName == QLatin1String("__quick_measurement_owner_destroyed")) {
        cancelAgentQuickMeasurement(QStringLiteral("expired"), QStringLiteral("OWNER_DESTROYED"));
        return currentAgentQuickMeasurementStatus();
    }
    if (toolName == QLatin1String("list_viewports")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        auto presetToString = [](ViewportLayoutPreset preset) {
            switch (preset) {
            case ViewportLayoutPreset::Single:
                return QStringLiteral("single");
            case ViewportLayoutPreset::Split2:
                return QStringLiteral("split2");
            case ViewportLayoutPreset::Split3:
                return QStringLiteral("split3");
            case ViewportLayoutPreset::Grid4:
                return QStringLiteral("grid4");
            }
            return QStringLiteral("single");
        };
        auto sourceModeToString = [](ViewportSourceMode mode) {
            switch (mode) {
            case ViewportSourceMode::FollowSelection:
                return QStringLiteral("follow_selection");
            case ViewportSourceMode::PinnedNode:
                return QStringLiteral("pinned_node");
            case ViewportSourceMode::FlowOverview:
                return QStringLiteral("flow_overview");
            }
            return QStringLiteral("follow_selection");
        };
        const QString soloId = m_displayManager->soloViewportId();
        QJsonArray viewports;
        for (ViewportWidget* viewport : m_displayManager->allViewports()) {
            if (!viewport)
                continue;
            const bool hasImage =
                viewport->hasCachedImage() || (viewport->imageWidget() && viewport->imageWidget()->hasImage());
            const bool hasPointCloud = viewport->hasCachedPointCloud();
            const QString mode = viewport->displayMode() == ViewportWidget::DisplayMode::Auto2D ? QStringLiteral("2d")
                                                                                                : QStringLiteral("3d");
            const ViewportBinding binding = m_displayManager->viewportBinding(viewport->viewportId());
            const QJsonObject bindingJson{{QStringLiteral("mode"), sourceModeToString(binding.sourceMode)},
                                          {QStringLiteral("pinnedNodeId"), binding.pinnedNodeId},
                                          {QStringLiteral("pinnedRegionId"), binding.pinnedRegionId},
                                          {QStringLiteral("flowId"), binding.flowId}};
            viewports.append(QJsonObject{
                {QStringLiteral("viewportId"), viewport->viewportId()},
                {QStringLiteral("title"), viewport->title()},
                {QStringLiteral("visible"), viewport->isVisible()},
                {QStringLiteral("mode"), mode},
                {QStringLiteral("hasImage"), hasImage},
                {QStringLiteral("hasPointCloud"), hasPointCloud},
                {QStringLiteral("poppedOut"), m_displayManager->isViewportPoppedOut(viewport->viewportId())},
                {QStringLiteral("isSolo"), !soloId.isEmpty() && soloId == viewport->viewportId()},
                {QStringLiteral("binding"), bindingJson}});
        }
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("layoutPreset"), presetToString(m_displayManager->layoutPreset())},
                {QStringLiteral("soloViewportId"), soloId},
                {QStringLiteral("viewports"), viewports},
                {QStringLiteral("total"), viewports.size()}};
    }
    if (toolName == QLatin1String("get_quick_measurement_status")) {
        const QString requestId = params.value(QStringLiteral("requestId")).toString();
        if (requestId.isEmpty() || requestId != m_agentQuickMeasurement.requestId)
            return error(QStringLiteral("Unknown or replaced quick measurement request"),
                         QStringLiteral("QUICK_MEASURE_REQUEST_NOT_FOUND"));
        return currentAgentQuickMeasurementStatus();
    }
    if (toolName == QLatin1String("cancel_quick_measurement")) {
        const QString requestId = params.value(QStringLiteral("requestId")).toString();
        if (requestId.isEmpty() || requestId != m_agentQuickMeasurement.requestId)
            return error(QStringLiteral("Unknown or replaced quick measurement request"),
                         QStringLiteral("QUICK_MEASURE_REQUEST_NOT_FOUND"));
        const QJsonObject current = currentAgentQuickMeasurementStatus();
        if (current.value(QStringLiteral("status")) != QLatin1String("awaiting_user_input"))
            return current;
        cancelAgentQuickMeasurement(QStringLiteral("cancelled"), QStringLiteral("CANCELLED_BY_AGENT"));
        return currentAgentQuickMeasurementStatus();
    }
    if (toolName != QLatin1String("begin_quick_measurement"))
        return error(QStringLiteral("Unsupported quick measurement action"), QStringLiteral("UNKNOWN_TOOL"));
    if (m_quickMeasureActive || m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input"))
        return error(QStringLiteral("Another quick measurement is already active"),
                     QStringLiteral("QUICK_MEASURE_BUSY"));

    const QString viewportId = params.value(QStringLiteral("viewportId")).toString();
    const QString dimension = params.value(QStringLiteral("dimension")).toString();
    const QString measurementType = params.value(QStringLiteral("measurementType")).toString();
    const QMap<QString, int> typeIndices{
        {QStringLiteral("distance_2_points"), 0}, {QStringLiteral("point_to_line"), 1},
        {QStringLiteral("segment_gap"), 2},       {QStringLiteral("angle_3_points"), 3},
        {QStringLiteral("circle_3_points"), 4},   {QStringLiteral("rectangle_area"), 5}};
    if (viewportId.trimmed().isEmpty() || (dimension != QLatin1String("2d") && dimension != QLatin1String("3d")) ||
        !typeIndices.contains(measurementType))
        return error(QStringLiteral("viewportId, dimension, or measurementType is invalid"),
                     QStringLiteral("INVALID_PARAM"));
    if (dimension == QLatin1String("3d") && measurementType == QLatin1String("rectangle_area"))
        return error(QStringLiteral("Rectangle area quick measurement is only supported in 2D"),
                     QStringLiteral("UNSUPPORTED_MEASUREMENT_DIMENSION"));
    ViewportWidget* viewport = m_displayManager ? m_displayManager->viewport(viewportId) : nullptr;
    if (!viewport)
        return error(QStringLiteral("The exact viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));
    const QJsonObject snapshot = quickMeasurementConfirmationSnapshot(params);
    if (!snapshot.value(QStringLiteral("targetAvailable")).toBool())
        return error(QStringLiteral("The target viewport has no compatible visible measurement content"),
                     QStringLiteral("VIEWPORT_CONTENT_UNAVAILABLE"));

    QStringList steps;
    if (measurementType == QLatin1String("distance_2_points"))
        steps = QStringList{QStringLiteral("点击第一个端点"), QStringLiteral("点击第二个端点")};
    else if (measurementType == QLatin1String("point_to_line"))
        steps =
            QStringList{QStringLiteral("点击待测点"), QStringLiteral("点击直线起点"), QStringLiteral("点击直线终点")};
    else if (measurementType == QLatin1String("segment_gap"))
        steps = QStringList{QStringLiteral("点击第一条线段起点"), QStringLiteral("点击第一条线段终点"),
                            QStringLiteral("点击第二条线段起点"), QStringLiteral("点击第二条线段终点")};
    else if (measurementType == QLatin1String("angle_3_points"))
        steps = QStringList{QStringLiteral("点击角顶点"), QStringLiteral("点击第一条边上的点"),
                            QStringLiteral("点击第二条边上的点")};
    else if (measurementType == QLatin1String("circle_3_points"))
        steps = QStringList{QStringLiteral("点击圆周第一点"), QStringLiteral("点击圆周第二点"),
                            QStringLiteral("点击圆周第三点")};
    else
        steps = QStringList{QStringLiteral("在图像中拖拽矩形 ROI")};

    AgentQuickMeasurementRequest request;
    request.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    request.status = QStringLiteral("awaiting_user_input");
    request.viewportId = viewportId;
    request.dimension = dimension;
    request.measurementType = measurementType;
    request.coordinateSystem = dimension == QLatin1String("2d") ? QStringLiteral("image_pixels")
                                                                : QStringLiteral("point_cloud_world_coordinates");
    request.steps = steps;
    request.measurementTypeIndex = typeIndices.value(measurementType);
    request.viewportIdentity = reinterpret_cast<quintptr>(viewport);
    Project* project = ProjectManager::instance().currentProject();
    request.projectRuntimeIdentity = project ? project->runtimeIdentity() : 0;
    request.viewportContentGeneration = viewport->contentGeneration();
    m_agentQuickMeasurement = request;
    QObject::disconnect(m_agentQuickMeasureRoiConnection);
    m_agentQuickMeasureRoiConnection = {};
    m_quickMeasureActive = true;
    m_quickMeasureType = request.measurementTypeIndex;
    m_quickMeasurePoints.clear();
    m_quickMeasurePoints3D.clear();
    viewport->setPickMode(dimension == QLatin1String("3d"));
    viewport->setCursor(Qt::CrossCursor);
    if (dimension == QLatin1String("2d") && request.measurementTypeIndex == 5 && viewport->imageWidget()) {
        viewport->imageWidget()->clearRois();
        viewport->imageWidget()->setRoiMode(RoiType::Rectangle1);
        m_agentQuickMeasureRoiConnection =
            connect(viewport->imageWidget(), &HImageWidget::roiCreated, this, [this, viewportId](const RoiData& roi) {
                if (m_agentQuickMeasurement.status != QLatin1String("awaiting_user_input") ||
                    m_agentQuickMeasurement.viewportId != viewportId ||
                    m_agentQuickMeasurement.dimension != QLatin1String("2d") ||
                    m_agentQuickMeasurement.measurementTypeIndex != 5)
                    return;
                QString reason;
                if (!agentQuickMeasurementTargetStillValid(&reason)) {
                    cancelAgentQuickMeasurement(QStringLiteral("expired"), reason);
                    return;
                }
                const QPointF a(roi.x1, roi.y1);
                const QPointF b(roi.x2, roi.y2);
                const QPointF tl(qMin(a.x(), b.x()), qMin(a.y(), b.y()));
                const QPointF br(qMax(a.x(), b.x()), qMax(a.y(), b.y()));
                const QPointF topRight(br.x(), tl.y());
                const QPointF bl(tl.x(), br.y());
                QJsonArray pickedCorners;
                if (ViewportWidget* target = m_displayManager->viewport(viewportId)) {
                    const ImageCoordinateProvenance provenance = target->imageCoordinateProvenance();
                    for (const QPointF& corner : {tl, topRight, br, bl}) {
                        const auto sourcePoint = provenance.mapLocalToSource(corner);
                        QJsonObject picked{{QStringLiteral("imageLocal"), QJsonArray{corner.x(), corner.y()}},
                                           {QStringLiteral("coordinateFrame"), QStringLiteral("ImageLocalPixel")},
                                           {QStringLiteral("sourceCoordinateAvailable"), sourcePoint.has_value()}};
                        if (sourcePoint) {
                            picked.insert(QStringLiteral("sourceImage"), provenance.sourceImageId);
                            picked.insert(QStringLiteral("sourceImageSize"),
                                          QJsonArray{provenance.sourceSize.width(), provenance.sourceSize.height()});
                            picked.insert(QStringLiteral("sourceImagePixel"),
                                          QJsonArray{sourcePoint->x(), sourcePoint->y()});
                        }
                        pickedCorners.append(picked);
                    }
                }
                m_agentQuickMeasurement.pickedCoordinates = pickedCorners;
                const double width = std::abs(br.x() - tl.x());
                const double height = std::abs(br.y() - tl.y());
                const QString label =
                    tr("W=%1, H=%2, A=%3").arg(width, 0, 'f', 2).arg(height, 0, 'f', 2).arg(width * height, 0, 'f', 2);
                if (ViewportWidget* target = m_displayManager->viewport(viewportId)) {
                    if (HImageWidget* image = target->imageWidget()) {
                        image->clearRois();
                        image->setMeasurementOverlay({{tl, QStringLiteral("TL")}, {br, QStringLiteral("BR")}},
                                                     {{tl, topRight, QString()},
                                                      {topRight, br, QString()},
                                                      {br, bl, QString()},
                                                      {bl, tl, label}});
                    }
                }
                Logger::instance().info(tr("快速测量: 矩形 宽=%1, 高=%2, 面积=%3")
                                            .arg(width, 0, 'f', 3)
                                            .arg(height, 0, 'f', 3)
                                            .arg(width * height, 0, 'f', 3),
                                        "Measurement");
                m_agentQuickMeasurement.completedSteps = 1;
                completeAgentQuickMeasurement();
            });
    }
    if (m_quickMeasureAction)
        m_quickMeasureAction->setChecked(true);
    return currentAgentQuickMeasurementStatus();
}

IModule* MainWindow::measurementInputForPicking(QString& instanceId) {
    if (!m_pendingMeasurementInputId.isEmpty()) {
        IModule* pendingModule = m_flowModules.value(m_pendingMeasurementInputId, nullptr);
        if (pendingModule && pendingModule->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput")) {
            instanceId = m_pendingMeasurementInputId;
            return pendingModule;
        }
        m_pendingMeasurementInputId.clear();
    }

    QTreeWidgetItem* item = m_processTree ? m_processTree->currentItem() : nullptr;
    if (item && item->data(0, Qt::UserRole).toString() == QStringLiteral("flow_item")) {
        const QString selectedId = item->data(0, Qt::UserRole + 1).toString();
        IModule* selectedModule = m_flowModules.value(selectedId, nullptr);
        if (selectedModule && selectedModule->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput")) {
            m_activeMeasurementInputId = selectedId;
            instanceId = selectedId;
            return selectedModule;
        }
    }

    IModule* module = m_flowModules.value(m_activeMeasurementInputId, nullptr);
    if (module && module->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput")) {
        instanceId = m_activeMeasurementInputId;
        return module;
    }

    m_activeMeasurementInputId.clear();
    return nullptr;
}

bool MainWindow::requestMeasurementInputForRun() {
    if (!m_pendingMeasurementInputId.isEmpty()) {
        return true;
    }

    // 共享的「进入等待拾取」设置。早先这里在消费者分支递归调用本函数，
    // 而 ensureMeasurementInputForMode() 只写工程/流程树、不写 m_flowModules；
    // 首个循环只看 m_flowModules，于是新模块永远看不到，递归每次再造一个新模块 ——
    // 实测 1473 次「已为测量步骤创建交互输入」刷屏 28 秒后界面卡死。
    auto activateForPick = [this](const QString& instanceId, int requiredPickCount, QTreeWidgetItem* item,
                                  const QString& mode) {
        m_measurementPickCount[instanceId] = 0;
        m_measurementPickCursor[instanceId] = 0;
        m_pendingMeasurementViewportId.clear();
        m_pendingMeasurementViewports.clear();
        if (m_displayManager) {
            for (ViewportWidget* viewport : m_displayManager->allViewports()) {
                if (viewport) {
                    m_pendingMeasurementViewports.insert(
                        viewport->viewportId(), MeasurementViewportSnapshot{viewport, viewport->contentGeneration()});
                }
            }
        }
        m_activeMeasurementInputId = instanceId;
        m_pendingMeasurementInputId = instanceId;
        selectModule(instanceId, true, true);
        setProcessItemStatus(item, QStringLiteral("running"), QString());
        setProcessItemStageText(item, tr("等待拾取 %1/%2").arg(1).arg(requiredPickCount));
        Logger::instance().info(tr("流程等待测量输入：请在视图中拾取 %1").arg(measurementInputModeText(mode)),
                                "Measurement");
        return true;
    };

    bool hasMeasurementInput = false;
    for (int row = 0; row < m_processTreeController->topLevelItemCount(); ++row) {
        QTreeWidgetItem* item = m_processTreeController->topLevelItem(row);
        const QString instanceId = item ? item->data(0, Qt::UserRole + 1).toString() : QString();
        IModule* module = m_flowModules.value(instanceId, nullptr);
        // 新创建的测量输入只写进工程/流程树，引擎同步前 m_flowModules 里没有它。
        // 这里同时看工程里的 ModuleInstance，避免下一轮又把同一个消费者当成「没有输入」。
        QJsonObject params;
        if (module && module->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput")) {
            params = module->currentParams();
        } else {
            Project* project = ProjectManager::instance().currentProject();
            const ModuleInstance* projectModule = project ? project->findModule(instanceId) : nullptr;
            if (!projectModule || projectModule->moduleId != QStringLiteral("MeasurementInput")) {
                continue;
            }
            params = projectModule->params;
        }
        hasMeasurementInput = true;

        const QString mode = params["mode"].toString();
        const int requiredPickCount = measurementPickCountForMode(mode);
        if (requiredPickCount == 0) {
            continue;
        }

        const bool explicitlyAwaitingPick = params["awaitUserPick"].toBool(false);
        const bool legacyActiveInput = !params.contains("awaitUserPick") && instanceId == m_activeMeasurementInputId;
        if (!explicitlyAwaitingPick &&
            (!legacyActiveInput || m_measurementPickCount.value(instanceId, 0) >= requiredPickCount)) {
            continue;
        }

        return activateForPick(instanceId, requiredPickCount, item, mode);
    }

    if (!hasMeasurementInput) {
        for (int row = 0; row < m_processTreeController->topLevelItemCount(); ++row) {
            QTreeWidgetItem* item = m_processTreeController->topLevelItem(row);
            const QString consumerInstanceId = item ? item->data(0, Qt::UserRole + 1).toString() : QString();
            IModule* consumer = m_flowModules.value(consumerInstanceId, nullptr);
            const QString mode = consumer ? measurementInputModeForConsumer(consumer->moduleId()) : QString();
            if (mode.isEmpty()) {
                continue;
            }

            const QString createdId = ensureMeasurementInputForMode(mode, consumerInstanceId);
            if (!createdId.isEmpty()) {
                Logger::instance().info(tr("已为测量步骤创建交互输入，等待在视图中拾取"), "Measurement");
                // 直接激活刚创建的实例，不再递归调用本函数。流程树行必须是新实例自己的那一行：
                // item 是消费者行，把「等待拾取」写到它身上会让新插入的输入行停在「待运行」。
                QTreeWidgetItem* inputItem = m_processTreeController->instanceItem(createdId);
                return activateForPick(createdId, measurementPickCountForMode(mode), inputItem ? inputItem : item,
                                       mode);
            }
            break;
        }
    }

    return false;
}

bool MainWindow::bindMeasurementPickViewport(const QString& viewportId) {
    if (m_pendingMeasurementInputId.isEmpty())
        return true;

    const auto boundViewport = m_pendingMeasurementViewports.constFind(m_pendingMeasurementViewportId);
    if (!m_pendingMeasurementViewportId.isEmpty() &&
        (boundViewport == m_pendingMeasurementViewports.cend() || !boundViewport->viewport || !m_displayManager ||
         m_displayManager->viewport(m_pendingMeasurementViewportId) != boundViewport->viewport.data() ||
         boundViewport->viewport->contentGeneration() != boundViewport->contentGeneration)) {
        Logger::instance().warning(tr("等待测量输入期间视口内容已改变，已取消本轮运行"), "Measurement");
        onStop();
        return false;
    }

    const auto sourceViewport = m_pendingMeasurementViewports.constFind(viewportId);
    if (sourceViewport == m_pendingMeasurementViewports.cend()) {
        Logger::instance().warning(tr("该视口不属于当前测量输入等待上下文，已忽略采点"), "Measurement");
        return false;
    }
    if (!sourceViewport->viewport || !m_displayManager ||
        m_displayManager->viewport(viewportId) != sourceViewport->viewport.data() ||
        sourceViewport->viewport->contentGeneration() != sourceViewport->contentGeneration) {
        Logger::instance().warning(tr("等待测量输入期间视口内容已改变，已取消本轮运行"), "Measurement");
        onStop();
        return false;
    }
    if (!m_pendingMeasurementViewportId.isEmpty() && m_pendingMeasurementViewportId != viewportId) {
        Logger::instance().warning(tr("本轮测量输入已绑定到其他视口，已忽略该采点"), "Measurement");
        return false;
    }

    m_pendingMeasurementViewportId = viewportId;
    return true;
}

void MainWindow::clearPendingMeasurementPick() {
    const QString inputId =
        m_pendingMeasurementInputId.isEmpty() ? m_activeMeasurementInputId : m_pendingMeasurementInputId;
    if (!inputId.isEmpty()) {
        if (QTreeWidgetItem* item = m_processTreeController->instanceItem(inputId)) {
            clearExecutionHighlight(item);
            item->setText(1, QString());
        }
    }
    m_pendingMeasurementInputId.clear();
    m_pendingMeasurementViewportId.clear();
    m_pendingMeasurementViewports.clear();
    if (m_activeMeasurementInputId == inputId)
        m_activeMeasurementInputId.clear();
}

void MainWindow::finishMeasurementPick(const QString& instanceId, const QJsonObject& params, bool is3D) {
    const int count = m_measurementPickCount.value(instanceId, 0) + 1;
    m_measurementPickCount[instanceId] = count;
    if (is3D) {
        refreshMeasurementOverlay3D(params, count);
    } else {
        refreshMeasurementOverlay(params, count);
    }

    const int requiredPickCount = measurementPickCountForMode(params["mode"].toString());
    if (count < requiredPickCount) {
        if (instanceId == m_pendingMeasurementInputId) {
            if (QTreeWidgetItem* item = m_processTreeController->instanceItem(instanceId)) {
                setProcessItemStatus(item, QStringLiteral("running"), QString());
                setProcessItemStageText(item, tr("等待拾取 %1/%2").arg(count + 1).arg(requiredPickCount));
            }
        }
        return;
    }

    if (IModule* module = m_flowModules.value(instanceId, nullptr)) {
        module->setParam("awaitUserPick", false);
    }
    if (Project* project = ProjectManager::instance().currentProject()) {
        project->setModuleParam(instanceId, "awaitUserPick", false);
    }
    if (instanceId != m_pendingMeasurementInputId) {
        return;
    }

    m_pendingMeasurementInputId.clear();
    if (QTreeWidgetItem* item = m_processTreeController->instanceItem(instanceId)) {
        setProcessItemStatus(item, QStringLiteral("success"), tr("拾取完成"));
    }
    Logger::instance().info(tr("测量输入完成，继续运行流程"), "Measurement");
    Project* completedProject = ProjectManager::instance().currentProject();
    const quint64 completedProjectIdentity = completedProject ? completedProject->runtimeIdentity() : 0;
    const ModuleInstance* completedTarget = completedProject ? completedProject->findModule(instanceId) : nullptr;
    const quint64 completedTargetGeneration =
        completedProject ? completedProject->parameterInstanceGeneration(instanceId) : 0;
    const QJsonObject completedTargetSnapshot = completedTarget ? completedTarget->toJson() : QJsonObject{};
    const quint64 continuationGeneration = m_measurementPickContinuationGeneration;
    const QString continuationViewportId = m_pendingMeasurementViewportId;
    const auto viewportSnapshot = m_pendingMeasurementViewports.constFind(continuationViewportId);
    const QPointer<ViewportWidget> continuationViewport = viewportSnapshot == m_pendingMeasurementViewports.cend()
                                                              ? QPointer<ViewportWidget>()
                                                              : viewportSnapshot->viewport;
    const quint64 continuationViewportGeneration =
        viewportSnapshot == m_pendingMeasurementViewports.cend() ? 0 : viewportSnapshot->contentGeneration;
    QTimer::singleShot(
        0, this,
        [this, completedProjectIdentity, completedTargetGeneration, completedTargetSnapshot, continuationGeneration,
         continuationViewport, continuationViewportId, continuationViewportGeneration, instanceId]() {
            if (continuationGeneration != m_measurementPickContinuationGeneration) {
                return;
            }
            if (!m_isRunning) {
                return;
            }
            if (!continuationViewportId.isEmpty() &&
                (!continuationViewport || !m_displayManager ||
                 m_displayManager->viewport(continuationViewportId) != continuationViewport.data() ||
                 continuationViewport->contentGeneration() != continuationViewportGeneration)) {
                onStop();
                return;
            }
            Project* currentProject = ProjectManager::instance().currentProject();
            const ModuleInstance* currentTarget = currentProject ? currentProject->findModule(instanceId) : nullptr;
            if (!currentProject || currentProject->runtimeIdentity() != completedProjectIdentity || !currentTarget ||
                currentProject->parameterInstanceGeneration(instanceId) != completedTargetGeneration ||
                currentTarget->toJson() != completedTargetSnapshot) {
                onStop();
                return;
            }
            m_pendingMeasurementViewportId.clear();
            m_pendingMeasurementViewports.clear();
            if (requestMeasurementInputForRun()) {
                return;
            }
            if (m_isCycleMode && !m_pendingMeasurementCycleSessionId.isEmpty()) {
                const QString sessionId = m_pendingMeasurementCycleSessionId;
                m_pendingMeasurementCycleSessionId.clear();
                RunEngine& engine = RunEngine::instance();
                if (!engine.refreshCycleProjectSnapshot(sessionId, ProjectManager::instance().currentProject())) {
                    Logger::instance().warning(tr("测量拾取后无法刷新循环工程快照，已停止循环"), "Run");
                    engine.stop();
                    return;
                }
                engine.continueDeferredCycle(sessionId);
                return;
            }
            executeFlowOnce();
        });
}

void MainWindow::onPoint2DPicked(const QPointF& point) {
    // 快速测量模式
    if (m_quickMeasureActive) {
        m_quickMeasurePoints.append(point);

        // 构建当前已放置点的标签
        auto buildOverlay = [&](const QList<MeasurementOverlayPoint>& pts, const QList<MeasurementOverlayLine>& lines) {
            for (ViewportWidget* vp : m_displayManager->allViewports()) {
                if (m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input") && vp &&
                    vp->viewportId() != m_agentQuickMeasurement.viewportId)
                    continue;
                if (HImageWidget* iw = vp ? vp->imageWidget() : nullptr) {
                    if (iw->hasImage())
                        iw->setMeasurementOverlay(pts, lines);
                }
            }
        };

        auto ptLabel = [](int idx) { return QStringLiteral("P%1").arg(idx + 1); };

        // ---- 两点距离 (2 clicks) ----
        if (m_quickMeasureType == 0) {
            if (m_quickMeasurePoints.size() == 1) {
                buildOverlay({{m_quickMeasurePoints[0], ptLabel(0)}}, {});
            } else if (m_quickMeasurePoints.size() >= 2) {
                const QPointF& a = m_quickMeasurePoints[0];
                const QPointF& b = m_quickMeasurePoints[1];
                double dist = QLineF(a, b).length();
                QString label = tr("距离: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(tr("快速测量: %1 → %2 = %3").arg(pointText2D(a)).arg(pointText2D(b)).arg(label),
                                        "Measurement");
                buildOverlay({{a, QStringLiteral("P1")}, {b, QStringLiteral("P2")}}, {{a, b, label}});
                m_quickMeasurePoints.clear();
            }
        }
        // ---- 点到线距离 (3 clicks: point + 2 line endpoints) ----
        else if (m_quickMeasureType == 1) {
            int n = m_quickMeasurePoints.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint> pts;
                for (int i = 0; i < n; ++i)
                    pts.append({m_quickMeasurePoints[i], ptLabel(i)});
                buildOverlay(pts, {});
            } else {
                const QPointF& p = m_quickMeasurePoints[0];
                const QPointF& a = m_quickMeasurePoints[1];
                const QPointF& b = m_quickMeasurePoints[2];
                QPointF ab = b - a;
                QPointF ap = p - a;
                qreal t = QPointF::dotProduct(ap, ab) / QPointF::dotProduct(ab, ab);
                t = qBound(0.0, t, 1.0);
                QPointF foot = a + t * ab;
                double dist = QLineF(p, foot).length();
                QString label = tr("距离: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(tr("快速测量: 点到线 = %1").arg(label), "Measurement");
                buildOverlay({{p, QStringLiteral("P")}, {a, QStringLiteral("L1")}, {b, QStringLiteral("L2")}},
                             {{a, b, QString()}, {p, foot, label}});
                m_quickMeasurePoints.clear();
            }
        }
        // ---- 两线间距 (4 clicks: line1 endpoints + line2 endpoints) ----
        else if (m_quickMeasureType == 2) {
            int n = m_quickMeasurePoints.size();
            if (n < 4) {
                QList<MeasurementOverlayPoint> pts;
                QList<MeasurementOverlayLine> lines;
                for (int i = 0; i < n; ++i) {
                    QString lbl = (i < 2) ? QStringLiteral("L1-%1").arg(i + 1) : QStringLiteral("L2-%1").arg(i - 1);
                    pts.append({m_quickMeasurePoints[i], lbl});
                }
                if (n >= 2)
                    lines.append({m_quickMeasurePoints[0], m_quickMeasurePoints[1], QString()});
                if (n >= 4)
                    lines.append({m_quickMeasurePoints[2], m_quickMeasurePoints[3], QString()});
                buildOverlay(pts, lines);
            } else {
                QLineF l1(m_quickMeasurePoints[0], m_quickMeasurePoints[1]);
                QLineF l2(m_quickMeasurePoints[2], m_quickMeasurePoints[3]);
                double len1 = l1.length();
                double len2 = l2.length();
                const MeasurementSegmentDistance3D closest = MeasurementData::closestPointsBetweenSegments(
                    {l1.p1().x(), l1.p1().y(), 0.0}, {l1.p2().x(), l1.p2().y(), 0.0}, {l2.p1().x(), l2.p1().y(), 0.0},
                    {l2.p2().x(), l2.p2().y(), 0.0});
                const QPointF closestOnLine1(closest.pointOnFirst.x, closest.pointOnFirst.y);
                const QPointF closestOnLine2(closest.pointOnSecond.x, closest.pointOnSecond.y);
                double dist = closest.distance;
                QString label = tr("间距: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(tr("快速测量: 两线段最近距离=%1 (线1长度=%2, 线2长度=%3)")
                                            .arg(dist, 0, 'f', 3)
                                            .arg(len1, 0, 'f', 3)
                                            .arg(len2, 0, 'f', 3),
                                        "Measurement");
                buildOverlay({{l1.p1(), QStringLiteral("L1-1")},
                              {l1.p2(), QStringLiteral("L1-2")},
                              {l2.p1(), QStringLiteral("L2-1")},
                              {l2.p2(), QStringLiteral("L2-2")}},
                             {{l1.p1(), l1.p2(), tr("线1: %1").arg(len1, 0, 'f', 3)},
                              {l2.p1(), l2.p2(), tr("线2: %1").arg(len2, 0, 'f', 3)},
                              {closestOnLine1, closestOnLine2, label}});
                m_quickMeasurePoints.clear();
            }
        }
        // ---- 三点角度 (3 clicks: vertex P1 + P2 + P3 → angle at P1) ----
        else if (m_quickMeasureType == 3) {
            int n = m_quickMeasurePoints.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint> pts;
                for (int i = 0; i < n; ++i)
                    pts.append({m_quickMeasurePoints[i], ptLabel(i)});
                buildOverlay(pts, {});
            } else {
                const QPointF& v = m_quickMeasurePoints[0]; // vertex
                const QPointF& p2 = m_quickMeasurePoints[1];
                const QPointF& p3 = m_quickMeasurePoints[2];
                // Angle between v->p2 and v->p3
                QPointF d1 = p2 - v;
                QPointF d2 = p3 - v;
                double dot = QPointF::dotProduct(d1, d2);
                double cross = d1.x() * d2.y() - d1.y() * d2.x();
                double angleRad = atan2(std::abs(cross), dot);
                double angleDeg = angleRad * 180.0 / M_PI;
                QString label = tr("角度: %1°").arg(angleDeg, 0, 'f', 2);
                Logger::instance().info(tr("快速测量: 三点角度 = %1°").arg(angleDeg, 0, 'f', 2), "Measurement");
                buildOverlay({{v, QStringLiteral("V")}, {p2, QStringLiteral("P2")}, {p3, QStringLiteral("P3")}},
                             {{v, p2, QString()}, {v, p3, label}});
                m_quickMeasurePoints.clear();
            }
        }
        // ---- 三点拟合圆 (3 clicks → circle center, radius) ----
        else if (m_quickMeasureType == 4) {
            int n = m_quickMeasurePoints.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint> pts;
                for (int i = 0; i < n; ++i)
                    pts.append({m_quickMeasurePoints[i], ptLabel(i)});
                buildOverlay(pts, {});
            } else {
                const QPointF& p1 = m_quickMeasurePoints[0];
                const QPointF& p2 = m_quickMeasurePoints[1];
                const QPointF& p3 = m_quickMeasurePoints[2];
                // 三点定圆: 圆心 = 外接圆心
                double ax = p1.x(), ay = p1.y();
                double bx = p2.x(), by = p2.y();
                double cx = p3.x(), cy = p3.y();
                double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
                double ux, uy;
                if (std::abs(d) < 1e-10) {
                    // 共线，无法拟合圆
                    Logger::instance().warning(tr("三点共线，无法拟合圆"), "Measurement");
                    buildOverlay({{p1, QStringLiteral("P1")}, {p2, QStringLiteral("P2")}, {p3, QStringLiteral("P3")}},
                                 {});
                    m_quickMeasurePoints.clear();
                } else {
                    ux = ((ax * ax + ay * ay) * (by - cy) + (bx * bx + by * by) * (cy - ay) +
                          (cx * cx + cy * cy) * (ay - by)) /
                         d;
                    uy = ((ax * ax + ay * ay) * (cx - bx) + (bx * bx + by * by) * (ax - cx) +
                          (cx * cx + cy * cy) * (bx - ax)) /
                         d;
                    QPointF center(ux, uy);
                    double radius = QLineF(center, p1).length();
                    double circumference = 2.0 * M_PI * radius;
                    QString label = tr("R=%1, C=%2").arg(radius, 0, 'f', 2).arg(circumference, 0, 'f', 2);
                    Logger::instance().info(tr("快速测量: 拟合圆 半径=%1, 周长=%2, 圆心=(%3, %4)")
                                                .arg(radius, 0, 'f', 3)
                                                .arg(circumference, 0, 'f', 3)
                                                .arg(ux, 0, 'f', 1)
                                                .arg(uy, 0, 'f', 1),
                                            "Measurement");
                    // 用多段线近似圆
                    QList<MeasurementOverlayLine> circleLines;
                    const int segments = 64;
                    for (int i = 0; i < segments; ++i) {
                        double a1 = 2.0 * M_PI * i / segments;
                        double a2 = 2.0 * M_PI * (i + 1) / segments;
                        circleLines.append({{center.x() + radius * cos(a1), center.y() + radius * sin(a1)},
                                            {center.x() + radius * cos(a2), center.y() + radius * sin(a2)},
                                            (i == 0) ? label : QString()});
                    }
                    buildOverlay({{p1, QStringLiteral("P1")},
                                  {p2, QStringLiteral("P2")},
                                  {p3, QStringLiteral("P3")},
                                  {center, QStringLiteral("C")}},
                                 circleLines);
                    m_quickMeasurePoints.clear();
                }
            }
        }
        // type 5 (矩形面积) 不在此处理 — 使用 ROI 拖拽模式，见 onQuickMeasure
        return;
    }

    QString instanceId;
    IModule* mod = measurementInputForPicking(instanceId);
    if (!mod) {
        QGuiApplication::clipboard()->setText(pointText2D(point));
        Logger::instance().info(QString("2D pick: (%1, %2) — no active MeasurementInput")
                                    .arg(point.x(), 0, 'f', 2)
                                    .arg(point.y(), 0, 'f', 2),
                                "Picking");
        return;
    }
    if (RunEngine::instance().isBusy() && instanceId != m_pendingMeasurementInputId) {
        rejectBusyFlowEdit(tr("拾取测量输入"));
        return;
    }

    QJsonObject params = mod->currentParams();
    const QString mode = params["mode"].toString("point_pair");
    const int cursor = m_measurementPickCursor.value(instanceId, 0);
    Project* project = ProjectManager::instance().currentProject();

    const QJsonArray newPoint2D = pointArray2D(point);
    const QJsonArray newPoint3D = pointArray3D(point.x(), point.y(), 0.0);
    auto finishPick = [&]() { finishMeasurementPick(instanceId, mod->currentParams(), false); };

    if (mode == "point_set") {
        QJsonArray points = params["points"].toArray();
        points.append(newPoint2D);
        mod->setParam("points", points);
        if (project)
            project->setModuleParam(instanceId, "points", points);
        Logger::instance().info(QString("2D pick: point set p%1 set to (%2, %3)")
                                    .arg(points.size())
                                    .arg(point.x(), 0, 'f', 2)
                                    .arg(point.y(), 0, 'f', 2),
                                "Picking");
        m_measurementPickCursor[instanceId] = points.size();
        finishPick();
        return;
    }

    if (mode == "line_pair") {
        const int step = cursor % 4;
        const QString key = step < 2 ? QStringLiteral("line1") : QStringLiteral("line2");
        const bool firstPoint = (step % 2) == 0;
        QJsonArray line = updatedLineArray(params[key].toArray(), point, firstPoint);
        mod->setParam(key, line);
        if (project)
            project->setModuleParam(instanceId, key, line);
        Logger::instance().info(QString("2D pick: %1 p%2 set to (%3, %4)")
                                    .arg(key)
                                    .arg(firstPoint ? 1 : 2)
                                    .arg(point.x(), 0, 'f', 2)
                                    .arg(point.y(), 0, 'f', 2),
                                "Picking");
        mod->setParam("pick_coordinate_frame", QStringLiteral("ImageLocalPixel"));
        if (project)
            project->setModuleParam(instanceId, "pick_coordinate_frame", QStringLiteral("ImageLocalPixel"));
        m_measurementPickCursor[instanceId] = (step + 1) % 4;
        finishPick();
        return;
    }

    if (mode == "point_line") {
        const int step = cursor % 3;
        if (step == 0) {
            mod->setParam("point", newPoint2D);
            if (project)
                project->setModuleParam(instanceId, "point", newPoint2D);
            Logger::instance().info(
                QString("2D pick: point set to (%1, %2)").arg(point.x(), 0, 'f', 2).arg(point.y(), 0, 'f', 2),
                "Picking");
        } else {
            QJsonArray line = updatedLineArray(params["line"].toArray(), point, step == 1);
            mod->setParam("line", line);
            if (project)
                project->setModuleParam(instanceId, "line", line);
            Logger::instance().info(QString("2D pick: line p%1 set to (%2, %3)")
                                        .arg(step)
                                        .arg(point.x(), 0, 'f', 2)
                                        .arg(point.y(), 0, 'f', 2),
                                    "Picking");
        }
        mod->setParam("pick_coordinate_frame", QStringLiteral("ImageLocalPixel"));
        if (project)
            project->setModuleParam(instanceId, "pick_coordinate_frame", QStringLiteral("ImageLocalPixel"));
        m_measurementPickCursor[instanceId] = (step + 1) % 3;
        finishPick();
        return;
    }

    if (mode == "point_plane") {
        const int step = cursor % 4;
        if (step == 0) {
            mod->setParam("point", newPoint3D);
            if (project)
                project->setModuleParam(instanceId, "point", newPoint3D);
            Logger::instance().info(
                QString("2D pick: point set to (%1, %2, 0)").arg(point.x(), 0, 'f', 2).arg(point.y(), 0, 'f', 2),
                "Picking");
        } else {
            QJsonArray plane = updatedPlaneArray(params["plane"].toArray(), newPoint3D, step - 1);
            mod->setParam("plane", plane);
            if (project)
                project->setModuleParam(instanceId, "plane", plane);
            Logger::instance().info(QString("2D pick: plane p%1 set to (%2, %3, 0)")
                                        .arg(step)
                                        .arg(point.x(), 0, 'f', 2)
                                        .arg(point.y(), 0, 'f', 2),
                                    "Picking");
        }
        m_measurementPickCursor[instanceId] = (step + 1) % 4;
        finishPick();
        return;
    }

    const bool setFirst = (cursor % 2) == 0;
    if (setFirst) {
        mod->setParam("point1", newPoint2D);
        if (project)
            project->setModuleParam(instanceId, "point1", newPoint2D);
        Logger::instance().info(
            QString("2D pick: point1 set to (%1, %2)").arg(point.x(), 0, 'f', 2).arg(point.y(), 0, 'f', 2), "Picking");
    } else {
        mod->setParam("point2", newPoint2D);
        if (project)
            project->setModuleParam(instanceId, "point2", newPoint2D);
        Logger::instance().info(
            QString("2D pick: point2 set to (%1, %2)").arg(point.x(), 0, 'f', 2).arg(point.y(), 0, 'f', 2), "Picking");
    }
    m_measurementPickCursor[instanceId] = (cursor + 1) % 2;
    finishPick();
}

void MainWindow::refreshMeasurementOverlay(const QJsonObject& params, int visibleSteps) {
    if (!m_displayManager) {
        return;
    }

    QList<MeasurementOverlayPoint> points;
    QList<MeasurementOverlayLine> lines;
    const QString mode = params["mode"].toString("point_pair");

    auto addPoint = [&](const QJsonArray& arr, const QString& label, int minStep, int offset = 0) {
        if (visibleSteps < minStep || arr.size() < offset + 2) {
            return;
        }
        points.append(MeasurementOverlayPoint{pointFromArray2D(arr, offset), label});
    };

    auto addLine = [&](const QJsonArray& arr, const QString& label, int minStep) {
        if (visibleSteps < minStep || arr.size() < 4) {
            return;
        }
        lines.append(MeasurementOverlayLine{pointFromArray2D(arr, 0), pointFromArray2D(arr, 2), label});
    };

    if (mode == QStringLiteral("point_set")) {
        const QJsonArray pointSet = params["points"].toArray();
        for (int i = 0; i < pointSet.size() && i < visibleSteps; ++i) {
            addPoint(pointSet.at(i).toArray(), QStringLiteral("P%1").arg(i + 1), i + 1);
        }
    } else if (mode == QStringLiteral("point_line")) {
        const QJsonArray point = params["point"].toArray();
        const QJsonArray line = params["line"].toArray();
        addPoint(point, QStringLiteral("P"), 1);
        addPoint(line, QStringLiteral("L1"), 2, 0);
        addPoint(line, QStringLiteral("L2"), 3, 2);
        addLine(line, QStringLiteral("线段"), 3);
    } else if (mode == QStringLiteral("line_pair")) {
        const QJsonArray line1 = params["line1"].toArray();
        const QJsonArray line2 = params["line2"].toArray();
        addPoint(line1, QStringLiteral("L1-1"), 1, 0);
        addPoint(line1, QStringLiteral("L1-2"), 2, 2);
        addLine(line1, QStringLiteral("线1"), 2);
        addPoint(line2, QStringLiteral("L2-1"), 3, 0);
        addPoint(line2, QStringLiteral("L2-2"), 4, 2);
        addLine(line2, QStringLiteral("线2"), 4);
    } else if (mode == QStringLiteral("point_plane")) {
        const QJsonArray point = params["point"].toArray();
        const QJsonArray plane = params["plane"].toArray();
        addPoint(point, QStringLiteral("P"), 1);
        addPoint(plane, QStringLiteral("A"), 2, 0);
        addPoint(plane, QStringLiteral("B"), 3, 3);
        addPoint(plane, QStringLiteral("C"), 4, 6);
        if (visibleSteps >= 4 && plane.size() >= 9) {
            lines.append(MeasurementOverlayLine{pointFromArray2D(plane, 0), pointFromArray2D(plane, 3),
                                                QStringLiteral("平面边")});
            lines.append(MeasurementOverlayLine{pointFromArray2D(plane, 3), pointFromArray2D(plane, 6), QString()});
            lines.append(MeasurementOverlayLine{pointFromArray2D(plane, 6), pointFromArray2D(plane, 0), QString()});
        }
    } else {
        const QJsonArray point1 = params["point1"].toArray();
        const QJsonArray point2 = params["point2"].toArray();
        addPoint(point1, QStringLiteral("P1"), 1);
        addPoint(point2, QStringLiteral("P2"), 2);
        if (visibleSteps >= 2 && point1.size() >= 2 && point2.size() >= 2) {
            lines.append(
                MeasurementOverlayLine{pointFromArray2D(point1), pointFromArray2D(point2), QStringLiteral("P1-P2")});
        }
    }

    // 拾取阶段叠加画在正在拾取的图像上：仅当含图像的视口唯一（无歧义）时绘制，
    // 不使用"最近一次显示"的全局值，避免误画到无关视口。
    QList<HImageWidget*> imageWidgets;
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        if (viewport && viewport->imageWidget() && viewport->imageWidget()->hasImage())
            imageWidgets.append(viewport->imageWidget());
    }
    if (imageWidgets.size() == 1)
        imageWidgets.first()->setMeasurementOverlay(points, lines);
}

// ===== CropImage 检查器「在主视窗中框选」=====

bool MainWindow::resolveCropInput(const QString& instanceId, QString* upstreamId, ImageData* output) {
    if (upstreamId)
        upstreamId->clear();
    if (output)
        *output = ImageData();
    Project* project = ProjectManager::instance().currentProject();
    if (!project || instanceId.isEmpty())
        return false;
    QString fromId;
    for (const ModuleConnection& connection : project->connections()) {
        if (connection.toModuleId != instanceId ||
            connection.edgeType.compare(QLatin1String("control"), Qt::CaseInsensitive) == 0)
            continue;
        fromId = connection.fromModuleId;
        break;
    }
    if (fromId.isEmpty()) {
        // 无显式连线（按流程树顺序执行）时，向前查找最近产生有效图像输出的上游模块。
        const QList<ModuleInstance> modules = project->modules();
        int selfIndex = -1;
        for (int i = 0; i < modules.size(); ++i) {
            if (modules[i].id == instanceId) {
                selfIndex = i;
                break;
            }
        }
        for (int i = selfIndex - 1; i >= 0; --i) {
            if (RunEngine::instance().moduleOutput(modules[i].id).isValid()) {
                fromId = modules[i].id;
                break;
            }
        }
    }
    if (fromId.isEmpty())
        return false;
    ImageData candidate = RunEngine::instance().moduleOutput(fromId);
    if (!candidate.isValid())
        return false;
    if (upstreamId)
        *upstreamId = fromId;
    if (output)
        *output = std::move(candidate);
    return true;
}

bool MainWindow::displayCropSourceForEditing(const QString& instanceId) {
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(instanceId) : std::nullopt;
    if (!instance || !isCropImageInstance(*instance))
        return false;
    QString upstreamId;
    ImageData output;
    if (!resolveCropInput(instanceId, &upstreamId, &output))
        return false;
    displayImage(output, tr("裁剪输入 · %1").arg(upstreamId), upstreamId, 0);
    if (ViewportWidget* viewport = viewportShowingModuleOutput(upstreamId))
        viewport->setDisplayMode(ViewportWidget::DisplayMode::Auto2D);
    return true;
}

QString MainWindow::cropSourceModuleIdForSelection() {
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(m_selectedModuleId) : std::nullopt;
    if (!instance || !isCropImageInstance(*instance))
        return QString();
    QString upstreamId;
    return resolveCropInput(m_selectedModuleId, &upstreamId, nullptr) ? upstreamId : QString();
}

ViewportWidget* MainWindow::viewportShowingModuleOutput(const QString& upstreamId) const {
    if (!m_displayManager || upstreamId.isEmpty())
        return nullptr;
    const auto recorded = m_moduleViewportImages.constFind(upstreamId);
    const QString viewportId =
        recorded != m_moduleViewportImages.constEnd() ? recorded->viewportId : m_moduleViewportIds.value(upstreamId);
    if (viewportId.isEmpty())
        return nullptr;
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        if (viewport && viewport->viewportId() == viewportId)
            return viewport;
    }
    return nullptr;
}

bool MainWindow::cropPickValid() const {
    if (!m_cropRegionPick.active() || !m_cropRegionPick.viewport)
        return false;
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(m_cropRegionPick.instanceId) : std::nullopt;
    if (!instance || !isCropImageInstance(*instance))
        return false;
    const ViewportWidget::ContentIdentity identity = m_cropRegionPick.viewport->contentIdentity();
    return identity.imageCacheKey == m_cropRegionPick.imageCacheKey && identity.cloudData == m_cropRegionPick.cloudData;
}

bool MainWindow::isAwaitingUserInputPause(const QString& instanceId) const {
    if (instanceId.isEmpty() || m_pendingUserInputPauseModuleId != instanceId)
        return false;
    if (m_pendingStepAfterUserInput)
        return true;
    RunEngine& engine = RunEngine::instance();
    return engine.isPaused() && engine.pauseReason() == PauseReason::UserInput;
}

void MainWindow::handleUserInputPauseHit(const QString& moduleName) {
    m_pendingUserInputPauseModuleId = moduleName;
    m_currentExecutingName = moduleName;
    if (!m_pendingStepAfterUserInput) {
        m_runStatePaused = true;
        updateBreakpointRunControls(true);
        updateRunStateChip();
    }
    selectModule(moduleName, true, true);

    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(moduleName) : std::nullopt;
    const bool isCrop = instance && isCropImageInstance(*instance);

    if (QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(moduleName) : nullptr) {
        m_currentExecutingItem = item;
        setProcessItemStatus(item, QStringLiteral("paused"), isCrop ? tr("等待框选区域") : tr("等待用户输入"));
    }
    if (m_runStatusLabel) {
        m_runStatusLabel->setText(tr("等待用户输入：%1").arg(moduleName));
    }

    if (isCrop) {
        Logger::instance().info(tr("流程等待用户输入：%1 尚未设置裁剪区域，请在主视窗框选裁剪框").arg(moduleName),
                                "Run");
        beginCropRegionPick(moduleName, /*forPausedRun=*/true);
    } else {
        Logger::instance().info(tr("流程等待用户输入：%1 缺少必填参数，请配置后点击继续").arg(moduleName), "Run");
        statusBar()->showMessage(tr("流程已暂停：%1 需要用户输入，请在右侧检查器配置后点击「继续」").arg(moduleName),
                                 0);
    }
}

void MainWindow::onViewportInputRequested(const QString& instanceId, const QString& key) {
    if (key != QLatin1String("rectangles"))
        return;
    const bool forPausedRun = isAwaitingUserInputPause(instanceId);
    if (!forPausedRun && rejectBusyFlowEdit(tr("视窗框选裁剪区域")))
        return;
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(instanceId) : std::nullopt;
    if (!instance || !isCropImageInstance(*instance))
        return;
    if (m_cropRegionPick.active() && m_cropRegionPick.instanceId != instanceId)
        endCropRegionPick();
    if (m_selectedModuleId != instanceId)
        selectModule(instanceId, true);
    beginCropRegionPick(instanceId, forPausedRun);
}

ViewportWidget* MainWindow::pickableViewportForCrop(QString* reason) const {
    if (!m_displayManager) {
        if (reason)
            *reason = tr("显示管理器尚未就绪");
        return nullptr;
    }
    QString lastReason;
    for (ViewportWidget* candidate : m_displayManager->allViewports()) {
        if (!candidate || !candidate->hasCachedImage())
            continue;
        QString candidateReason;
        if (candidate->canStartRegionSelect(&candidateReason))
            return candidate;
        lastReason = candidateReason;
    }
    if (reason) {
        *reason = lastReason.isEmpty() ? tr("主视窗中没有可框选的图像，请先打开图像或运行流程") : lastReason;
    }
    return nullptr;
}

void MainWindow::beginCropRegionPick(const QString& instanceId, bool forPausedRun) {
    if (!forPausedRun && rejectBusyFlowEdit(tr("视窗框选裁剪区域")))
        return;
    endCropRegionPick();

    QString upstreamId;
    ImageData output;
    ViewportWidget* viewport = nullptr;
    if (resolveCropInput(instanceId, &upstreamId, &output)) {
        // 同步显示（delayMs=0）：dataDisplayed 里记录的缓存键必须对应当前内容。
        displayImage(output, tr("裁剪输入 · %1").arg(upstreamId), upstreamId, 0);
        viewport = viewportShowingModuleOutput(upstreamId);
    }
    if (!viewport) {
        // 没有上游输出（模块未接线/未运行）时，允许直接在当前已显示的图像上拾取。
        QString reason;
        viewport = pickableViewportForCrop(&reason);
        if (!viewport) {
            if (forPausedRun) {
                statusBar()->showMessage(
                    tr("流程已暂停：%1 尚未设置裁剪区域且暂无可框选图像，请在检查器添加矩形后点击「继续」")
                        .arg(instanceId),
                    0);
            } else {
                QMessageBox::information(this, tr("视窗框选"), reason);
            }
            return;
        }
        upstreamId.clear();
        statusBar()->showMessage(tr("未找到上游输出，使用当前视窗中的图像进行框选"), 4000);
    }
    viewport->setDisplayMode(ViewportWidget::DisplayMode::Auto2D);
    QString reason;
    if (!viewport->canStartRegionSelect(&reason)) {
        const QString msg = reason.isEmpty() ? tr("当前显示不支持框选") : reason;
        if (forPausedRun) {
            statusBar()->showMessage(tr("流程已暂停：%1（%2），请在检查器配置后点击「继续」").arg(instanceId, msg), 0);
        } else {
            QMessageBox::information(this, tr("视窗框选"), msg);
        }
        return;
    }
    viewport->setFocus();
    viewport->activateWindow();

    const ViewportWidget::ContentIdentity identity = viewport->contentIdentity();
    m_cropRegionPick.instanceId = instanceId;
    m_cropRegionPick.upstreamId = upstreamId;
    m_cropRegionPick.viewport = viewport;
    m_cropRegionPick.imageCacheKey = identity.imageCacheKey;
    m_cropRegionPick.cloudData = identity.cloudData;
    viewport->setRegionSelectMode(true);
    updateCropRegionOverlay();
    viewport->setCursor(Qt::CrossCursor);

    m_cropRegionPick.connections << connect(
        viewport, &ViewportWidget::regionSelected, this,
        [this](const QRectF& rect, bool isRasterBounds) { handleCropRegionSelected(rect, isRasterBounds); });
    m_cropRegionPick.connections << connect(
        viewport, &ViewportWidget::regionEdited, this,
        [this](int index, const QPolygonF& polygon) { handleCropRegionEdited(index, polygon); });
    m_cropRegionPick.connections << connect(viewport, &ViewportWidget::regionSelectionEmpty, this, [this]() {
        if (cropPickValid())
            statusBar()->showMessage(tr("框选范围内没有栅格点，请换一个区域"), 3000);
    });
    m_cropRegionPick.connections << connect(viewport, &ViewportWidget::contentGenerationChanged, this, [this](quint64) {
        if (!cropPickValid())
            endCropRegionPick(tr("显示内容已变化，视窗框选已结束"));
    });
    m_cropRegionPick.connections << connect(viewport, &QObject::destroyed, this, [this]() { endCropRegionPick(); });

    auto* escapeShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), viewport);
    escapeShortcut->setContext(Qt::WindowShortcut);
    m_cropRegionPick.escapeShortcut = escapeShortcut;
    m_cropRegionPick.connections << connect(escapeShortcut, &QShortcut::activated, this,
                                            [this]() { endCropRegionPick(tr("已结束视窗框选")); });

    statusBar()->showMessage(forPausedRun
                                 ? tr("流程已暂停等待输入：请在主视窗拖拽框选裁剪区域（完成后自动继续，Esc 退出框选）")
                                 : tr("空白处拖拽新增；框内拖拽移动，角点拖拽缩放；Esc 结束框选"),
                             0);
}

void MainWindow::endCropRegionPick(const QString& message) {
    if (!m_cropRegionPick.active())
        return;
    for (const QMetaObject::Connection& connection : m_cropRegionPick.connections)
        QObject::disconnect(connection);
    m_cropRegionPick.connections.clear();
    if (m_cropRegionPick.viewport) {
        m_cropRegionPick.viewport->setRegionSelectMode(false);
        m_cropRegionPick.viewport->unsetCursor();
    }
    if (m_cropRegionPick.escapeShortcut) {
        m_cropRegionPick.escapeShortcut->setEnabled(false);
        m_cropRegionPick.escapeShortcut->deleteLater();
        m_cropRegionPick.escapeShortcut.clear();
    }
    m_cropRegionPick = CropRegionPickSession();
    updateCropRegionOverlay();
    if (!message.isEmpty())
        statusBar()->showMessage(message, 5000);
}

void MainWindow::handleCropRegionSelected(const QRectF& rect, bool isRasterBounds) {
    if (!cropPickValid()) {
        endCropRegionPick();
        return;
    }
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(m_cropRegionPick.instanceId) : std::nullopt;
    if (!instance) {
        endCropRegionPick();
        return;
    }
    QJsonArray rectangles = instance->params.value(QLatin1String("rectangles")).toArray();
    if (rectangles.size() >= 64) {
        statusBar()->showMessage(tr("裁剪矩形已达上限（64）"), 5000);
        return;
    }
    // 2D 视图：半长取拖动宽高的一半（floor/ceil 恰好覆盖拖动范围）；
    // 3D 视图：regionSelected 已是栅格像素包围盒，同样折算成中心 + 半长。
    rectangles.append(QJsonArray{rect.center().x(), rect.center().y(), rect.width() / 2.0, rect.height() / 2.0, 0.0});
    const QString pickedInstanceId = m_cropRegionPick.instanceId;
    pushParamCommand(pickedInstanceId, QStringLiteral("rectangles"), rectangles.toVariantList());
    updateCropRegionOverlay();

    if (isAwaitingUserInputPause(pickedInstanceId)) {
        const bool resumeAsStep = m_pendingStepAfterUserInput;
        m_pendingUserInputPauseModuleId.clear();
        m_pendingStepAfterUserInput = false;
        endCropRegionPick(tr("已框选裁剪区域，继续运行流程"));
        updateBreakpointRunControls(false);
        Logger::instance().info(tr("裁剪区域已输入，继续运行流程"), "Run");
        QTimer::singleShot(0, this, [this, resumeAsStep]() {
            if (resumeAsStep) {
                onStepRun();
                return;
            }
            FlowExecutionService& service = FlowExecutionService::instance();
            if (service.isActive() && service.state() == FlowExecutionService::State::Paused) {
                service.continueRun();
            } else if (RunEngine::instance().isPaused()) {
                RunEngine::instance().resume();
            }
        });
        return;
    }

    statusBar()->showMessage(
        tr("已添加裁剪矩形（%1）%2").arg(rectangles.size()).arg(isRasterBounds ? tr(" · 3D 栅格包围盒") : QString()),
        3000);
}

void MainWindow::handleCropRegionEdited(int index, const QPolygonF& imagePolygon) {
    if (!cropPickValid()) {
        endCropRegionPick();
        return;
    }
    Project* project = ProjectManager::instance().currentProject();
    const auto instance = project ? project->moduleById(m_cropRegionPick.instanceId) : std::nullopt;
    if (!instance || imagePolygon.size() != 4)
        return;
    QJsonArray rectangles = instance->params.value(QLatin1String("rectangles")).toArray();
    if (index < 0 || index >= rectangles.size())
        return;

    const QPointF center = (imagePolygon.at(0) + imagePolygon.at(1) + imagePolygon.at(2) + imagePolygon.at(3)) / 4.0;
    const QPointF u = (imagePolygon.at(1) - imagePolygon.at(0)) / 2.0;
    const QPointF v = (imagePolygon.at(3) - imagePolygon.at(0)) / 2.0;
    const double halfU = std::hypot(u.x(), u.y());
    const double halfV = std::hypot(v.x(), v.y());
    if (halfU <= 0.0 || halfV <= 0.0)
        return;
    const double degrees = qRadiansToDegrees(std::atan2(u.y(), u.x()));
    rectangles[index] = QJsonArray{center.x(), center.y(), halfU, halfV, degrees};
    pushParamCommand(m_cropRegionPick.instanceId, QStringLiteral("rectangles"), rectangles.toVariantList());
    updateCropRegionOverlay();
    statusBar()->showMessage(tr("已更新裁剪矩形（%1）").arg(index + 1), 3000);
}

void MainWindow::updateCropRegionOverlay() {
    if (!m_displayManager)
        return;
    const QVector<ViewportWidget*> viewports = m_displayManager->allViewports();

    QString upstreamId;
    ImageData upstreamOutput;
    ViewportWidget* target = nullptr;
    QList<QPolygonF> polygons;
    do {
        Project* project = ProjectManager::instance().currentProject();
        const auto instance = project ? project->moduleById(m_selectedModuleId) : std::nullopt;
        if (!instance || !isCropImageInstance(*instance))
            break;
        if (resolveCropInput(m_selectedModuleId, &upstreamId, &upstreamOutput)) {
            target = viewportShowingModuleOutput(upstreamId);
        } else if (m_cropRegionPick.active() && m_cropRegionPick.instanceId == m_selectedModuleId) {
            // 无上游输出时使用当前拾取会话所在视口，保证预览与拾取坐标一致。
            target = m_cropRegionPick.viewport;
        } else {
            // 上游尚未运行/无输出时也把默认矩形预览到当前可框选的图像上。
            target = pickableViewportForCrop(nullptr);
            if (!target)
                break;
        }
        const QImage image = target ? target->currentImage() : QImage();
        if (image.isNull())
            break;
        const QJsonArray rectangles = instance->params.value(QLatin1String("rectangles")).toArray();
        for (const QJsonValue& value : rectangles) {
            const QJsonArray row = value.toArray();
            QPolygonF polygon;
            if (row.size() < 5) {
                polygons << polygon;
                continue;
            }
            const double cx = row.at(0).toDouble();
            const double cy = row.at(1).toDouble();
            const double halfU = row.at(2).toDouble();
            const double halfV = row.at(3).toDouble();
            const double degrees = row.at(4).toDouble();
            if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(halfU) || !std::isfinite(halfV) ||
                !std::isfinite(degrees) || halfU <= 0.0 || halfV <= 0.0) {
                polygons << polygon;
                continue;
            }
            const double radians = qDegreesToRadians(degrees);
            const QPointF u(qCos(radians), qSin(radians));
            const QPointF v(-qSin(radians), qCos(radians));
            const QPointF center(cx, cy);
            polygon << center - halfU * u - halfV * v << center + halfU * u - halfV * v
                    << center + halfU * u + halfV * v << center - halfU * u + halfV * v;
            polygons << polygon;
        }
    } while (false);

    for (ViewportWidget* viewport : viewports) {
        if (!viewport)
            continue;
        if (viewport == target) {
            viewport->setRegionPolygons(polygons);
        } else if (!viewport->regionPolygons().isEmpty()) {
            viewport->setRegionPolygons({});
        }
    }
}

void MainWindow::updateMeasurementResultOnOverlay() {
    updateCropRegionOverlay();
    if (!m_displayManager) {
        return;
    }

    // 后台执行（设计 §7.3）：测量叠加只消费当前 DisplayFrame.moduleDataSnapshot，
    // 禁止回读 RunEngine::moduleOutput() 的实时输出（避免 A 帧图像搭配 B 轮结果）。
    if (!m_hasDisplayFrame || !m_latestDisplayFrame.hasSnapshot()) {
        clearMeasurementOverlays();
        return;
    }
    const QMap<QString, QVariantMap>& snapshot = m_latestDisplayFrame.moduleDataSnapshot;

    // 以项目模型为实例身份权威来源，插件运行实例的名称字段可能为空。
    // 无法归属/无测量时统一清除叠加（含 3D 视口），避免旧支路叠加残留。
    Project* currentProject = ProjectManager::instance().currentProject();
    if (!currentProject) {
        clearMeasurementOverlays();
        return;
    }

    // 拟合模块（Plane3D 输出）的 3D 叠加不依赖测量输入：与测量结果取自同一帧 RunSnapshot；
    // 清除分支内先清除再调用一次 applyFitResult()，非清除分支只调用一次，避免每帧重复两次。
    const RunSnapshot resolvedSnapshot = resolvedLatestRunSnapshot();
    auto applyFitResult = [this, &resolvedSnapshot]() { updateFitResultOverlay3DFromSnapshot(resolvedSnapshot); };
    auto clearOverlays = [this, &applyFitResult]() {
        clearMeasurementOverlays();
        applyFitResult();
    };

    QList<ModuleInstance> measurementInputs;
    for (const ModuleInstance& instance : currentProject->modules()) {
        const PluginInfo info = PluginManager::instance().pluginInfo(instance.moduleId);
        if (instance.moduleId.compare(QStringLiteral("MeasurementInput"), Qt::CaseInsensitive) == 0 ||
            info.id.compare(QStringLiteral("com.deeplux.plugin.measurementinput"), Qt::CaseInsensitive) == 0) {
            measurementInputs.append(instance);
        }
    }
    if (measurementInputs.isEmpty()) {
        clearOverlays();
        return;
    }
    applyFitResult();

    // 某测量输入的全部下游模块（含直接/间接连接，不含自身）
    auto downstreamOf = [&currentProject](const QString& inputId) {
        QSet<QString> visited{inputId};
        QStringList queue{inputId};
        QStringList result;
        while (!queue.isEmpty()) {
            const QString current = queue.takeFirst();
            for (const ModuleConnection& connection : currentProject->connections()) {
                if (connection.fromModuleId != current || visited.contains(connection.toModuleId)) {
                    continue;
                }
                visited.insert(connection.toModuleId);
                queue.append(connection.toModuleId);
                result.append(connection.toModuleId);
            }
        }
        return result;
    };

    // 拥有目标节点（位于其支路内）的测量输入集合；>1 表示归属不唯一
    auto owningInputs = [&](const QString& moduleId) {
        QList<const ModuleInstance*> owners;
        if (moduleId.isEmpty())
            return owners;
        for (const ModuleInstance& input : measurementInputs) {
            if (input.id == moduleId || downstreamOf(input.id).contains(moduleId))
                owners.append(&input);
        }
        return owners;
    };

    // 多测量支路时不得固定取第一个输入，否则会把流程 A 的点与流程 B 的结果组合。
    // 归属必须唯一：当前选中节点所属支路 > 最近执行节点所属支路 > 唯一输入；
    // 归属不唯一（多个测量输入汇入同一节点）或选中节点不属于任何测量支路时，
    // 清除叠加并返回，避免错配或旧支路叠加残留。
    // preferredModule：确定支路来源的具体节点（选中节点 / 最近执行节点），
    // 其自身输出的结果优先于下游 BFS 命中（见下方结果选取规则）。
    const ModuleInstance* chosen = nullptr;
    QString preferredModuleId;
    if (!m_selectedModuleId.isEmpty()) {
        const QList<const ModuleInstance*> owners = owningInputs(m_selectedModuleId);
        if (owners.size() > 1) {
            clearOverlays();
            return; // 归属不唯一，不绘制
        }
        if (owners.size() == 1) {
            chosen = owners.first();
            preferredModuleId = m_selectedModuleId;
        } else {
            clearOverlays();
            return; // 选中节点不属于任何测量支路，清除叠加，不回退全局最近输出
        }
    }
    if (!chosen) {
        const QString lastOutputModule = m_latestDisplayFrame.moduleId;
        const QList<const ModuleInstance*> owners = owningInputs(lastOutputModule);
        if (owners.size() > 1) {
            clearOverlays();
            return; // 归属不唯一，不绘制
        }
        if (owners.size() == 1) {
            chosen = owners.first();
            preferredModuleId = lastOutputModule;
        }
    }
    if (!chosen && measurementInputs.size() == 1) {
        chosen = &measurementInputs.first();
    }
    if (!chosen) {
        clearOverlays();
        return;
    }

    const QJsonObject inputParams = chosen->params;

    const QString mode = inputParams["mode"].toString("point_pair");
    auto resultMatches = [&mode](const QVariantMap& candidate) {
        const bool matchesPointSet = mode == QStringLiteral("point_set") && candidate.contains("circle_radius");
        const bool matchesDistance = mode != QStringLiteral("point_set") &&
                                     (candidate.contains("distance") || candidate.contains("gap_distance"));
        return matchesPointSet || matchesDistance;
    };

    // 结果选取规则：
    // 1) 选中了测量输入以外的具体模块时，只显示该模块自身输出的测量值——
    //    点哪个结果模块就显示哪个，不得按 BFS 顺序命中同支路的其它结果模块；
    //    该模块自身无匹配结果时不绘制结果（不回退下游搜索）。
    // 2) 选中的是测量输入节点（或无选择而回退）时，优先采用参照模块
    //    （选中/最近执行节点）自身输出，其次沿所选支路整个下游链搜索；
    //    不回退全局 lastOutput()（避免混入另一支路结果）；
    //    共享下游（同时属于其它测量输入支路）的结果归属不唯一，跳过不采用。
    QVariantMap results;
    QString resultModuleId;

    auto tryAdoptOwnOutput = [&](const QString& moduleId) {
        const QVariantMap own = snapshot.value(moduleId);
        if (resultMatches(own)) {
            results = own;
            resultModuleId = moduleId;
            return true;
        }
        return false;
    };

    const bool selectedInputNode = m_selectedModuleId.isEmpty() || m_selectedModuleId == chosen->id;
    if (!selectedInputNode) {
        // 选中具体结果模块：只显示其自身输出。未运行/执行失败/无匹配输出时
        // 清除叠加并返回——不得落入下方按输入点几何推算的"伪测量值"。
        if (!tryAdoptOwnOutput(m_selectedModuleId)) {
            clearOverlays();
            return;
        }
    } else if (preferredModuleId.isEmpty() || !tryAdoptOwnOutput(preferredModuleId)) {
        for (const QString& moduleId : downstreamOf(chosen->id)) {
            const QVariantMap candidate = snapshot.value(moduleId);
            if (!resultMatches(candidate))
                continue;
            if (owningInputs(moduleId).size() > 1)
                continue; // 结果节点同时属于其它测量支路，归属不唯一，跳过
            results = candidate;
            resultModuleId = moduleId;
            break;
        }
    }

    auto resultValue = [&](const QStringList& keys) -> double {
        for (const QString& key : keys) {
            if (results.contains(key)) {
                return results[key].toDouble();
            }
        }
        return -1.0;
    };

    auto fmtDist = [](double v) { return QString::fromUtf8("距离: %1").arg(v, 0, 'f', 3); };

    QList<MeasurementOverlayPoint> points;
    QList<MeasurementOverlayLine> lines;

    if (mode == QStringLiteral("point_pair")) {
        const QJsonArray p1 = inputParams["point1"].toArray();
        const QJsonArray p2 = inputParams["point2"].toArray();
        if (p1.size() >= 2)
            points.append({pointFromArray2D(p1), QStringLiteral("P1")});
        if (p2.size() >= 2)
            points.append({pointFromArray2D(p2), QStringLiteral("P2")});
        if (p1.size() >= 2 && p2.size() >= 2) {
            double dist = resultValue({"distance", "gap_distance"});
            if (dist < 0) {
                double dx = p2[0].toDouble() - p1[0].toDouble();
                double dy = p2[1].toDouble() - p1[1].toDouble();
                dist = sqrt(dx * dx + dy * dy);
            }
            lines.append({pointFromArray2D(p1), pointFromArray2D(p2), fmtDist(dist)});
        }
    } else if (mode == QStringLiteral("point_set")) {
        const QJsonArray pointSet = inputParams["points"].toArray();
        for (int i = 0; i < pointSet.size(); ++i) {
            const QJsonArray point = pointSet.at(i).toArray();
            if (point.size() >= 2) {
                points.append({pointFromArray2D(point), QStringLiteral("P%1").arg(i + 1)});
            }
        }

        const double centerX = resultValue({"circle_center_x"});
        const double centerY = resultValue({"circle_center_y"});
        const double radius = resultValue({"circle_radius"});
        if (radius > 0.0) {
            constexpr int segments = 64;
            for (int i = 0; i < segments; ++i) {
                const double angle1 = 2.0 * M_PI * i / segments;
                const double angle2 = 2.0 * M_PI * (i + 1) / segments;
                lines.append({QPointF(centerX + radius * std::cos(angle1), centerY + radius * std::sin(angle1)),
                              QPointF(centerX + radius * std::cos(angle2), centerY + radius * std::sin(angle2)),
                              i == segments * 7 / 8 ? QStringLiteral("R: %1 px").arg(radius, 0, 'f', 1) : QString()});
            }
        }
    } else if (mode == QStringLiteral("point_line")) {
        const QJsonArray pt = inputParams["point"].toArray();
        const QJsonArray ln = inputParams["line"].toArray();
        if (pt.size() >= 2)
            points.append({pointFromArray2D(pt), QStringLiteral("P")});
        if (ln.size() >= 4) {
            points.append({pointFromArray2D(ln), QStringLiteral("L1")});
            points.append({pointFromArray2D(ln, 2), QStringLiteral("L2")});
            double dist = resultValue({"distance"});
            if (dist < 0) {
                // 点到线段距离
                QPointF p = pointFromArray2D(pt);
                QPointF a = pointFromArray2D(ln);
                QPointF b = pointFromArray2D(ln, 2);
                QPointF ab = b - a;
                QPointF ap = p - a;
                double t = QPointF::dotProduct(ap, ab) / QPointF::dotProduct(ab, ab);
                t = qBound(0.0, t, 1.0);
                QPointF foot = a + t * ab;
                dist = QLineF(p, foot).length();
            }
            lines.append({pointFromArray2D(ln), pointFromArray2D(ln, 2), fmtDist(dist)});
        }
    } else if (mode == QStringLiteral("line_pair")) {
        const QJsonArray l1 = inputParams["line1"].toArray();
        const QJsonArray l2 = inputParams["line2"].toArray();
        if (l1.size() >= 4) {
            points.append({pointFromArray2D(l1), QStringLiteral("L1-1")});
            points.append({pointFromArray2D(l1, 2), QStringLiteral("L1-2")});
            double len = QLineF(pointFromArray2D(l1), pointFromArray2D(l1, 2)).length();
            lines.append(
                {pointFromArray2D(l1), pointFromArray2D(l1, 2), QString::fromUtf8("线1: %1").arg(len, 0, 'f', 3)});
        }
        if (l2.size() >= 4) {
            points.append({pointFromArray2D(l2), QStringLiteral("L2-1")});
            points.append({pointFromArray2D(l2, 2), QStringLiteral("L2-2")});
            double len = QLineF(pointFromArray2D(l2), pointFromArray2D(l2, 2)).length();
            lines.append(
                {pointFromArray2D(l2), pointFromArray2D(l2, 2), QString::fromUtf8("线2: %1").arg(len, 0, 'f', 3)});
        }
        if (l1.size() >= 4 && l2.size() >= 4) {
            double dist = resultValue({"distance"});
            if (dist >= 0) {
                const QVariant nearestSegmentValue = results.value(QStringLiteral("nearest_segment"));
                const QVariantList nearestSegment = nearestSegmentValue.toList();
                if (nearestSegmentValue.isValid()) {
                    if (nearestSegment.size() == 4 &&
                        std::all_of(nearestSegment.cbegin(), nearestSegment.cend(), [](const QVariant& value) {
                            return value.canConvert<double>() && std::isfinite(value.toDouble());
                        })) {
                        lines.append({QPointF(nearestSegment[0].toDouble(), nearestSegment[1].toDouble()),
                                      QPointF(nearestSegment[2].toDouble(), nearestSegment[3].toDouble()),
                                      fmtDist(dist)});
                    }
                } else {
                    lines.append({(pointFromArray2D(l1) + pointFromArray2D(l1, 2)) / 2.0,
                                  (pointFromArray2D(l2) + pointFromArray2D(l2, 2)) / 2.0, fmtDist(dist)});
                }
            }
        }
    } else if (mode == QStringLiteral("point_plane")) {
        const QJsonArray pt = inputParams["point"].toArray();
        const QJsonArray pl = inputParams["plane"].toArray();
        if (pt.size() >= 2)
            points.append({pointFromArray2D(pt), QStringLiteral("P")});
        if (pl.size() >= 9) {
            points.append({pointFromArray2D(pl), QStringLiteral("A")});
            points.append({pointFromArray2D(pl, 3), QStringLiteral("B")});
            points.append({pointFromArray2D(pl, 6), QStringLiteral("C")});
            lines.append({pointFromArray2D(pl), pointFromArray2D(pl, 3), QString()});
            lines.append({pointFromArray2D(pl, 3), pointFromArray2D(pl, 6), QString()});
            lines.append({pointFromArray2D(pl, 6), pointFromArray2D(pl), QString()});
        }
        if (pt.size() >= 2 && pl.size() >= 9) {
            double dist = resultValue({"distance"});
            lines.append({pointFromArray2D(pt), pointFromArray2D(pl), dist >= 0 ? fmtDist(dist) : QString()});
        }
    }

    // 视口按模块身份绑定：叠加画在"产生测量结果的模块"所显示的视口上，
    // 不使用"最近一次显示"的全局值，避免画到无关支路的视口。
    const QString bindModuleId = resultModuleId.isEmpty() ? chosen->id : resultModuleId;
    const QString boundViewportId = m_moduleViewportIds.value(bindModuleId);
    ViewportWidget* targetViewport = boundViewportId.isEmpty() ? nullptr : m_displayManager->viewport(boundViewportId);
    HImageWidget* targetImageWidget = targetViewport ? targetViewport->imageWidget() : nullptr;
    if (targetImageWidget && targetImageWidget->hasImage()) {
        targetImageWidget->setMeasurementOverlay(points, lines);
        return;
    }
    // 兜底：仅当含图像的视口唯一（无歧义）时绘制，避免误画到多支路的无关视口。
    QList<HImageWidget*> imageWidgets;
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        HImageWidget* imageWidget = viewport ? viewport->imageWidget() : nullptr;
        if (imageWidget && imageWidget->hasImage())
            imageWidgets.append(imageWidget);
    }
    if (imageWidgets.size() == 1)
        imageWidgets.first()->setMeasurementOverlay(points, lines);
}

RunSnapshot MainWindow::buildFallbackRunSnapshot(const Project* project,
                                                 const QMap<QString, QVariantMap>& rawSnapshot) const {
    QList<RunSnapshotBuilder::ModuleSnapshotInput> inputs;
    QSet<QString> seen;
    if (project) {
        for (const ModuleInstance& instance : project->modules()) {
            seen.insert(instance.id);
            RunSnapshotBuilder::ModuleSnapshotInput item;
            item.instanceId = instance.id;
            item.displayName = instance.name.isEmpty() ? instance.moduleId : instance.name;
            item.pluginId = instance.moduleId;
            const PluginInfo info = PluginManager::instance().pluginInfo(instance.moduleId);
            item.uiResultsMeta = info.ui.value(QStringLiteral("results")).toObject();
            item.outputPorts = info.outputPorts;
            item.data = rawSnapshot.value(instance.id);
            inputs.append(std::move(item));
        }
    }
    for (auto it = rawSnapshot.constBegin(); it != rawSnapshot.constEnd(); ++it) {
        if (seen.contains(it.key())) {
            continue;
        }
        RunSnapshotBuilder::ModuleSnapshotInput item;
        item.instanceId = it.key();
        item.displayName = it.key();
        item.data = it.value();
        inputs.append(std::move(item));
    }
    const QString runId = m_hasDisplayFrame ? m_latestDisplayFrame.runId : QString();
    const quint64 jobId = m_hasDisplayFrame ? m_latestDisplayFrame.jobId : 0;
    return RunSnapshotBuilder::build(QStringLiteral("main"), jobId, runId, inputs);
}

RunSnapshot MainWindow::resolvedLatestRunSnapshot() const {
    if (!m_hasDisplayFrame) {
        return RunSnapshot{};
    }
    if (!m_latestDisplayFrame.runSnapshot.isEmpty()) {
        return m_latestDisplayFrame.runSnapshot;
    }
    return buildFallbackRunSnapshot(ProjectManager::instance().currentProject(),
                                    m_latestDisplayFrame.moduleDataSnapshot);
}

void MainWindow::updateFitResultOverlay3D(const QMap<QString, QVariantMap>& snapshot) {
    if (m_hasDisplayFrame && !m_latestDisplayFrame.runSnapshot.isEmpty() &&
        snapshot == m_latestDisplayFrame.moduleDataSnapshot) {
        updateFitResultOverlay3DFromSnapshot(m_latestDisplayFrame.runSnapshot);
        return;
    }
    updateFitResultOverlay3DFromSnapshot(
        buildFallbackRunSnapshot(ProjectManager::instance().currentProject(), snapshot));
}

void MainWindow::updateFitResultOverlay3DFromSnapshot(const RunSnapshot& snapshot) {
    if (!m_displayManager) {
        return;
    }

    // 通过 RunSnapshot::sceneItemsOfKind(PlanePatch3D) 统一发现所有平面拟合图元，
    // 不再按插件 ID/名称硬编码：选中了某模块时优先显示它，否则显示按流程序首个有效图元。
    const QList<SceneItem> allPlaneItems = snapshot.sceneItemsOfKind(SceneItemKind::PlanePatch3D);
    QList<const SceneItem*> validPlaneItems;
    QList<const SceneItem*> uniquePlaneItems;
    QSet<QString> seenPlaneSignatures;
    auto planeSignature = [](const SceneItem& item) -> QString {
        QStringList parts;
        const QVariantList planeList = item.payload.value(QString::fromLatin1(MeasurementKeys::Plane)).toList();
        for (const QVariant& v : planeList) {
            parts.append(QString::number(v.toDouble(), 'g', 12));
        }
        parts.append(QStringLiteral("|"));
        const QVariantList boundsList = item.payload.value(QStringLiteral("plane_bounds")).toList();
        for (const QVariant& v : boundsList) {
            parts.append(QString::number(v.toDouble(), 'g', 12));
        }
        parts.append(QStringLiteral("|"));
        parts.append(item.regionId);
        return parts.join(QLatin1Char(','));
    };
    const SceneItem* chosenItem = nullptr;
    int selectedModulePlaneCount = 0;
    for (const SceneItem& item : allPlaneItems) {
        if (!hasValidFitPlane(item.payload)) {
            continue;
        }
        validPlaneItems.append(&item);
        const QString sig = planeSignature(item);
        if (!seenPlaneSignatures.contains(sig)) {
            seenPlaneSignatures.insert(sig);
            uniquePlaneItems.append(&item);
        }
        if (item.moduleId == m_selectedModuleId) {
            ++selectedModulePlaneCount;
            if (!m_selectedRegionId.isEmpty() && item.regionId == m_selectedRegionId) {
                chosenItem = &item;
            } else if (!chosenItem || chosenItem->moduleId != m_selectedModuleId) {
                chosenItem = &item;
            }
        } else if (!chosenItem) {
            chosenItem = &item;
        }
    }
    // 每视口绑定解析（Phase 1 多视口路由）：每个视口独立决定自己的 3D 叠加内容——
    // FlowOverview 同屏彩色叠加所有有效面片；PinnedNode 只叠加固定节点/区域自身面片，
    // 切换主选择时不被抢占；FollowSelection 保持单区域聚焦/多区域概览的既有判定。
    const QVector<ViewportWidget*> viewports = m_displayManager->allViewports();
    // 唯一云视口计数：承接遗留「无法消歧不画」不变量——来源模块无视口归属且多云视口并存时
    // 不绘制叠加，避免把 A 支路的拟合面片错配到 B 支路的点云坐标系上。
    int cloudViewportCount = 0;
    for (ViewportWidget* viewport : viewports) {
        Viewport3DContent* candidate = viewport ? viewport->viewport3D() : nullptr;
        if (candidate && candidate->hasCloudBounds()) {
            ++cloudViewportCount;
        }
    }
    for (ViewportWidget* viewport : viewports) {
        if (!viewport) {
            continue;
        }
        const QString viewportId = viewport->viewportId();
        Viewport3DContent* content = viewport->viewport3D();
        std::optional<FitResultOverlay> overlay;
        // 叠加来源模块与「绑定自声明来源」标志（FlowOverview/PinnedNode 免归属判定）。
        QString overlaySourceModule = chosenItem ? chosenItem->moduleId : QString();
        bool overlaySourceDeclared = false;
        if (content && chosenItem) {
            const ViewportBinding binding = m_displayManager->viewportBinding(viewportId);
            const std::optional<QRectF> bounds = content->cloudBounds();
            const bool selectedIsFocusedSingleRegion = !m_selectedModuleId.isEmpty() &&
                                                       chosenItem->moduleId == m_selectedModuleId &&
                                                       (!m_selectedRegionId.isEmpty() || selectedModulePlaneCount == 1);
            const bool showMultiPatchOverview =
                uniquePlaneItems.size() > 1 &&
                (binding.sourceMode == ViewportSourceMode::FlowOverview ||
                 (binding.sourceMode == ViewportSourceMode::FollowSelection && !selectedIsFocusedSingleRegion));
            if (showMultiPatchOverview) {
                static const QColor kRegionPalette[] = {
                    QColor(6, 182, 212, 96),  // 青色
                    QColor(34, 197, 94, 96),  // 绿色
                    QColor(245, 158, 11, 96), // 琥珀
                    QColor(168, 85, 247, 96), // 紫色
                    QColor(239, 68, 68, 96),  // 红色
                    QColor(59, 130, 246, 96), // 蓝色
                };
                FitResultOverlay combined;
                combined.infoLines.append(QStringLiteral("概览: %1 个拟合面").arg(uniquePlaneItems.size()));
                for (int i = 0; i < uniquePlaneItems.size(); ++i) {
                    const SceneItem* item = uniquePlaneItems.at(i);
                    const auto single = buildFitResultOverlay(*item, bounds);
                    if (!single) {
                        continue;
                    }
                    const QColor regionColor = kRegionPalette[i % (sizeof(kRegionPalette) / sizeof(kRegionPalette[0]))];
                    for (MeasurementOverlayFace3D face : single->faces) {
                        face.fillColor = regionColor;
                        combined.faces.append(std::move(face));
                    }
                    combined.points.append(single->points);
                    combined.lines.append(single->lines);
                    const QString tag = !item->regionId.isEmpty() ? item->regionId : item->moduleId;
                    const QString detail =
                        single->infoLines.size() > 1 ? single->infoLines.at(1) : single->infoLines.first();
                    combined.infoLines.append(QStringLiteral("[%1] %2").arg(tag, detail));
                }
                if (!combined.faces.isEmpty() || !combined.points.isEmpty() || !combined.lines.isEmpty()) {
                    overlay = std::move(combined);
                    // 概览共享底云叠加所有面片：FlowOverview 绑定即来源声明。
                    overlaySourceDeclared = binding.sourceMode == ViewportSourceMode::FlowOverview;
                }
            } else if (binding.sourceMode == ViewportSourceMode::PinnedNode && !binding.pinnedNodeId.isEmpty()) {
                const SceneItem* pinned = nullptr;
                for (const SceneItem* item : validPlaneItems) {
                    if (item->moduleId == binding.pinnedNodeId &&
                        (binding.pinnedRegionId.isEmpty() || item->regionId == binding.pinnedRegionId)) {
                        pinned = item;
                        break;
                    }
                }
                if (pinned) {
                    overlay = buildFitResultOverlay(*pinned, bounds);
                    // 固定绑定自身就是来源声明：只画固定节点/区域的面片。
                    overlaySourceDeclared = true;
                }
            } else {
                overlay = buildFitResultOverlay(*chosenItem, bounds);
            }
        }
        // 绘制资格：FollowSelection 叠加须与该视口内容坐标空间对齐——
        // 1) 该视口被路由显示过来源模块的内容（反向归属命中）；或
        // 2) 遗留消歧回退：来源模块无视口归属，且全局唯一云视口。
        bool eligible = overlay.has_value();
        if (eligible && !overlaySourceDeclared) {
            eligible =
                (!overlaySourceModule.isEmpty() && m_viewportSourceModules.value(viewportId) == overlaySourceModule) ||
                (!overlaySourceModule.isEmpty() && !m_moduleViewportIds.contains(overlaySourceModule) &&
                 cloudViewportCount == 1 && content->hasCloudBounds());
        }
        // 应用或清除该视口叠加，并记录应用时的云范围（dataDisplayed 门控据此去重）。
        if (eligible && overlay &&
            (!overlay->faces.isEmpty() || !overlay->points.isEmpty() || !overlay->lines.isEmpty())) {
            content->setMeasurementOverlay(overlay->points, overlay->lines, overlay->faces);
            content->setMeasurementInfoPanel(overlay->infoLines);
            m_fitOverlayAppliedByViewport.insert(viewportId, content->cloudBounds());
        } else if (m_fitOverlayAppliedByViewport.contains(viewportId)) {
            if (content) {
                content->clearMeasurementOverlay();
            }
            m_fitOverlayAppliedByViewport.remove(viewportId);
        }
    }
}

void MainWindow::refreshMeasurementOverlay3D(const QJsonObject& params, int visibleSteps) {
    if (!m_displayManager) {
        return;
    }

    QList<MeasurementOverlayPoint3D> points;
    QList<MeasurementOverlayLine3D> lines;
    const QString mode = params["mode"].toString("point_pair");

    auto addPoint3D = [&](const QJsonArray& arr, const QString& label, int minStep, int offset = 0) {
        if (visibleSteps < minStep || arr.size() < offset + 2) {
            return;
        }
        points.append(MeasurementOverlayPoint3D{pointFromArray3D(arr, offset), label});
    };

    auto addLine2D = [&](const QJsonArray& arr, const QString& label, int minStep) {
        if (visibleSteps < minStep || arr.size() < 4) {
            return;
        }
        lines.append(MeasurementOverlayLine3D{linePointFromArray3D(arr, 0), linePointFromArray3D(arr, 2), label});
    };

    if (mode == QStringLiteral("point_line")) {
        const QJsonArray point = params["point"].toArray();
        const QJsonArray line = params["line"].toArray();
        addPoint3D(point, QStringLiteral("P"), 1);
        if (visibleSteps >= 2 && line.size() >= 2) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line, 0), QStringLiteral("L1")});
        }
        if (visibleSteps >= 3 && line.size() >= 4) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line, 2), QStringLiteral("L2")});
        }
        addLine2D(line, QStringLiteral("线段(z=0)"), 3);
    } else if (mode == QStringLiteral("line_pair")) {
        const QJsonArray line1 = params["line1"].toArray();
        const QJsonArray line2 = params["line2"].toArray();
        if (visibleSteps >= 1 && line1.size() >= 2) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line1, 0), QStringLiteral("L1-1")});
        }
        if (visibleSteps >= 2 && line1.size() >= 4) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line1, 2), QStringLiteral("L1-2")});
        }
        addLine2D(line1, QStringLiteral("线1(z=0)"), 2);
        if (visibleSteps >= 3 && line2.size() >= 2) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line2, 0), QStringLiteral("L2-1")});
        }
        if (visibleSteps >= 4 && line2.size() >= 4) {
            points.append(MeasurementOverlayPoint3D{linePointFromArray3D(line2, 2), QStringLiteral("L2-2")});
        }
        addLine2D(line2, QStringLiteral("线2(z=0)"), 4);
    } else if (mode == QStringLiteral("point_plane")) {
        const QJsonArray point = params["point"].toArray();
        const QJsonArray plane = params["plane"].toArray();
        addPoint3D(point, QStringLiteral("P"), 1);
        addPoint3D(plane, QStringLiteral("A"), 2, 0);
        addPoint3D(plane, QStringLiteral("B"), 3, 3);
        addPoint3D(plane, QStringLiteral("C"), 4, 6);
        if (visibleSteps >= 4 && plane.size() >= 9) {
            lines.append(MeasurementOverlayLine3D{pointFromArray3D(plane, 0), pointFromArray3D(plane, 3),
                                                  QStringLiteral("平面边")});
            lines.append(MeasurementOverlayLine3D{pointFromArray3D(plane, 3), pointFromArray3D(plane, 6), QString()});
            lines.append(MeasurementOverlayLine3D{pointFromArray3D(plane, 6), pointFromArray3D(plane, 0), QString()});
        }
    } else {
        const QJsonArray point1 = params["point1"].toArray();
        const QJsonArray point2 = params["point2"].toArray();
        addPoint3D(point1, QStringLiteral("P1"), 1);
        addPoint3D(point2, QStringLiteral("P2"), 2);
        if (visibleSteps >= 2 && point1.size() >= 2 && point2.size() >= 2) {
            lines.append(
                MeasurementOverlayLine3D{pointFromArray3D(point1), pointFromArray3D(point2), QStringLiteral("P1-P2")});
        }
    }

    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        Viewport3DContent* content = viewport ? viewport->viewport3D() : nullptr;
        if (content) {
            content->setMeasurementOverlay(points, lines);
        }
    }
}

void MainWindow::clearMeasurementOverlays() {
    if (!m_displayManager) {
        return;
    }
    // 叠加已被整体清除：每视口应用状态同步失效（Phase 1 多视口路由）。
    m_fitOverlayAppliedByViewport.clear();

    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        if (!viewport) {
            continue;
        }
        if (HImageWidget* imageWidget = viewport->imageWidget()) {
            imageWidget->clearMeasurementOverlay();
        }
        if (Viewport3DContent* content = viewport->viewport3D()) {
            content->clearMeasurementOverlay();
        }
    }
}

void MainWindow::onPoint3DPicked(const QVector3D& point) {
    handlePoint3DPicked(point.x(), point.y(), point.z());
}

void MainWindow::handlePoint3DPicked(double x, double y, double z) {
    const Eigen::Vector3d point(x, y, z);
    // 3D 快速测量模式
    if (m_quickMeasureActive) {
        m_quickMeasurePoints3D.append(point);

        const auto overlayPoint = [](const Eigen::Vector3d& p, const QString& label) {
            return MeasurementOverlayPoint3D{p, label};
        };
        const auto overlayLine = [](const Eigen::Vector3d& p1, const Eigen::Vector3d& p2, const QString& label) {
            return MeasurementOverlayLine3D{p1, p2, label};
        };

        auto buildOverlay3D = [&](const QList<MeasurementOverlayPoint3D>& pts,
                                  const QList<MeasurementOverlayLine3D>& lines) {
            for (ViewportWidget* vp : m_displayManager->allViewports()) {
                if (m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input") && vp &&
                    vp->viewportId() != m_agentQuickMeasurement.viewportId)
                    continue;
                if (Viewport3DContent* c = vp ? vp->viewport3D() : nullptr) {
                    c->setMeasurementOverlay(pts, lines);
                }
            }
        };

        auto ptLabel = [](int idx) { return QStringLiteral("P%1").arg(idx + 1); };

        if (m_quickMeasureType == 0) {
            // 两点距离 (3D)
            if (m_quickMeasurePoints3D.size() == 1) {
                buildOverlay3D({overlayPoint(m_quickMeasurePoints3D[0], ptLabel(0))}, {});
            } else if (m_quickMeasurePoints3D.size() >= 2) {
                const Eigen::Vector3d& a = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& b = m_quickMeasurePoints3D[1];
                const double dist = (b - a).norm();
                double dx = std::abs(b.x() - a.x());
                double dy = std::abs(b.y() - a.y());
                double dz = std::abs(b.z() - a.z());
                QString label = tr("距离: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(
                    tr("3D 快速测量: %1 → %2 = %3").arg(pointText3D(a)).arg(pointText3D(b)).arg(label), "Measurement");
                buildOverlay3D({overlayPoint(a, QStringLiteral("P1")), overlayPoint(b, QStringLiteral("P2"))},
                               {overlayLine(a, b, label)});
                // 方案 A: 视口右上角信息面板，显示坐标与 ΔX/ΔY/ΔZ 分解
                QStringList infoLines;
                infoLines << tr("3D 距离测量");
                infoLines << tr("P1 (%1, %2, %3)").arg(a.x(), 0, 'f', 2).arg(a.y(), 0, 'f', 2).arg(a.z(), 0, 'f', 2);
                infoLines << tr("P2 (%1, %2, %3)").arg(b.x(), 0, 'f', 2).arg(b.y(), 0, 'f', 2).arg(b.z(), 0, 'f', 2);
                infoLines << QStringLiteral("────────────");
                infoLines << tr("ΔX: %1").arg(dx, 0, 'f', 3);
                infoLines << tr("ΔY: %1").arg(dy, 0, 'f', 3);
                infoLines << tr("ΔZ: %1").arg(dz, 0, 'f', 3);
                infoLines << tr("距离: %1").arg(dist, 0, 'f', 3);
                for (ViewportWidget* vp : m_displayManager->allViewports()) {
                    if (m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input") && vp &&
                        vp->viewportId() != m_agentQuickMeasurement.viewportId)
                        continue;
                    if (Viewport3DContent* c = vp ? vp->viewport3D() : nullptr) {
                        c->setMeasurementInfoPanel(infoLines);
                    }
                }
                m_quickMeasurePoints3D.clear();
            }
        } else if (m_quickMeasureType == 1) {
            // 点到线距离 (3D: 3 picks)
            int n = m_quickMeasurePoints3D.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint3D> pts;
                for (int i = 0; i < n; ++i)
                    pts.append(overlayPoint(m_quickMeasurePoints3D[i], ptLabel(i)));
                buildOverlay3D(pts, {});
            } else {
                const Eigen::Vector3d& p = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& a = m_quickMeasurePoints3D[1];
                const Eigen::Vector3d& b = m_quickMeasurePoints3D[2];
                const Eigen::Vector3d ab = b - a;
                const double abSquaredNorm = ab.squaredNorm();
                const double t = abSquaredNorm > 0.0 ? std::clamp((p - a).dot(ab) / abSquaredNorm, 0.0, 1.0) : 0.0;
                const Eigen::Vector3d foot = a + t * ab;
                const double dist = (p - foot).norm();
                QString label = tr("距离: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(tr("3D 快速测量: 点到线 = %1").arg(label), "Measurement");
                buildOverlay3D({overlayPoint(p, QStringLiteral("P")), overlayPoint(a, QStringLiteral("L1")),
                                overlayPoint(b, QStringLiteral("L2"))},
                               {overlayLine(a, b, QString()), overlayLine(p, foot, label)});
                m_quickMeasurePoints3D.clear();
            }
        } else if (m_quickMeasureType == 2) {
            // 两线间距 (3D: 4 picks)
            int n = m_quickMeasurePoints3D.size();
            if (n < 4) {
                QList<MeasurementOverlayPoint3D> pts;
                QList<MeasurementOverlayLine3D> lines;
                for (int i = 0; i < n; ++i) {
                    QString lbl = (i < 2) ? QStringLiteral("L1-%1").arg(i + 1) : QStringLiteral("L2-%1").arg(i - 1);
                    pts.append(overlayPoint(m_quickMeasurePoints3D[i], lbl));
                }
                if (n >= 2)
                    lines.append(overlayLine(m_quickMeasurePoints3D[0], m_quickMeasurePoints3D[1], QString()));
                if (n >= 4)
                    lines.append(overlayLine(m_quickMeasurePoints3D[2], m_quickMeasurePoints3D[3], QString()));
                buildOverlay3D(pts, lines);
            } else {
                const Eigen::Vector3d& a1 = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& a2 = m_quickMeasurePoints3D[1];
                const Eigen::Vector3d& b1 = m_quickMeasurePoints3D[2];
                const Eigen::Vector3d& b2 = m_quickMeasurePoints3D[3];
                const double len1 = (a2 - a1).norm();
                const double len2 = (b2 - b1).norm();
                const MeasurementSegmentDistance3D closest =
                    MeasurementData::closestPointsBetweenSegments({a1.x(), a1.y(), a1.z()}, {a2.x(), a2.y(), a2.z()},
                                                                  {b1.x(), b1.y(), b1.z()}, {b2.x(), b2.y(), b2.z()});
                const Eigen::Vector3d closestOnLine1(closest.pointOnFirst.x, closest.pointOnFirst.y,
                                                     closest.pointOnFirst.z);
                const Eigen::Vector3d closestOnLine2(closest.pointOnSecond.x, closest.pointOnSecond.y,
                                                     closest.pointOnSecond.z);
                const double dist = closest.distance;
                QString label = tr("间距: %1").arg(dist, 0, 'f', 3);
                Logger::instance().info(tr("3D 快速测量: 两线段最近距离=%1 (线1=%2, 线2=%3)")
                                            .arg(dist, 0, 'f', 3)
                                            .arg(len1, 0, 'f', 3)
                                            .arg(len2, 0, 'f', 3),
                                        "Measurement");
                buildOverlay3D({overlayPoint(a1, QStringLiteral("L1-1")), overlayPoint(a2, QStringLiteral("L1-2")),
                                overlayPoint(b1, QStringLiteral("L2-1")), overlayPoint(b2, QStringLiteral("L2-2"))},
                               {overlayLine(a1, a2, tr("线1: %1").arg(len1, 0, 'f', 3)),
                                overlayLine(b1, b2, tr("线2: %1").arg(len2, 0, 'f', 3)),
                                overlayLine(closestOnLine1, closestOnLine2, label)});
                m_quickMeasurePoints3D.clear();
            }
        }
        // ---- 三点角度 (3D: 3 clicks: vertex + 2 points → angle) ----
        else if (m_quickMeasureType == 3) {
            int n = m_quickMeasurePoints3D.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint3D> pts;
                for (int i = 0; i < n; ++i)
                    pts.append(overlayPoint(m_quickMeasurePoints3D[i], ptLabel(i)));
                buildOverlay3D(pts, {});
            } else {
                const Eigen::Vector3d& v = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& p2 = m_quickMeasurePoints3D[1];
                const Eigen::Vector3d& p3 = m_quickMeasurePoints3D[2];
                const Eigen::Vector3d d1 = p2 - v;
                const Eigen::Vector3d d2 = p3 - v;
                const double dot = d1.dot(d2);
                const double len1 = d1.norm();
                const double len2 = d2.norm();
                const double angleRad = acos(qBound(-1.0, dot / (len1 * len2 + 1e-12), 1.0));
                double angleDeg = angleRad * 180.0 / M_PI;
                QString label = tr("角度: %1°").arg(angleDeg, 0, 'f', 2);
                Logger::instance().info(tr("3D 快速测量: 三点角度 = %1°").arg(angleDeg, 0, 'f', 2), "Measurement");
                buildOverlay3D({overlayPoint(v, QStringLiteral("V")), overlayPoint(p2, QStringLiteral("P2")),
                                overlayPoint(p3, QStringLiteral("P3"))},
                               {overlayLine(v, p2, QString()), overlayLine(v, p3, label)});
                m_quickMeasurePoints3D.clear();
            }
        }
        // ---- 三点拟合圆 (3D: 3 clicks → project to plane, fit circle) ----
        else if (m_quickMeasureType == 4) {
            int n = m_quickMeasurePoints3D.size();
            if (n < 3) {
                QList<MeasurementOverlayPoint3D> pts;
                for (int i = 0; i < n; ++i)
                    pts.append(overlayPoint(m_quickMeasurePoints3D[i], ptLabel(i)));
                buildOverlay3D(pts, {});
            } else {
                const Eigen::Vector3d& p1 = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& p2 = m_quickMeasurePoints3D[1];
                const Eigen::Vector3d& p3 = m_quickMeasurePoints3D[2];
                // 构建局部坐标系: normal = (p2-p1) × (p3-p1)
                Eigen::Vector3d u = p2 - p1;
                const Eigen::Vector3d w = u.cross(p3 - p1);
                if (w.norm() < 1e-6) {
                    Logger::instance().warning(tr("三点共线，无法拟合圆"), "Measurement");
                    buildOverlay3D({overlayPoint(p1, QStringLiteral("P1")), overlayPoint(p2, QStringLiteral("P2")),
                                    overlayPoint(p3, QStringLiteral("P3"))},
                                   {});
                    m_quickMeasurePoints3D.clear();
                } else {
                    u.normalize();
                    const Eigen::Vector3d normal = w.normalized();
                    const Eigen::Vector3d vAxis = normal.cross(u).normalized();
                    // 投影到局部 2D 坐标
                    auto project = [&](const Eigen::Vector3d& p) {
                        const Eigen::Vector3d d = p - p1;
                        return QPointF(d.dot(u), d.dot(vAxis));
                    };
                    QPointF a2 = project(p1);
                    QPointF b2 = project(p2);
                    QPointF c2 = project(p3);
                    double ax = a2.x(), ay = a2.y();
                    double bx = b2.x(), by = b2.y();
                    double cx = c2.x(), cy = c2.y();
                    double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
                    double ux = ((ax * ax + ay * ay) * (by - cy) + (bx * bx + by * by) * (cy - ay) +
                                 (cx * cx + cy * cy) * (ay - by)) /
                                d;
                    double uy = ((ax * ax + ay * ay) * (cx - bx) + (bx * bx + by * by) * (ax - cx) +
                                 (cx * cx + cy * cy) * (bx - ax)) /
                                d;
                    double radius = sqrt(ux * ux + uy * uy);
                    // 圆心在局部坐标系，转回世界坐标
                    const Eigen::Vector3d center = p1 + u * ux + vAxis * uy;
                    double circumference = 2.0 * M_PI * radius;
                    QString label = tr("R=%1, C=%2").arg(radius, 0, 'f', 2).arg(circumference, 0, 'f', 2);
                    Logger::instance().info(
                        tr("3D 快速测量: 拟合圆 半径=%1, 周长=%2").arg(radius, 0, 'f', 3).arg(circumference, 0, 'f', 3),
                        "Measurement");
                    // 用多段线近似圆（在三点所在平面上）
                    QList<MeasurementOverlayLine3D> circleLines3D;
                    const int segments3D = 64;
                    for (int i = 0; i < segments3D; ++i) {
                        double a1 = 2.0 * M_PI * i / segments3D;
                        double a2 = 2.0 * M_PI * (i + 1) / segments3D;
                        const Eigen::Vector3d c1 = center + u * (radius * cos(a1)) + vAxis * (radius * sin(a1));
                        const Eigen::Vector3d c2 = center + u * (radius * cos(a2)) + vAxis * (radius * sin(a2));
                        circleLines3D.append(overlayLine(c1, c2, (i == 0) ? label : QString()));
                    }
                    buildOverlay3D({overlayPoint(p1, QStringLiteral("P1")), overlayPoint(p2, QStringLiteral("P2")),
                                    overlayPoint(p3, QStringLiteral("P3")), overlayPoint(center, QStringLiteral("C"))},
                                   circleLines3D);
                    m_quickMeasurePoints3D.clear();
                }
            }
        }
        // ---- 矩形面积 (3D: 2 clicks → 宽/高/面积, 用 X/Y 分量) ----
        else if (m_quickMeasureType == 5) {
            if (m_quickMeasurePoints3D.size() == 1) {
                buildOverlay3D({overlayPoint(m_quickMeasurePoints3D[0], ptLabel(0))}, {});
            } else if (m_quickMeasurePoints3D.size() >= 2) {
                const Eigen::Vector3d& a = m_quickMeasurePoints3D[0];
                const Eigen::Vector3d& b = m_quickMeasurePoints3D[1];
                double w = std::abs(b.x() - a.x());
                double h = std::abs(b.y() - a.y());
                double area = w * h;
                QString label = tr("W=%1, H=%2, A=%3").arg(w, 0, 'f', 2).arg(h, 0, 'f', 2).arg(area, 0, 'f', 2);
                Logger::instance().info(tr("3D 快速测量: 矩形 宽=%1, 高=%2, 面积=%3")
                                            .arg(w, 0, 'f', 3)
                                            .arg(h, 0, 'f', 3)
                                            .arg(area, 0, 'f', 3),
                                        "Measurement");
                buildOverlay3D({overlayPoint(a, QStringLiteral("P1")), overlayPoint(b, QStringLiteral("P2"))},
                               {overlayLine(a, b, label)});
                m_quickMeasurePoints3D.clear();
            }
        }
        return;
    }

    QString instanceId;
    IModule* mod = measurementInputForPicking(instanceId);
    if (!mod) {
        QGuiApplication::clipboard()->setText(
            QString("%1,%2,%3").arg(x, 0, 'f', 2).arg(y, 0, 'f', 2).arg(z, 0, 'f', 2));
        Logger::instance().info(QString("3D pick: (%1, %2, %3) — no active MeasurementInput")
                                    .arg(x, 0, 'f', 3)
                                    .arg(y, 0, 'f', 3)
                                    .arg(z, 0, 'f', 3),
                                "Picking");
        return;
    }
    if (RunEngine::instance().isBusy() && instanceId != m_pendingMeasurementInputId) {
        rejectBusyFlowEdit(tr("拾取测量输入"));
        return;
    }

    QJsonObject params = mod->currentParams();
    const QString mode = params["mode"].toString("point_pair");
    const int cursor = m_measurementPickCursor.value(instanceId, 0);
    Project* project = ProjectManager::instance().currentProject();
    const QJsonArray newPoint = pointArray3D(x, y, z);
    auto finishPick = [&]() { finishMeasurementPick(instanceId, mod->currentParams(), true); };

    if (mode == "point_plane") {
        const int step = cursor % 4;
        if (step == 0) {
            mod->setParam("point", newPoint);
            if (project)
                project->setModuleParam(instanceId, "point", newPoint);
            Logger::instance().info(
                QString("3D pick: point set to (%1, %2, %3)").arg(x, 0, 'f', 3).arg(y, 0, 'f', 3).arg(z, 0, 'f', 3),
                "Picking");
        } else {
            QJsonArray plane = updatedPlaneArray(params["plane"].toArray(), newPoint, step - 1);
            mod->setParam("plane", plane);
            if (project)
                project->setModuleParam(instanceId, "plane", plane);
            Logger::instance().info(QString("3D pick: plane p%1 set to (%2, %3, %4)")
                                        .arg(step)
                                        .arg(x, 0, 'f', 3)
                                        .arg(y, 0, 'f', 3)
                                        .arg(z, 0, 'f', 3),
                                    "Picking");
        }
        m_measurementPickCursor[instanceId] = (step + 1) % 4;
        finishPick();
        return;
    }

    if (mode == "line_pair") {
        const int step = cursor % 4;
        const QString key = step < 2 ? QStringLiteral("line1") : QStringLiteral("line2");
        const bool firstPoint = (step % 2) == 0;
        QJsonArray line = updatedLineArray(params[key].toArray(), QPointF(x, y), firstPoint);
        mod->setParam(key, line);
        if (project)
            project->setModuleParam(instanceId, key, line);
        Logger::instance().info(QString("3D pick: %1 p%2 set to (%3, %4, z=0; input z %5 ignored)")
                                    .arg(key)
                                    .arg(firstPoint ? 1 : 2)
                                    .arg(x, 0, 'f', 3)
                                    .arg(y, 0, 'f', 3)
                                    .arg(z, 0, 'f', 3),
                                "Picking");
        mod->setParam("pick_coordinate_frame", QStringLiteral("Unspecified"));
        if (project)
            project->setModuleParam(instanceId, "pick_coordinate_frame", QStringLiteral("Unspecified"));
        m_measurementPickCursor[instanceId] = (step + 1) % 4;
        finishPick();
        return;
    }

    if (mode == "point_line") {
        const int step = cursor % 3;
        if (step == 0) {
            mod->setParam("point", newPoint);
            if (project)
                project->setModuleParam(instanceId, "point", newPoint);
            Logger::instance().info(
                QString("3D pick: point set to (%1, %2, %3)").arg(x, 0, 'f', 3).arg(y, 0, 'f', 3).arg(z, 0, 'f', 3),
                "Picking");
        } else {
            QJsonArray line = updatedLineArray(params["line"].toArray(), QPointF(x, y), step == 1);
            mod->setParam("line", line);
            if (project)
                project->setModuleParam(instanceId, "line", line);
            Logger::instance().info(QString("3D pick: line p%1 set to (%2, %3, z=0; input z %4 ignored)")
                                        .arg(step)
                                        .arg(x, 0, 'f', 3)
                                        .arg(y, 0, 'f', 3)
                                        .arg(z, 0, 'f', 3),
                                    "Picking");
        }
        mod->setParam("pick_coordinate_frame", QStringLiteral("Unspecified"));
        if (project)
            project->setModuleParam(instanceId, "pick_coordinate_frame", QStringLiteral("Unspecified"));
        m_measurementPickCursor[instanceId] = (step + 1) % 3;
        finishPick();
        return;
    }

    const bool setFirst = (cursor % 2) == 0;
    if (setFirst) {
        mod->setParam("point1", newPoint);
        if (project)
            project->setModuleParam(instanceId, "point1", newPoint);
        Logger::instance().info(
            QString("3D pick: point1 set to (%1, %2, %3)").arg(x, 0, 'f', 3).arg(y, 0, 'f', 3).arg(z, 0, 'f', 3),
            "Picking");
    } else {
        mod->setParam("point2", newPoint);
        if (project)
            project->setModuleParam(instanceId, "point2", newPoint);
        Logger::instance().info(
            QString("3D pick: point2 set to (%1, %2, %3)").arg(x, 0, 'f', 3).arg(y, 0, 'f', 3).arg(z, 0, 'f', 3),
            "Picking");
    }
    m_measurementPickCursor[instanceId] = (cursor + 1) % 2;
    finishPick();
}

void MainWindow::addMeasurementConfigAction(QVBoxLayout* layout, const QString& consumerModuleId,
                                            const QString& consumerInstanceId, QDialog* dialog) {
    const QString mode = measurementInputModeForConsumer(consumerModuleId);
    if (mode.isEmpty() || !layout || !dialog) {
        return;
    }

    QGroupBox* group = new QGroupBox(tr("测量元素"));
    group->setObjectName("MeasurementInputActionGroup");
    QVBoxLayout* groupLayout = new QVBoxLayout(group);
    groupLayout->setContentsMargins(10, 8, 10, 10);
    groupLayout->setSpacing(8);

    QLabel* label = new QLabel(tr("需要输入：%1").arg(measurementInputModeText(mode)), group);
    label->setWordWrap(true);
    groupLayout->addWidget(label);

    QPushButton* button = new QPushButton(tr("添加测量输入并开始拾取"), group);
    button->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Add, 16, QColor("#2563EB")));
    button->setObjectName("MeasurementInputSetupButton");
    button->setProperty("measurementInputMode", mode);
    button->setMinimumHeight(qMax(30, button->fontMetrics().height() + 10));
    groupLayout->addWidget(button);

    connect(button, &QPushButton::clicked, this, [this, mode, consumerInstanceId, dialog]() {
        const QString inputId = ensureMeasurementInputForMode(mode, consumerInstanceId);
        if (inputId.isEmpty()) {
            QMessageBox::warning(this, tr("测量输入不可用"), tr("无法创建测量输入插件，请先同步并重启插件。"));
            return;
        }
        Logger::instance().info(tr("已创建测量输入：%1，开始在视图中拾取元素").arg(inputId), "Config");
        dialog->accept();
    });

    layout->addWidget(group);
}

QString MainWindow::ensureMeasurementInputForMode(const QString& mode, const QString& consumerInstanceId) {
    if (mode.isEmpty() || rejectBusyFlowEdit(tr("创建测量输入"))) {
        return QString();
    }

    PluginManager& pm = PluginManager::instance();
    if (!pm.isPluginLoaded(QStringLiteral("MeasurementInput")) && !pm.loadPlugin(QStringLiteral("MeasurementInput"))) {
        return QString();
    }

    Project* project = ProjectManager::instance().currentProject();
    if (!project) {
        return QString();
    }

    const QString baseId = consumerInstanceId.isEmpty() ? QStringLiteral("measurement_input")
                                                        : QStringLiteral("%1_input").arg(consumerInstanceId);
    QString instanceId = baseId;
    int counter = 1;
    while (project->findModule(instanceId) || m_processTreeController->containsInstance(instanceId)) {
        instanceId = QStringLiteral("%1_%2").arg(baseId).arg(counter++);
    }

    ModuleInstance inst;
    inst.id = instanceId;
    inst.moduleId = QStringLiteral("MeasurementInput");
    inst.name = toolDisplayName(QStringLiteral("MeasurementInput"), tr("测量输入"));
    inst.params["mode"] = mode;
    inst.params["awaitUserPick"] = true;

    int insertRow = m_processTreeController->topLevelItemCount();
    if (m_processTreeController->containsInstance(consumerInstanceId)) {
        const int consumerRow =
            m_processTreeController->indexOfTopLevelItem(m_processTreeController->instanceItem(consumerInstanceId));
        if (consumerRow >= 0) {
            insertRow = consumerRow;
        }
    }

    project->addModule(inst);
    project->moveModule(instanceId, insertRow);

    const ModuleInstance* consumerInstance = project->findModule(consumerInstanceId);
    IModule* consumerModule = m_flowModules.value(consumerInstanceId, nullptr);
    const QList<PortSpec> consumerPorts =
        consumerModule ? consumerModule->inputPorts()
                       : (consumerInstance ? pm.pluginInfo(consumerInstance->moduleId).inputPorts : QList<PortSpec>{});
    const QList<PortSpec> inputPorts = pm.pluginInfo(QStringLiteral("MeasurementInput")).outputPorts;
    for (const PortSpec& consumerPort : consumerPorts) {
        if (!consumerPort.required)
            continue;
        bool provided = false;
        for (const PortSpec& inputPort : inputPorts) {
            if (inputPort.id == consumerPort.id) {
                provided = true;
                break;
            }
        }
        if (!provided)
            continue;
        ModuleConnection connection;
        connection.fromModuleId = instanceId;
        connection.toModuleId = consumerInstanceId;
        connection.fromPort = consumerPort.id;
        connection.toPort = consumerPort.id;
        connection.edgeType = QStringLiteral("data");
        project->addConnection(connection);
    }

    QTreeWidgetItem* inputItem = m_processTreeController->instanceItem(instanceId);
    if (inputItem) {
        const int currentRow = m_processTreeController->indexOfTopLevelItem(inputItem);
        if (currentRow >= 0 && currentRow != insertRow) {
            m_processTreeController->takeTopLevelItem(currentRow);
            m_processTreeController->insertTopLevelItem(insertRow, inputItem);
        }
        m_processTreeController->setCurrentItem(inputItem);
    }
    selectModule(instanceId, true, true);

    m_activeMeasurementInputId = instanceId;
    m_measurementPickCursor[instanceId] = 0;
    m_measurementPickCount[instanceId] = 0;
    m_modulesNeedSync = true;
    return instanceId;
}

void MainWindow::onQuickMeasure() {
    if (m_agentQuickMeasurement.status == QLatin1String("awaiting_user_input")) {
        QString reason;
        const QString terminalStatus =
            agentQuickMeasurementTargetStillValid(&reason) ? QStringLiteral("cancelled") : QStringLiteral("expired");
        cancelAgentQuickMeasurement(
            terminalStatus, terminalStatus == QLatin1String("cancelled") ? QStringLiteral("CANCELLED_BY_GUI") : reason);
        if (m_quickMeasureAction)
            m_quickMeasureAction->setChecked(false);
        return;
    }
    if (m_quickMeasureActive) {
        m_quickMeasureActive = false;
        for (const QMetaObject::Connection& connection : m_guiQuickMeasureRoiConnections)
            QObject::disconnect(connection);
        m_guiQuickMeasureRoiConnections.clear();
        m_quickMeasurePoints.clear();
        for (ViewportWidget* vp : m_displayManager->allViewports()) {
            if (vp) {
                vp->unsetCursor();
                vp->setPickMode(false);
                // 退出矩形 ROI 模式
                if (HImageWidget* iw = vp->imageWidget()) {
                    iw->setRoiMode(RoiType::None);
                    iw->clearRois();
                }
            }
        }
        clearMeasurementOverlays();
        if (m_quickMeasureAction)
            m_quickMeasureAction->setChecked(false);
        return;
    }

    // 弹出测量类型选择菜单
    QMenu menu(this);
    menu.addAction(tr("两点距离"))->setData(0);
    menu.addAction(tr("点到线距离"))->setData(1);
    menu.addAction(tr("两线段间距"))->setData(2);
    menu.addAction(tr("三点角度"))->setData(3);
    menu.addAction(tr("三点拟合圆"))->setData(4);
    menu.addAction(tr("矩形面积"))->setData(5);

    QAction* sel = menu.exec(QCursor::pos());
    if (!sel) {
        if (m_quickMeasureAction)
            m_quickMeasureAction->setChecked(false);
        return;
    }

    int type = sel->data().toInt();
    m_quickMeasureActive = true;
    m_quickMeasureType = type;
    m_quickMeasurePoints.clear();
    m_quickMeasurePoints3D.clear();
    for (const QMetaObject::Connection& connection : m_guiQuickMeasureRoiConnections)
        QObject::disconnect(connection);
    m_guiQuickMeasureRoiConnections.clear();
    if (m_quickMeasureAction)
        m_quickMeasureAction->setChecked(true);

    for (ViewportWidget* vp : m_displayManager->allViewports()) {
        if (!vp)
            continue;
        vp->setPickMode(true);
        if (type == 5) {
            // 矩形面积：进入 ROI 拖拽模式
            vp->setCursor(Qt::CrossCursor);
            if (HImageWidget* iw = vp->imageWidget()) {
                iw->clearRois();
                iw->setRoiMode(RoiType::Rectangle1);
                // 连接 roiCreated 信号（UniqueConnection 防重复）
                m_guiQuickMeasureRoiConnections.append(
                    connect(iw, &HImageWidget::roiCreated, this, [this](const RoiData& roi) {
                        if (!m_quickMeasureActive || m_quickMeasureType != 5)
                            return;
                        QPointF a(roi.x1, roi.y1);
                        QPointF b(roi.x2, roi.y2);
                        double w = std::abs(b.x() - a.x());
                        double h = std::abs(b.y() - a.y());
                        double area = w * h;
                        QPointF tl(qMin(a.x(), b.x()), qMin(a.y(), b.y()));
                        QPointF br(qMax(a.x(), b.x()), qMax(a.y(), b.y()));
                        QPointF topRight(br.x(), tl.y());
                        QPointF botLeft(tl.x(), br.y());
                        QString label = tr("W=%1, H=%2, A=%3").arg(w, 0, 'f', 2).arg(h, 0, 'f', 2).arg(area, 0, 'f', 2);
                        Logger::instance().info(tr("快速测量: 矩形 宽=%1, 高=%2, 面积=%3")
                                                    .arg(w, 0, 'f', 3)
                                                    .arg(h, 0, 'f', 3)
                                                    .arg(area, 0, 'f', 3),
                                                "Measurement");
                        // 清除 ROI 绘制，改用测量 overlay 显示
                        if (HImageWidget* iw2 = qobject_cast<HImageWidget*>(sender())) {
                            iw2->clearRois();
                        }
                        for (ViewportWidget* vp2 : m_displayManager->allViewports()) {
                            if (HImageWidget* iw3 = vp2 ? vp2->imageWidget() : nullptr) {
                                if (iw3->hasImage()) {
                                    iw3->setMeasurementOverlay({{tl, QStringLiteral("TL")}, {br, QStringLiteral("BR")}},
                                                               {{tl, topRight, QString()},
                                                                {topRight, br, QString()},
                                                                {br, botLeft, QString()},
                                                                {botLeft, tl, label}});
                                }
                            }
                        }
                    }));
            }
        } else {
            // 其他类型：点击拾取模式
            vp->setCursor(Qt::CrossCursor);
        }
    }

    QStringList labels = {tr("两点距离"), tr("点到线距离"), tr("两线段间距"),
                          tr("三点角度"), tr("三点拟合圆"), tr("矩形面积")};
    Logger::instance().info(tr("快速测量：%1").arg(labels[type]), "Measurement");
}

} // namespace DeepLux
