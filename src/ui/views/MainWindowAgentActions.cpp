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
#include "core/agent/AgentToolImage.h"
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

QJsonObject MainWindow::activeAnnotationMaskConfirmationSnapshot(const QJsonObject& params) const {
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return {{QStringLiteral("available"), false}, {QStringLiteral("params"), params}};
    const QImage image = m_samAnnotatorDialog->imageSnapshot();
    const QJsonObject sessionJson = m_samAnnotatorDialog->session().toJson();
    const QByteArray sessionBytes = QJsonDocument(sessionJson).toJson(QJsonDocument::Compact);
    const QString sessionDigest =
        QString::fromLatin1(QCryptographicHash::hash(sessionBytes, QCryptographicHash::Sha256).toHex());
    return {{QStringLiteral("available"), !image.isNull()},
            {QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this))},
            {QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId())},
            {QStringLiteral("imageWidth"), image.width()},
            {QStringLiteral("imageHeight"), image.height()},
            {QStringLiteral("imageDigest"), AnnotationSession::computeImageDigest(image)},
            {QStringLiteral("sessionDigest"), sessionDigest},
            {QStringLiteral("params"), params}};
}

QJsonObject MainWindow::activeAnnotationCategoryConfirmationSnapshot(const QJsonObject& params) const {
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return {{QStringLiteral("available"), false}, {QStringLiteral("params"), params}};
    const QByteArray sessionBytes =
        QJsonDocument(m_samAnnotatorDialog->session().toJson()).toJson(QJsonDocument::Compact);
    const QByteArray categoriesBytes =
        QJsonDocument(QJsonArray::fromStringList(m_samAnnotatorDialog->categories())).toJson(QJsonDocument::Compact);
    return {{QStringLiteral("available"), true},
            {QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this))},
            {QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId())},
            {QStringLiteral("sessionDigest"),
             QString::fromLatin1(QCryptographicHash::hash(sessionBytes, QCryptographicHash::Sha256).toHex())},
            {QStringLiteral("categoriesDigest"),
             QString::fromLatin1(QCryptographicHash::hash(categoriesBytes, QCryptographicHash::Sha256).toHex())},
            {QStringLiteral("params"), params}};
}

QJsonObject MainWindow::activeAnnotationPromptCancelConfirmationSnapshot(const QJsonObject& params) const {
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return {{QStringLiteral("available"), false}, {QStringLiteral("params"), params}};
    const QByteArray sessionBytes =
        QJsonDocument(m_samAnnotatorDialog->session().toJson()).toJson(QJsonDocument::Compact);
    QJsonObject snapshot{
        {QStringLiteral("available"), true},
        {QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this))},
        {QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId())},
        {QStringLiteral("sessionDigest"),
         QString::fromLatin1(QCryptographicHash::hash(sessionBytes, QCryptographicHash::Sha256).toHex())},
        {QStringLiteral("params"), params}};
    const QJsonObject promptState = m_samAnnotatorDialog->agentPromptStateSnapshot();
    for (const QString& key : {QStringLiteral("promptGeneration"), QStringLiteral("requestId"),
                               QStringLiteral("predictionInFlight"), QStringLiteral("stateDigest")})
        snapshot.insert(key, promptState.value(key));
    return snapshot;
}

QJsonObject MainWindow::activeAnnotationSessionSaveConfirmationSnapshot(const QJsonObject& params) const {
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return {{QStringLiteral("available"), false}, {QStringLiteral("params"), params}};
    const AnnotationSession currentSession = m_samAnnotatorDialog->session();
    const QByteArray sessionBytes = QJsonDocument(currentSession.toJson()).toJson(QJsonDocument::Compact);
    const QImage image = m_samAnnotatorDialog->imageSnapshot();
    const QString outputPath = params.value(QStringLiteral("outputPath")).toString();
    return {{QStringLiteral("available"), true},
            {QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this))},
            {QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId())},
            {QStringLiteral("sessionDigest"),
             QString::fromLatin1(QCryptographicHash::hash(sessionBytes, QCryptographicHash::Sha256).toHex())},
            {QStringLiteral("imageDigest"), AnnotationSession::computeImageDigest(image)},
            {QStringLiteral("objectCount"), currentSession.annotations.size()},
            {QStringLiteral("outputTarget"),
             AnnotationSessionExport::newOutputTargetSnapshot(outputPath, QStringLiteral(".deeplux-anno.json"))},
            {QStringLiteral("params"), params}};
}

QJsonObject MainWindow::activeAnnotationSessionOpenConfirmationSnapshot(const QJsonObject& params) const {
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return {{QStringLiteral("error"), QStringLiteral("The SAM annotation dialog is not open")},
                {QStringLiteral("errorCode"), QStringLiteral("SAM_DIALOG_NOT_OPEN")},
                {QStringLiteral("retryable"), false}};
    const QString sessionPath = params.value(QStringLiteral("sessionPath")).toString();
    AnnotationSessionOpenCandidate candidate;
    QString errorCode;
    QString errorMessage;
    if (!AnnotationSessionOpen::capture(sessionPath, &candidate, &errorCode, &errorMessage))
        return {{QStringLiteral("error"), errorMessage},
                {QStringLiteral("errorCode"), errorCode},
                {QStringLiteral("retryable"), false}};

    const QByteArray currentSession =
        QJsonDocument(m_samAnnotatorDialog->session().toJson()).toJson(QJsonDocument::Compact);
    const QImage currentImage = m_samAnnotatorDialog->imageSnapshot();
    QJsonObject snapshot = candidate.snapshot;
    snapshot.insert(QStringLiteral("available"), true);
    snapshot.insert(QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this)));
    snapshot.insert(QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId()));
    snapshot.insert(QStringLiteral("activeSessionDigest"),
                    QString::fromLatin1(QCryptographicHash::hash(currentSession, QCryptographicHash::Sha256).toHex()));
    snapshot.insert(QStringLiteral("activeImageDigest"), AnnotationSession::computeImageDigest(currentImage));
    snapshot.insert(QStringLiteral("params"), params);
    return snapshot;
}

QJsonObject MainWindow::executeAgentActiveAnnotationAction(const QString& toolName, const QJsonObject& params) {
    auto error = [](const QString& message, const QString& code) {
        return QJsonObject{{QStringLiteral("error"), message},
                           {QStringLiteral("errorCode"), code},
                           {QStringLiteral("retryable"), false}};
    };
    if (QThread::currentThread() != thread())
        return error(QStringLiteral("SAM annotation GUI action must run on the owner thread"),
                     QStringLiteral("THREAD_AFFINITY"));
    if (toolName == QLatin1String("__sam_mask_edit_confirmation_snapshot"))
        return activeAnnotationMaskConfirmationSnapshot(params);
    if (toolName == QLatin1String("__sam_category_edit_confirmation_snapshot"))
        return activeAnnotationCategoryConfirmationSnapshot(params);
    if (toolName == QLatin1String("__sam_prompt_cancel_confirmation_snapshot"))
        return activeAnnotationPromptCancelConfirmationSnapshot(params);
    if (toolName == QLatin1String("__sam_session_save_confirmation_snapshot"))
        return activeAnnotationSessionSaveConfirmationSnapshot(params);
    if (toolName == QLatin1String("__sam_session_open_confirmation_snapshot"))
        return activeAnnotationSessionOpenConfirmationSnapshot(params);
    if (!m_samAnnotatorDialog || !m_samAnnotatorDialog->isVisible())
        return error(QStringLiteral("The SAM annotation dialog is not open"), QStringLiteral("SAM_DIALOG_NOT_OPEN"));
    if (toolName == QLatin1String("__sam_session_save_preflight") ||
        toolName == QLatin1String("save_active_annotation_session")) {
        if (params.keys() != QStringList{QStringLiteral("outputPath")})
            return error(QStringLiteral("Expected only an absolute outputPath"), QStringLiteral("INVALID_PARAM"));
        const QJsonValue outputPathValue = params.value(QStringLiteral("outputPath"));
        const QString outputPath = outputPathValue.toString();
        if (!outputPathValue.isString() || outputPath.trimmed().isEmpty() || outputPath.toUtf8().size() > 4096 ||
            !QFileInfo(outputPath).isAbsolute())
            return error(QStringLiteral("outputPath must be an absolute path of at most 4096 UTF-8 bytes"),
                         QStringLiteral("INVALID_PARAM"));
        const AnnotationSession currentSession = m_samAnnotatorDialog->session();
        if (m_samAnnotatorDialog->imageSnapshot().isNull())
            return error(QStringLiteral("The active SAM dialog has no valid image"), QStringLiteral("NO_IMAGE"));
        if (currentSession.annotations.isEmpty())
            return error(QStringLiteral("The active SAM session has no confirmed annotations"),
                         QStringLiteral("NO_ANNOTATIONS"));
        const QJsonObject snapshot = activeAnnotationSessionSaveConfirmationSnapshot(params);
        QJsonObject target = snapshot.value(QStringLiteral("outputTarget")).toObject();
        if (!target.value(QStringLiteral("suffixValid")).toBool())
            return error(QStringLiteral("outputPath must end in .deeplux-anno.json"), QStringLiteral("INVALID_PARAM"));
        if (target.value(QStringLiteral("pathBytes")).toInt() > 4096 ||
            !target.value(QStringLiteral("parentIdentityAvailable")).toBool() ||
            !target.value(QStringLiteral("parentWritable")).toBool())
            return error(QStringLiteral("The output parent must exist and be writable"),
                         QStringLiteral("PRECONDITION_FAILED"));
        if (target.value(QStringLiteral("targetState")).toString() != QLatin1String("absent") ||
            target.value(QStringLiteral("outputIsSymlink")).toBool())
            return error(QStringLiteral("The output target already exists"), QStringLiteral("OUTPUT_EXISTS"));
        if (toolName == QLatin1String("__sam_session_save_preflight"))
            return {};

        const QByteArray bytes = QJsonDocument(currentSession.toJson()).toJson(QJsonDocument::Indented);
        if (bytes.isEmpty() || bytes.size() > 64LL * 1024 * 1024)
            return error(QStringLiteral("The active annotation session exceeds the 64 MiB output limit"),
                         QStringLiteral("OUTPUT_LIMIT_EXCEEDED"));
        const QJsonObject approvedSnapshot =
            AgentController::instance().confirmedActiveAnnotationSessionSaveSnapshot(outputPath);
        if (approvedSnapshot.isEmpty() || approvedSnapshot != snapshot)
            return error(QStringLiteral("The approved active session or output target changed"),
                         QStringLiteral("CONFIRMATION_EXPIRED"));
        target = approvedSnapshot.value(QStringLiteral("outputTarget")).toObject();
        QString errorCode;
        if (!AnnotationSessionExport::publishSessionBytesNoReplace(outputPath, QStringLiteral(".deeplux-anno.json"),
                                                                   target, bytes, &errorCode)) {
            const QString code = errorCode.isEmpty() ? QStringLiteral("FILE_WRITE_FAILED") : errorCode;
            return error(QStringLiteral("The active annotation session could not be saved"), code);
        }
        const QString savedPath = target.value(QStringLiteral("outputCanonicalParent")).toString() + QLatin1Char('/') +
                                  target.value(QStringLiteral("outputFileName")).toString();
        return {{QStringLiteral("status"), QStringLiteral("saved")},
                {QStringLiteral("outputPath"), QDir::cleanPath(savedPath)},
                {QStringLiteral("bytes"), bytes.size()},
                {QStringLiteral("sha256"),
                 QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())},
                {QStringLiteral("objectCount"), currentSession.annotations.size()}};
    }
    if (toolName == QLatin1String("__sam_session_open_preflight") ||
        toolName == QLatin1String("open_active_annotation_session")) {
        if (params.keys() != QStringList{QStringLiteral("sessionPath")})
            return error(QStringLiteral("Expected only an absolute sessionPath"), QStringLiteral("INVALID_PARAM"));
        const QJsonValue pathValue = params.value(QStringLiteral("sessionPath"));
        const QString sessionPath = pathValue.toString();
        if (!pathValue.isString() || sessionPath.trimmed().isEmpty() || sessionPath.toUtf8().size() > 4096 ||
            !QFileInfo(sessionPath).isAbsolute() ||
            !sessionPath.endsWith(QStringLiteral(".deeplux-anno.json"), Qt::CaseInsensitive))
            return error(
                QStringLiteral("sessionPath must be an absolute .deeplux-anno.json path of at most 4096 bytes"),
                QStringLiteral("INVALID_PARAM"));

        AnnotationSessionOpenCandidate candidate;
        QString errorCode;
        QString errorMessage;
        if (!AnnotationSessionOpen::capture(sessionPath, &candidate, &errorCode, &errorMessage))
            return error(errorMessage, errorCode);
        if (toolName == QLatin1String("__sam_session_open_preflight"))
            return {};

        const QByteArray currentSession =
            QJsonDocument(m_samAnnotatorDialog->session().toJson()).toJson(QJsonDocument::Compact);
        const QImage visibleImage = m_samAnnotatorDialog->imageSnapshot();
        QJsonObject currentSnapshot = candidate.snapshot;
        currentSnapshot.insert(QStringLiteral("available"), true);
        currentSnapshot.insert(QStringLiteral("ownerIdentity"), QString::number(reinterpret_cast<quintptr>(this)));
        currentSnapshot.insert(QStringLiteral("dialogIdentity"), QString::number(m_samAnnotatorDialog->instanceId()));
        currentSnapshot.insert(
            QStringLiteral("activeSessionDigest"),
            QString::fromLatin1(QCryptographicHash::hash(currentSession, QCryptographicHash::Sha256).toHex()));
        currentSnapshot.insert(QStringLiteral("activeImageDigest"),
                               AnnotationSession::computeImageDigest(visibleImage));
        currentSnapshot.insert(QStringLiteral("params"), params);
        const QJsonObject approvedSnapshot =
            AgentController::instance().confirmedActiveAnnotationSessionOpenSnapshot(sessionPath);
        if (approvedSnapshot.isEmpty() || approvedSnapshot != currentSnapshot)
            return error(QStringLiteral("The approved session, image, or SAM dialog changed"),
                         QStringLiteral("CONFIRMATION_EXPIRED"));

        const QImage imageCandidate = candidate.imageBound ? candidate.boundImage : visibleImage;
        if (!m_samAnnotatorDialog->openAgentAnnotationSessionSnapshot(
                candidate.session, imageCandidate, candidate.imageBound, candidate.legacyImageBindingUnverified,
                candidate.sessionPath, &errorMessage))
            return error(errorMessage.isEmpty() ? QStringLiteral("The SAM session could not be opened") : errorMessage,
                         QStringLiteral("SESSION_OPEN_FAILED"));
        return {{QStringLiteral("status"), QStringLiteral("opened")},
                {QStringLiteral("sessionPath"), candidate.sessionPath},
                {QStringLiteral("objectCount"), candidate.session.annotations.size()},
                {QStringLiteral("imageWidth"), candidate.session.imageWidth},
                {QStringLiteral("imageHeight"), candidate.session.imageHeight},
                {QStringLiteral("imageBound"), candidate.imageBound},
                {QStringLiteral("legacyImageBindingUnverified"), candidate.legacyImageBindingUnverified}};
    }
    const bool requiresImage = toolName == QLatin1String("list_active_annotation_objects") ||
                               toolName == QLatin1String("__sam_mask_edit_preflight") ||
                               toolName == QLatin1String("edit_active_annotation_masks");
    if (requiresImage && m_samAnnotatorDialog->imageSnapshot().isNull())
        return error(QStringLiteral("The active SAM dialog has no image"), QStringLiteral("NO_IMAGE"));

    if (toolName == QLatin1String("list_active_annotation_objects")) {
        for (const QString& key : params.keys()) {
            if (key != QLatin1String("offset") && key != QLatin1String("limit"))
                return error(QStringLiteral("Unknown parameter: %1").arg(key), QStringLiteral("INVALID_PARAM"));
        }
        const QJsonValue offsetValue = params.value(QStringLiteral("offset"));
        const QJsonValue limitValue = params.value(QStringLiteral("limit"));
        const int offset = offsetValue.isUndefined() ? 0 : offsetValue.toInt(-1);
        const int limit = limitValue.isUndefined() ? 20 : limitValue.toInt(-1);
        if ((!offsetValue.isUndefined() &&
             (!offsetValue.isDouble() || offsetValue.toDouble() != offset || offset < 0)) ||
            (!limitValue.isUndefined() &&
             (!limitValue.isDouble() || limitValue.toDouble() != limit || limit < 1 || limit > 50)))
            return error(QStringLiteral("offset or limit is outside the allowed range"),
                         QStringLiteral("INVALID_PARAM"));
        return m_samAnnotatorDialog->listAgentAnnotationObjects(offset, limit);
    }
    if (toolName == QLatin1String("__sam_mask_edit_preflight")) {
        const QJsonObject preflight = m_samAnnotatorDialog->applyAgentMaskEdit(params, true);
        const QString status = preflight.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("ready") || status == QLatin1String("unchanged"))
            return {};
        return preflight;
    }
    if (toolName == QLatin1String("edit_active_annotation_masks"))
        return m_samAnnotatorDialog->applyAgentMaskEdit(params);
    if (toolName == QLatin1String("list_active_annotation_categories")) {
        for (const QString& key : params.keys()) {
            if (key != QLatin1String("offset") && key != QLatin1String("limit"))
                return error(QStringLiteral("Unknown parameter: %1").arg(key), QStringLiteral("INVALID_PARAM"));
        }
        const QJsonValue offsetValue = params.value(QStringLiteral("offset"));
        const QJsonValue limitValue = params.value(QStringLiteral("limit"));
        const int offset = offsetValue.isUndefined() ? 0 : offsetValue.toInt(-1);
        const int limit = limitValue.isUndefined() ? 20 : limitValue.toInt(-1);
        if ((!offsetValue.isUndefined() &&
             (!offsetValue.isDouble() || offsetValue.toDouble() != offset || offset < 0)) ||
            (!limitValue.isUndefined() &&
             (!limitValue.isDouble() || limitValue.toDouble() != limit || limit < 1 || limit > 50)))
            return error(QStringLiteral("offset or limit is outside the allowed range"),
                         QStringLiteral("INVALID_PARAM"));
        return m_samAnnotatorDialog->listAgentAnnotationCategories(offset, limit);
    }
    if (toolName == QLatin1String("get_active_annotation_prompt_status") ||
        toolName == QLatin1String("cancel_active_annotation_prompt") ||
        toolName == QLatin1String("__sam_prompt_cancel_preflight")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This SAM prompt action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));
        if (toolName == QLatin1String("get_active_annotation_prompt_status"))
            return m_samAnnotatorDialog->agentPromptStatus();
        if (toolName == QLatin1String("__sam_prompt_cancel_preflight"))
            return {};
        return m_samAnnotatorDialog->cancelAgentPrompt();
    }
    if (toolName == QLatin1String("__sam_category_edit_preflight")) {
        const QJsonObject preflight = m_samAnnotatorDialog->applyAgentCategoryEdit(params, true);
        const QString status = preflight.value(QStringLiteral("status")).toString();
        if (status == QLatin1String("ready") || status == QLatin1String("unchanged"))
            return {};
        return preflight;
    }
    if (toolName == QLatin1String("edit_active_annotation_categories"))
        return m_samAnnotatorDialog->applyAgentCategoryEdit(params);
    return error(QStringLiteral("Unsupported active annotation action"), QStringLiteral("UNKNOWN_TOOL"));
}

QJsonObject MainWindow::executeAgentDataSourceViewAction(const QString& toolName, const QJsonObject& params) {
    auto error = [](const QString& message, const QString& code) {
        return QJsonObject{{QStringLiteral("error"), message},
                           {QStringLiteral("errorCode"), code},
                           {QStringLiteral("retryable"), false}};
    };
    if (QThread::currentThread() != thread())
        return error(QStringLiteral("Data source GUI action must run on the main window thread"),
                     QStringLiteral("THREAD_AFFINITY"));

    if (toolName == QLatin1String("save_viewport_snapshot_for_user")) {
        if (params.size() != 1 || !params.value(QStringLiteral("viewportId")).isString() ||
            params.value(QStringLiteral("viewportId")).toString().trimmed().isEmpty())
            return error(QStringLiteral("A single non-empty viewportId is required"), QStringLiteral("INVALID_PARAM"));
        const QString viewportId = params.value(QStringLiteral("viewportId")).toString();
        ViewportWidget* viewport = m_displayManager ? m_displayManager->viewport(viewportId) : nullptr;
        if (!viewport)
            return error(QStringLiteral("The requested viewport is not available"),
                         QStringLiteral("VIEWPORT_NOT_FOUND"));

        const QJsonObject result = viewport->saveSnapshotForUser();
        if (result.value(QStringLiteral("status")) == QLatin1String("saved"))
            Logger::instance().info(QStringLiteral("Agent saved a viewport snapshot"), "Agent");
        else if (result.value(QStringLiteral("status")) == QLatin1String("cancelled"))
            Logger::instance().info(QStringLiteral("Agent viewport snapshot save was cancelled"), "Agent");
        else if (result.contains(QStringLiteral("errorCode")))
            Logger::instance().warning(QStringLiteral("Agent viewport snapshot save failed: %1")
                                           .arg(result.value(QStringLiteral("errorCode")).toString()),
                                       "Agent");
        return result;
    }

    if (toolName == QLatin1String("open_data_source_folder_for_user")) {
        const QJsonValue idValue = params.value(QStringLiteral("dataSourceId"));
        if (params.size() != 1 || !idValue.isString() || idValue.toString().trimmed().isEmpty())
            return error(QStringLiteral("A single non-empty dataSourceId is required"),
                         QStringLiteral("INVALID_PARAM"));
        Project* project = ProjectManager::instance().currentProject();
        if (!project)
            return error(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));
        const QString dataSourceId = idValue.toString();
        const QList<DataSource> sources = project->dataSources();
        const DataSource* match = nullptr;
        int matches = 0;
        for (const DataSource& source : sources) {
            if (source.id != dataSourceId)
                continue;
            ++matches;
            if (matches == 1)
                match = &source;
        }
        if (matches == 0)
            return error(QStringLiteral("Data source was not found"), QStringLiteral("DATA_SOURCE_NOT_FOUND"));
        if (matches != 1)
            return error(QStringLiteral("Data source ID is ambiguous"), QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));
        if (match->filePath.trimmed().isEmpty())
            return error(QStringLiteral("Data source path is unavailable"),
                         QStringLiteral("DATA_SOURCE_PATH_UNAVAILABLE"));

        const QUrl folderUrl = QUrl::fromLocalFile(QFileInfo(match->filePath).absolutePath());
        if (!openDesktopUrl(folderUrl))
            return error(QStringLiteral("The desktop file manager rejected the open request"),
                         QStringLiteral("DESKTOP_OPEN_FAILED"));
        Logger::instance().info(QStringLiteral("Agent requested the data source folder in the desktop file manager"),
                                "Agent");
        return {{QStringLiteral("status"), QStringLiteral("open_requested")}};
    }

    if (toolName == QLatin1String("open_user_knowledge_folder_for_user")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This knowledge folder action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));
        const QString knowledgeDir = AgentActor::userKnowledgeDir();
        if (!QFileInfo(knowledgeDir).isDir())
            return error(QStringLiteral("The user knowledge folder is unavailable"),
                         QStringLiteral("KNOWLEDGE_FOLDER_UNAVAILABLE"));
        if (!openDesktopUrl(QUrl::fromLocalFile(knowledgeDir)))
            return error(QStringLiteral("The desktop file manager rejected the open request"),
                         QStringLiteral("DESKTOP_OPEN_FAILED"));
        Logger::instance().info(QStringLiteral("Agent requested the user knowledge folder in the desktop file manager"),
                                "Agent");
        return {{QStringLiteral("status"), QStringLiteral("open_requested")}};
    }

    if (toolName == QLatin1String("open_sam_image_picker_for_user")) {
        if (!params.isEmpty())
            return error(QStringLiteral("The SAM image picker action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        SamAnnotatorDialog* dialog = m_samAnnotatorDialog.data();
        const bool created = !dialog;
        if (created) {
            dialog = new SamAnnotatorDialog(this, true);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            m_samAnnotatorDialog = dialog;
            dialog->applyTheme(m_isDarkTheme);
            connect(dialog, &QDialog::finished, this, [this, dialog](int) {
                if (m_samAnnotatorDialog == dialog)
                    m_samAnnotatorDialog.clear();
            });
        }

        dialog->showImagePickerEntryForUser();
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        const bool imageAvailable = !dialog->imageSnapshot().isNull();
        Logger::instance().info(QStringLiteral("Agent opened SAM image picker entry (%1)")
                                    .arg(created ? QStringLiteral("opened") : QStringLiteral("reused")),
                                "Agent");
        return {{QStringLiteral("status"), QStringLiteral("opened")},
                {QStringLiteral("dialogAction"), created ? QStringLiteral("opened") : QStringLiteral("reused")},
                {QStringLiteral("userActionRequired"), true},
                {QStringLiteral("imageAvailable"), imageAvailable}};
    }

    if (toolName == QLatin1String("open_sam_annotator_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This SAM annotation action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        SamAnnotatorDialog* dialog = m_samAnnotatorDialog.data();
        const bool hasExistingImage = dialog && !dialog->imageSnapshot().isNull();
        ViewportWidget* targetViewport = nullptr;
        if (!hasExistingImage) {
            ViewportWidget* fallbackViewport = nullptr;
            const QVector<ViewportWidget*> viewports =
                m_displayManager ? m_displayManager->allViewports() : QVector<ViewportWidget*>();
            for (ViewportWidget* viewport : viewports) {
                if (!viewport || !viewport->imageWidget() || !viewport->imageWidget()->hasImage())
                    continue;
                if (!fallbackViewport)
                    fallbackViewport = viewport;
                if (viewport->hasFocus() || viewport->imageWidget()->hasFocus()) {
                    targetViewport = viewport;
                    break;
                }
            }
            if (!targetViewport)
                targetViewport = fallbackViewport;
            if (!targetViewport)
                return error(tr("No SAM annotation image is available"), QStringLiteral("NO_IMAGE"));
        }

        const bool created = !dialog;
        if (created) {
            dialog = new SamAnnotatorDialog(this, true);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            m_samAnnotatorDialog = dialog;
            dialog->applyTheme(m_isDarkTheme);
            connect(dialog, &QDialog::finished, this, [this, dialog](int) {
                if (m_samAnnotatorDialog == dialog)
                    m_samAnnotatorDialog.clear();
            });
        }
        if (targetViewport && dialog->imageSnapshot().isNull()) {
            // Safe attach updates the visible image/session binding without preparing the SAM backend.
            dialog->attachToImageWidgetForEnvironmentSetup(targetViewport->imageWidget());
        }

        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        const bool imageAvailable = !dialog->imageSnapshot().isNull();
        Logger::instance().info(QStringLiteral("Agent opened SAM annotation dialog (%1)")
                                    .arg(created ? QStringLiteral("opened") : QStringLiteral("reused")),
                                "Agent");
        return {{QStringLiteral("status"), QStringLiteral("opened")},
                {QStringLiteral("dialogAction"), created ? QStringLiteral("opened") : QStringLiteral("reused")},
                {QStringLiteral("userActionRequired"), true},
                {QStringLiteral("imageAvailable"), imageAvailable}};
    }

    if (toolName == QLatin1String("open_sam_environment_setup")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This SAM environment action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));
        const bool created = m_samAnnotatorDialog.isNull();
        if (created) {
            m_samAnnotatorDialog = new SamAnnotatorDialog(this, true);
            m_samAnnotatorDialog->setAttribute(Qt::WA_DeleteOnClose);
            SamAnnotatorDialog* createdDialog = m_samAnnotatorDialog;
            connect(createdDialog, &QDialog::finished, this, [this, createdDialog](int) {
                if (m_samAnnotatorDialog == createdDialog)
                    m_samAnnotatorDialog.clear();
            });
            m_samAnnotatorDialog->applyTheme(m_isDarkTheme);

            ViewportWidget* targetViewport = nullptr;
            const QVector<ViewportWidget*> viewports =
                m_displayManager ? m_displayManager->allViewports() : QVector<ViewportWidget*>();
            for (ViewportWidget* viewport : viewports) {
                if (!viewport || !viewport->imageWidget() || !viewport->imageWidget()->hasImage())
                    continue;
                if (!targetViewport)
                    targetViewport = viewport;
                if (viewport->hasFocus() || viewport->imageWidget()->hasFocus()) {
                    targetViewport = viewport;
                    break;
                }
            }
            if (targetViewport)
                m_samAnnotatorDialog->attachToImageWidgetForEnvironmentSetup(targetViewport->imageWidget());
        }

        m_samAnnotatorDialog->show();
        m_samAnnotatorDialog->raise();
        m_samAnnotatorDialog->activateWindow();
        QJsonObject status = m_samAnnotatorDialog->environmentHandoffStatus();
        status.insert(QStringLiteral("dialogOpened"), true);
        status.insert(QStringLiteral("dialogAction"), created ? QStringLiteral("opened") : QStringLiteral("reused"));
        Logger::instance().info(QStringLiteral("Agent opened SAM environment setup"), "Agent");
        return status;
    }

    if (toolName == QLatin1String("open_user_login_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This login dialog action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        LoginDialog* dialog = nullptr;
        const QList<LoginDialog*> existingDialogs = findChildren<LoginDialog*>();
        for (LoginDialog* existing : existingDialogs) {
            if (existing && existing->isVisible()) {
                dialog = existing;
                break;
            }
        }
        const bool reused = dialog != nullptr || !m_agentLoginDialog.isNull();
        if (!dialog && m_agentLoginDialog)
            dialog = m_agentLoginDialog;
        if (!dialog) {
            dialog = new LoginDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::NonModal);
            m_agentLoginDialog = dialog;
        }
        if (!dialog->property("AgentLoginResumeConnected").toBool()) {
            dialog->setProperty("AgentLoginResumeConnected", true);
            connect(dialog, &QDialog::finished, this, [this, dialog](int result) {
                if (result == QDialog::Accepted) {
                    statusBar()->showMessage(
                        tr("登录成功：%1，Agent 正在继续此前请求").arg(UserManager::instance().currentUser().userName),
                        5000);
                    AgentController::instance().resumeAfterLogin();
                }
                if (m_agentLoginDialog == dialog)
                    m_agentLoginDialog.clear();
            });
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent opened user login dialog"), "Agent");
        return QJsonObject{
            {QStringLiteral("status"), QStringLiteral("opened")},
            {QStringLiteral("dialogAction"), reused ? QStringLiteral("reused") : QStringLiteral("opened")},
            {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName == QLatin1String("open_agent_settings_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This Agent settings action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        AgentSettingsDialog* dialog = nullptr;
        for (AgentSettingsDialog* existing : findChildren<AgentSettingsDialog*>()) {
            if (!existing || !existing->isVisible())
                continue;
            if (existing->isModal()) {
                dialog = existing;
                break;
            }
            if (!dialog)
                dialog = existing;
        }
        const bool reused = dialog != nullptr || !m_agentPreferencesDialog.isNull();
        if (!dialog && m_agentPreferencesDialog)
            dialog = m_agentPreferencesDialog;
        if (!dialog) {
            dialog = new AgentSettingsDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::NonModal);
            m_agentPreferencesDialog = dialog;
            connect(dialog, &QDialog::finished, this, [this, dialog](int) {
                if (m_agentPreferencesDialog == dialog)
                    m_agentPreferencesDialog.clear();
            });
            connect(dialog, &QDialog::accepted, this, [this, dialog]() { applyAgentSettings(*dialog); });
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent opened Agent settings dialog"), "Agent");
        return QJsonObject{
            {QStringLiteral("status"), QStringLiteral("opened")},
            {QStringLiteral("dialogAction"), reused ? QStringLiteral("reused") : QStringLiteral("opened")},
            {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName == QLatin1String("open_about_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This About action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        const QString title = tr("关于 DeepLux");
        const QString message = tr("<h2>DeepLux Vision 1.0.0</h2>"
                                   "<p>工业视觉检测软件</p>"
                                   "<p>&copy; 2024 DeepLux. All rights reserved.</p>");
        QMessageBox* dialog = nullptr;
        for (QMessageBox* existing : findChildren<QMessageBox*>()) {
            if (!existing || !existing->isVisible() || existing->windowTitle() != title || existing->text() != message)
                continue;
            if (existing->isModal()) {
                dialog = existing;
                break;
            }
            if (!dialog)
                dialog = existing;
        }
        const bool reused = dialog != nullptr || !m_agentAboutDialog.isNull();
        if (!dialog && m_agentAboutDialog)
            dialog = m_agentAboutDialog;
        if (!dialog) {
            dialog = new QMessageBox(QMessageBox::Information, title, message, QMessageBox::Ok, this);
            dialog->setObjectName(QStringLiteral("AgentAboutDialog"));
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::NonModal);
            m_agentAboutDialog = dialog;
            connect(dialog, &QMessageBox::finished, this, [this, dialog](int) {
                if (m_agentAboutDialog == dialog)
                    m_agentAboutDialog.clear();
            });
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent opened About dialog"), "Agent");
        return QJsonObject{
            {QStringLiteral("status"), QStringLiteral("opened")},
            {QStringLiteral("dialogAction"), reused ? QStringLiteral("reused") : QStringLiteral("opened")},
            {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName == QLatin1String("open_knowledge_base_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This knowledge base action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        KnowledgeBaseDialog* dialog = nullptr;
        for (KnowledgeBaseDialog* existing : findChildren<KnowledgeBaseDialog*>()) {
            if (!existing || !existing->isVisible())
                continue;
            if (existing->isModal()) {
                dialog = existing;
                break;
            }
            if (!dialog)
                dialog = existing;
        }
        const bool reused = dialog != nullptr || !m_agentKnowledgeBaseDialog.isNull();
        if (!dialog && m_agentKnowledgeBaseDialog)
            dialog = m_agentKnowledgeBaseDialog;
        if (!dialog) {
            dialog = new KnowledgeBaseDialog(this);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowModality(Qt::NonModal);
            m_agentKnowledgeBaseDialog = dialog;
            connect(dialog, &QDialog::finished, this, [this, dialog](int) {
                if (m_agentKnowledgeBaseDialog == dialog)
                    m_agentKnowledgeBaseDialog.clear();
            });
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent opened knowledge base dialog"), "Agent");
        return QJsonObject{
            {QStringLiteral("status"), QStringLiteral("opened")},
            {QStringLiteral("dialogAction"), reused ? QStringLiteral("reused") : QStringLiteral("opened")},
            {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName.startsWith(QLatin1String("__quick_measurement_")) || toolName == QLatin1String("list_viewports") ||
        toolName == QLatin1String("begin_quick_measurement") ||
        toolName == QLatin1String("get_quick_measurement_status") ||
        toolName == QLatin1String("cancel_quick_measurement"))
        return executeAgentQuickMeasurementAction(toolName, params);
    if (toolName == QLatin1String("__sam_mask_edit_confirmation_snapshot") ||
        toolName == QLatin1String("__sam_category_edit_confirmation_snapshot") ||
        toolName == QLatin1String("__sam_prompt_cancel_confirmation_snapshot") ||
        toolName == QLatin1String("__sam_mask_edit_preflight") ||
        toolName == QLatin1String("__sam_category_edit_preflight") ||
        toolName == QLatin1String("__sam_prompt_cancel_preflight") ||
        toolName == QLatin1String("list_active_annotation_objects") ||
        toolName == QLatin1String("edit_active_annotation_masks") ||
        toolName == QLatin1String("list_active_annotation_categories") ||
        toolName == QLatin1String("edit_active_annotation_categories") ||
        toolName == QLatin1String("get_active_annotation_prompt_status") ||
        toolName == QLatin1String("cancel_active_annotation_prompt") ||
        toolName == QLatin1String("save_active_annotation_session") ||
        toolName == QLatin1String("open_active_annotation_session") ||
        toolName.startsWith(QLatin1String("__sam_session_open_")) ||
        toolName.startsWith(QLatin1String("__sam_session_save_")))
        return executeAgentActiveAnnotationAction(toolName, params);

    if (toolName == QLatin1String("list_recent_projects")) {
        QJsonArray projects;
        const QStringList recent = ProjectManager::instance().recentProjects();
        for (int index = 0; index < recent.size(); ++index) {
            const QString& path = recent.at(index);
            const QFileInfo info(path);
            projects.append(QJsonObject{{QStringLiteral("index"), index},
                                        {QStringLiteral("path"), path},
                                        {QStringLiteral("fileName"), info.fileName()},
                                        {QStringLiteral("exists"), info.exists()},
                                        {QStringLiteral("isFile"), info.isFile()}});
        }
        return {{QStringLiteral("status"), QStringLiteral("ok")}, {QStringLiteral("projects"), projects}};
    }

    if (toolName == QLatin1String("open_global_variables_dialog")) {
        if (!params.isEmpty())
            return error(QStringLiteral("This global variables action does not accept parameters"),
                         QStringLiteral("INVALID_PARAM"));

        GlobalVarView* dialog = nullptr;
        for (GlobalVarView* existing : findChildren<GlobalVarView*>()) {
            if (existing && existing->isVisible()) {
                dialog = existing;
                break;
            }
        }
        if (!dialog && m_agentGlobalVarDialog)
            dialog = m_agentGlobalVarDialog;
        const bool reused = dialog != nullptr;
        if (reused && !dialog->isVisible() && !dialog->refreshVariablesIfAuthorized())
            return error(QStringLiteral("Global variable access requires a logged-in user with GlobalVar permission"),
                         QStringLiteral("PERMISSION_DENIED"));
        if (!dialog) {
            dialog = new GlobalVarView(this);
            dialog->setObjectName(QStringLiteral("AgentGlobalVarDialog"));
            dialog->setWindowTitle(tr("全局变量"));
            dialog->setWindowModality(Qt::NonModal);
            m_agentGlobalVarDialog = dialog;
        }
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent opened the global variables window for the user"), "Agent");
        return {{QStringLiteral("status"), QStringLiteral("opened")},
                {QStringLiteral("dialogAction"), reused ? QStringLiteral("reused") : QStringLiteral("opened")},
                {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName == QLatin1String("open_system_settings")) {
        if (!m_agentSystemSettingsDialog) {
            auto* dialog = new SystemParamView(this);
            dialog->setObjectName(QStringLiteral("AgentSystemSettingsDialog"));
            dialog->setWindowTitle(tr("系统设置"));
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            m_agentSystemSettingsDialog = dialog;
            connect(dialog, &QDialog::finished, this, [this](int) {
                ConfigManager& config = ConfigManager::instance();
                const bool darkTheme = config.isInitialized()
                                           ? config.groupBool("appearance", "darkTheme", false)
                                           : SystemConfig::instance().theme() == QLatin1String("dark");
                if (m_isDarkTheme != darkTheme) {
                    m_isDarkTheme = darkTheme;
                    applyTheme();
                }
            });
        }
        m_agentSystemSettingsDialog->show();
        m_agentSystemSettingsDialog->raise();
        m_agentSystemSettingsDialog->activateWindow();
        Logger::instance().info(QStringLiteral("Agent requested system settings window"), "Agent");
        return {{QStringLiteral("status"), QStringLiteral("opened")},
                {QStringLiteral("page"), QStringLiteral("system_settings")},
                {QStringLiteral("userActionRequired"), true}};
    }

    if (toolName == QLatin1String("set_theme")) {
        const QString theme = params.value(QStringLiteral("theme")).toString();
        if (theme != QLatin1String("light") && theme != QLatin1String("dark"))
            return error(QStringLiteral("Theme must be light or dark"), QStringLiteral("INVALID_PARAM"));

        const bool darkTheme = theme == QLatin1String("dark");
        m_isDarkTheme = darkTheme;
        applyTheme();

        ConfigManager& config = ConfigManager::instance();
        if (!config.isInitialized())
            return {{QStringLiteral("status"), QStringLiteral("applied")},
                    {QStringLiteral("theme"), theme},
                    {QStringLiteral("persisted"), false}};

        config.setGroupValue(QStringLiteral("appearance"), QStringLiteral("darkTheme"), darkTheme);
        if (!config.save()) {
            return {{QStringLiteral("error"), QStringLiteral("Theme was applied but configuration could not be saved")},
                    {QStringLiteral("errorCode"), QStringLiteral("CONFIG_SAVE_FAILED")},
                    {QStringLiteral("retryable"), false},
                    {QStringLiteral("details"), QJsonObject{{QStringLiteral("applied"), true},
                                                            {QStringLiteral("theme"), theme},
                                                            {QStringLiteral("persisted"), false}}}};
        }
        return {{QStringLiteral("status"), QStringLiteral("applied")},
                {QStringLiteral("theme"), theme},
                {QStringLiteral("persisted"), true}};
    }

    if (toolName == QLatin1String("close_viewport")) {
        if (!params.contains(QStringLiteral("viewportId")))
            return error(QStringLiteral("A viewport ID is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue viewportId = params.value(QStringLiteral("viewportId"));
        if (!viewportId.isString() || viewportId.toString().trimmed().isEmpty())
            return error(QStringLiteral("Viewport ID must be a non-empty string"), QStringLiteral("INVALID_PARAM"));
        return closeViewportById(viewportId.toString());
    }

    if (toolName == QLatin1String("copy_data_source_path_to_clipboard")) {
        if (!params.contains(QStringLiteral("dataSourceId")))
            return error(QStringLiteral("A data source ID is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue dataSourceId = params.value(QStringLiteral("dataSourceId"));
        if (!dataSourceId.isString())
            return error(QStringLiteral("Data source ID must be a string"), QStringLiteral("INVALID_PARAM"));
        return copyDataSourcePathById(dataSourceId.toString());
    }

    if (toolName == QLatin1String("set_inspector_pinned")) {
        if (!params.contains(QStringLiteral("pinned")))
            return error(QStringLiteral("Inspector pin state is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue pinnedValue = params.value(QStringLiteral("pinned"));
        if (!pinnedValue.isBool())
            return error(QStringLiteral("Inspector pin state must be a boolean"), QStringLiteral("INVALID_PARAM"));
        if (!m_inspectorPanel)
            return error(QStringLiteral("Module inspector is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

        m_inspectorPanel->setPinned(pinnedValue.toBool());
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("pinned"), m_inspectorPanel->isPinned()}};
    }

    if (toolName == QLatin1String("set_inspector_collapsed")) {
        if (!params.contains(QStringLiteral("collapsed")))
            return error(QStringLiteral("Inspector collapsed state is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue collapsed = params.value(QStringLiteral("collapsed"));
        if (!collapsed.isBool())
            return error(QStringLiteral("Inspector collapsed state must be boolean"), QStringLiteral("INVALID_PARAM"));
        if (!m_inspectorPanel)
            return error(QStringLiteral("Module inspector is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const bool changed = m_inspectorPanel->isCollapsed() != collapsed.toBool();
        m_inspectorPanel->setCollapsed(collapsed.toBool());
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("collapsed"), m_inspectorPanel->isCollapsed()},
                {QStringLiteral("changed"), changed}};
    }

    if (toolName == QLatin1String("set_inspector_visibility")) {
        if (!params.contains(QStringLiteral("visible")))
            return error(QStringLiteral("Inspector visibility is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue visible = params.value(QStringLiteral("visible"));
        if (!visible.isBool())
            return error(QStringLiteral("Inspector visibility must be boolean"), QStringLiteral("INVALID_PARAM"));
        if (!m_inspectorPanel)
            return error(QStringLiteral("Module inspector is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const bool changed =
            m_inspectorClosed != !visible.toBool() || m_inspectorPanel->isVisible() != visible.toBool();
        setInspectorVisibility(visible.toBool());
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("visible"), m_inspectorPanel->isVisible()},
                {QStringLiteral("changed"), changed}};
    }

    if (toolName == QLatin1String("set_primary_viewport_zoom")) {
        if (!params.contains(QStringLiteral("action")))
            return error(QStringLiteral("A zoom action is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue actionValue = params.value(QStringLiteral("action"));
        if (!actionValue.isString())
            return error(QStringLiteral("Zoom action must be a string"), QStringLiteral("INVALID_PARAM"));
        const QString action = actionValue.toString();
        if (action != QLatin1String("zoom_in") && action != QLatin1String("zoom_out") &&
            action != QLatin1String("fit") && action != QLatin1String("actual"))
            return error(QStringLiteral("Unsupported zoom action"), QStringLiteral("INVALID_PARAM"));

        ViewportWidget* viewport = primaryDataSourceViewport();
        if (!viewport)
            return error(QStringLiteral("Primary image viewport is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        HImageWidget* imageWidget = viewport->imageWidget();
        if (viewport->displayMode() != ViewportWidget::DisplayMode::Auto2D || !imageWidget || !imageWidget->hasImage())
            return error(QStringLiteral("Primary viewport has no active 2D image"), QStringLiteral("NO_IMAGE"));

        if (action == QLatin1String("zoom_in"))
            viewport->zoomIn();
        else if (action == QLatin1String("zoom_out"))
            viewport->zoomOut();
        else if (action == QLatin1String("fit"))
            viewport->fitToWindow();
        else
            viewport->actualSize();
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("action"), action},
                {QStringLiteral("zoomFactor"), imageWidget->zoom()}};
    }

    if (toolName == QLatin1String("set_primary_viewport_point_size")) {
        if (!params.contains(QStringLiteral("size")))
            return error(QStringLiteral("A point size is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue sizeValue = params.value(QStringLiteral("size"));
        if (!sizeValue.isDouble())
            return error(QStringLiteral("Point size must be a JSON number"), QStringLiteral("INVALID_PARAM"));
        const double size = sizeValue.toDouble();
        if (!std::isfinite(size) || size < 1.0 || size > 8.0 || std::abs(size * 10.0 - std::round(size * 10.0)) > 1e-8)
            return error(QStringLiteral("Point size must be 1.0–8.0 with at most one decimal place"),
                         QStringLiteral("INVALID_PARAM"));

        ViewportWidget* viewport = primaryDataSourceViewport();
        if (!viewport)
            return error(QStringLiteral("Primary point cloud viewport is unavailable"),
                         QStringLiteral("GUI_UNAVAILABLE"));
        if (viewport->displayMode() != ViewportWidget::DisplayMode::Auto3D)
            return error(QStringLiteral("Primary viewport is not displaying a point cloud"),
                         QStringLiteral("NO_POINT_CLOUD_VIEW"));
        auto* pointSize = viewport->findChild<QDoubleSpinBox*>(QStringLiteral("ViewportPointSizeSpinBox"));
        if (!viewport->viewport3D() || !pointSize)
            return error(QStringLiteral("Primary point size control is unavailable"),
                         QStringLiteral("GUI_UNAVAILABLE"));

        pointSize->setValue(size);
        return {{QStringLiteral("status"), QStringLiteral("ok")}, {QStringLiteral("size"), pointSize->value()}};
    }

    if (toolName == QLatin1String("set_primary_viewport_display_mode")) {
        if (!params.contains(QStringLiteral("mode")))
            return error(QStringLiteral("A display mode is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue modeValue = params.value(QStringLiteral("mode"));
        if (!modeValue.isString())
            return error(QStringLiteral("Display mode must be a string"), QStringLiteral("INVALID_PARAM"));
        const QString mode = modeValue.toString();
        if (mode != QLatin1String("2d") && mode != QLatin1String("3d"))
            return error(QStringLiteral("Display mode must be 2d or 3d"), QStringLiteral("INVALID_PARAM"));

        ViewportWidget* viewport = primaryDataSourceViewport();
        if (!viewport)
            return error(QStringLiteral("Primary viewport is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const ViewportWidget::DisplayMode targetMode =
            mode == QLatin1String("2d") ? ViewportWidget::DisplayMode::Auto2D : ViewportWidget::DisplayMode::Auto3D;
        const bool changed = viewport->displayMode() != targetMode;
        if (changed) {
            if (!viewport->hasCachedImage())
                return error(QStringLiteral("Primary viewport has no cached image"), QStringLiteral("NO_IMAGE"));
            if (!viewport->hasCachedPointCloud())
                return error(QStringLiteral("Primary viewport has no cached point cloud"),
                             QStringLiteral("NO_POINT_CLOUD"));
        } else if (targetMode == ViewportWidget::DisplayMode::Auto2D && !viewport->hasCachedImage()) {
            return error(QStringLiteral("Primary viewport has no cached image"), QStringLiteral("NO_IMAGE"));
        } else if (targetMode == ViewportWidget::DisplayMode::Auto3D && !viewport->hasCachedPointCloud()) {
            return error(QStringLiteral("Primary viewport has no cached point cloud"),
                         QStringLiteral("NO_POINT_CLOUD"));
        }
        if (!viewport->setDisplayMode(targetMode))
            return error(QStringLiteral("Requested display content is unavailable"),
                         targetMode == ViewportWidget::DisplayMode::Auto2D ? QStringLiteral("NO_IMAGE")
                                                                           : QStringLiteral("NO_POINT_CLOUD"));
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("mode"), mode},
                {QStringLiteral("changed"), changed}};
    }

    if (toolName == QLatin1String("__capture_viewport_image")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
        const QString format = params.value(QStringLiteral("format")).toString(QStringLiteral("png")).toLower();
        ViewportWidget* viewport = m_displayManager->viewport(viewportId);
        if (!viewport)
            return error(QStringLiteral("The exact viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));
        const QImage image = viewport->captureRenderSnapshot();
        if (image.isNull())
            return error(QStringLiteral("The target viewport has no capturable image"),
                         QStringLiteral("no_image_output"));
        const QString path = AgentToolImage::writeImage(image, QStringLiteral("inspect_viewport"), format);
        if (path.isEmpty())
            return error(QStringLiteral("Failed to write image"), QStringLiteral("image_write_failed"));
        return {{QStringLiteral("imagePath"), path},
                {QStringLiteral("width"), image.width()},
                {QStringLiteral("height"), image.height()},
                {QStringLiteral("source"), QStringLiteral("viewport")},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("mode"), viewport->displayMode() == ViewportWidget::DisplayMode::Auto3D
                                             ? QStringLiteral("3d")
                                             : QStringLiteral("2d")},
                {QStringLiteral("format"), format},
                {QStringLiteral("bytes"), static_cast<double>(QFileInfo(path).size())}};
    }

    if (toolName == QLatin1String("set_viewport_layout")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const QString presetStr = params.value(QStringLiteral("preset")).toString().trimmed();
        ViewportLayoutPreset preset = ViewportLayoutPreset::Single;
        if (presetStr == QLatin1String("single"))
            preset = ViewportLayoutPreset::Single;
        else if (presetStr == QLatin1String("split2"))
            preset = ViewportLayoutPreset::Split2;
        else if (presetStr == QLatin1String("split3"))
            preset = ViewportLayoutPreset::Split3;
        else if (presetStr == QLatin1String("grid4"))
            preset = ViewportLayoutPreset::Grid4;
        else
            return error(QStringLiteral("Unsupported viewport layout preset"), QStringLiteral("INVALID_PARAM"));

        m_displayManager->setLayoutPreset(preset);
        if (Project* project = ProjectManager::instance().currentProject()) {
            project->setViewportLayout(preset);
            project->setViewportBindings(m_displayManager->allViewportBindings());
        }
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("preset"), presetStr},
                {QStringLiteral("viewportCount"), m_displayManager->allViewports().size()}};
    }

    if (toolName == QLatin1String("set_viewport_binding")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
        if (viewportId.isEmpty() || !m_displayManager->viewport(viewportId))
            return error(QStringLiteral("The exact viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));
        const QString modeStr = params.value(QStringLiteral("mode")).toString().trimmed();
        ViewportBinding binding;
        binding.viewportId = viewportId;
        if (modeStr == QLatin1String("follow_selection")) {
            binding.sourceMode = ViewportSourceMode::FollowSelection;
        } else if (modeStr == QLatin1String("flow_overview")) {
            binding.sourceMode = ViewportSourceMode::FlowOverview;
        } else if (modeStr == QLatin1String("pinned_node")) {
            binding.sourceMode = ViewportSourceMode::PinnedNode;
            binding.pinnedNodeId = params.value(QStringLiteral("pinnedNodeId")).toString().trimmed();
            binding.pinnedRegionId = params.value(QStringLiteral("pinnedRegionId")).toString().trimmed();
            if (binding.pinnedNodeId.isEmpty())
                return error(QStringLiteral("pinnedNodeId is required when mode is pinned_node"),
                             QStringLiteral("MISSING_PARAM"));
            if (Project* project = ProjectManager::instance().currentProject()) {
                if (!project->moduleById(binding.pinnedNodeId).has_value())
                    return error(QStringLiteral("Module instance not found: %1").arg(binding.pinnedNodeId),
                                 QStringLiteral("INSTANCE_NOT_FOUND"));
            }
        } else {
            return error(QStringLiteral("Unsupported viewport binding mode"), QStringLiteral("INVALID_PARAM"));
        }

        onViewportBindingRequested(viewportId, binding);
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("mode"), modeStr},
                {QStringLiteral("pinnedNodeId"), binding.pinnedNodeId},
                {QStringLiteral("pinnedRegionId"), binding.pinnedRegionId}};
    }

    if (toolName == QLatin1String("toggle_solo_viewport")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
        if (viewportId.isEmpty() || !m_displayManager->viewport(viewportId))
            return error(QStringLiteral("The exact viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));
        m_displayManager->toggleSoloViewport(viewportId);
        const QString soloId = m_displayManager->soloViewportId();
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("soloViewportId"), soloId},
                {QStringLiteral("isSolo"), !soloId.isEmpty() && soloId == viewportId}};
    }

    if (toolName == QLatin1String("set_viewport_popout")) {
        if (!m_displayManager)
            return error(QStringLiteral("Viewport manager is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        const QString viewportId = params.value(QStringLiteral("viewportId")).toString().trimmed();
        if (viewportId.isEmpty() || !m_displayManager->viewport(viewportId))
            return error(QStringLiteral("The exact viewport was not found"), QStringLiteral("VIEWPORT_NOT_FOUND"));
        const QJsonValue popValue = params.value(QStringLiteral("poppedOut"));
        if (!popValue.isBool())
            return error(QStringLiteral("poppedOut must be a boolean"), QStringLiteral("INVALID_PARAM"));
        const bool targetPoppedOut = popValue.toBool();
        const bool currentlyPoppedOut = m_displayManager->isViewportPoppedOut(viewportId);
        if (currentlyPoppedOut != targetPoppedOut)
            handleViewportPopOutToggled(viewportId);
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("poppedOut"), m_displayManager->isViewportPoppedOut(viewportId)},
                {QStringLiteral("changed"), currentlyPoppedOut != targetPoppedOut}};
    }

    if (toolName == QLatin1String("set_point_cloud_render_mode")) {
        if (!params.contains(QStringLiteral("mode")))
            return error(QStringLiteral("A render mode is required"), QStringLiteral("MISSING_PARAM"));
        const QJsonValue modeValue = params.value(QStringLiteral("mode"));
        if (!modeValue.isString())
            return error(QStringLiteral("Render mode must be a string"), QStringLiteral("INVALID_PARAM"));
        static const QStringList modes{QStringLiteral("uniform"), QStringLiteral("rgb"),
                                       QStringLiteral("height"),  QStringLiteral("intensity"),
                                       QStringLiteral("normal"),  QStringLiteral("blinn_phong")};
        const int index = modes.indexOf(modeValue.toString());
        if (index < 0)
            return error(QStringLiteral("Unsupported render mode"), QStringLiteral("INVALID_PARAM"));

        const bool anyPointCloudModeVisible =
            std::any_of(std::begin(m_renderActions), std::end(m_renderActions),
                        [](const QAction* action) { return action && action->isVisible(); });
        if (!anyPointCloudModeVisible)
            return error(QStringLiteral("No visible point cloud is available"), QStringLiteral("NO_POINT_CLOUD_VIEW"));
        QAction* action = m_renderActions[index];
        if (!action || !action->isVisible() || !action->isEnabled())
            return error(QStringLiteral("The current point cloud does not support this render mode"),
                         QStringLiteral("RENDER_MODE_UNAVAILABLE"));
        const QVector<ViewportWidget*> viewports =
            m_displayManager ? m_displayManager->allViewports() : QVector<ViewportWidget*>{};
        const bool viewportMismatch =
            std::any_of(viewports.cbegin(), viewports.cend(), [index](const ViewportWidget* viewport) {
                return viewport && viewport->renderMode() != index;
            });
        if (!action->isChecked() || viewportMismatch)
            action->trigger();
        return {{QStringLiteral("status"), QStringLiteral("ok")}, {QStringLiteral("mode"), modeValue.toString()}};
    }

    if (toolName == QLatin1String("set_log_level_filter")) {
        const QString minimumLevel = params.value(QStringLiteral("minimumLevel")).toString();
        const QStringList levels{QStringLiteral("all"), QStringLiteral("debug"), QStringLiteral("info"),
                                 QStringLiteral("warning"), QStringLiteral("error")};
        const int index = levels.indexOf(minimumLevel);
        if (index < 0)
            return error(QStringLiteral("A supported minimum log level is required"), QStringLiteral("INVALID_PARAM"));
        if (!m_logTable)
            return error(QStringLiteral("Runtime log table is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

        onLogFilterChanged(index);
        int visibleRows = 0;
        for (int row = 0; row < m_logTable->rowCount(); ++row) {
            if (!m_logTable->isRowHidden(row))
                ++visibleRows;
        }
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("minimumLevel"), minimumLevel},
                {QStringLiteral("visibleRows"), visibleRows}};
    }

    if (toolName == QLatin1String("select_log_panel_tab")) {
        const QString tab = params.value(QStringLiteral("tab")).toString();
        if (tab != QLatin1String("runtime") && tab != QLatin1String("agent") && tab != QLatin1String("terminal"))
            return error(QStringLiteral("A supported log panel tab is required"), QStringLiteral("INVALID_PARAM"));
        if (!m_logTerminalTabs)
            return error(QStringLiteral("Log panel tabs are unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

        QWidget* target = nullptr;
        if (tab == QLatin1String("runtime"))
            target = m_logTable ? m_logTable->parentWidget() : nullptr;
        else if (tab == QLatin1String("agent"))
            target = m_agentActionLogWidget;
        else
            target = m_terminalWidget;
        const int targetIndex = target ? m_logTerminalTabs->indexOf(target) : -1;
        if (targetIndex < 0)
            return error(QStringLiteral("Requested log panel tab is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

        m_logTerminalTabs->setCurrentWidget(target);
        if (m_logTerminalTabs->currentWidget() != target)
            return error(QStringLiteral("Requested log panel tab did not become current"),
                         QStringLiteral("TAB_SELECTION_FAILED"));
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("tab"), tab},
                {QStringLiteral("tabIndex"), targetIndex},
                {QStringLiteral("dockVisible"), m_logDock && m_logDock->isVisible()}};
    }

    if (toolName == QLatin1String("scroll_agent_chat_to_latest")) {
        if (!m_agentChatPanel || !m_agentChatPanel->canScrollToLatest())
            return error(QStringLiteral("Agent conversation panel is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));
        int scrollValue = 0;
        int scrollMaximum = 0;
        if (!m_agentChatPanel->scrollToLatest(scrollValue, scrollMaximum))
            return error(QStringLiteral("Agent conversation did not reach its latest message"),
                         QStringLiteral("SCROLL_FAILED"));
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("scrollValue"), scrollValue},
                {QStringLiteral("scrollMaximum"), scrollMaximum},
                {QStringLiteral("atLatest"), true}};
    }

    if (toolName == QLatin1String("clear_runtime_logs")) {
        if (!m_logTable)
            return error(QStringLiteral("Runtime log table is unavailable"), QStringLiteral("GUI_UNAVAILABLE"));

        const int clearedRuntimeRows = m_logTable->rowCount();
        const int clearedLoggerEntries = Logger::instance().clearLogsAndGetCount();
        return {{QStringLiteral("status"), QStringLiteral("completed")},
                {QStringLiteral("clearedLoggerEntries"), clearedLoggerEntries},
                {QStringLiteral("clearedRuntimeRows"), clearedRuntimeRows}};
    }

    if (toolName == QLatin1String("set_workspace_panel_visibility")) {
        const QString panel = params.value(QStringLiteral("panel")).toString();
        if (!params.value(QStringLiteral("visible")).isBool() ||
            (panel != QLatin1String("tools") && panel != QLatin1String("process") && panel != QLatin1String("bottom")))
            return error(QStringLiteral("A supported panel and boolean visible value are required"),
                         QStringLiteral("INVALID_PARAM"));

        QAction* action = nullptr;
        QWidget* panelWidget = nullptr;
        if (panel == QLatin1String("tools")) {
            action = m_viewToolPanelAction;
            panelWidget = m_toolBoxDock;
        } else if (panel == QLatin1String("process")) {
            action = m_viewProcessPanelAction;
            panelWidget = m_processTabWidget;
        } else {
            action = m_viewBottomPanelAction;
            panelWidget = m_logDock;
        }
        if (!action || !panelWidget)
            return {{QStringLiteral("error"), QStringLiteral("Workspace panel is unavailable")},
                    {QStringLiteral("errorCode"), QStringLiteral("VISIBILITY_UPDATE_FAILED")},
                    {QStringLiteral("retryable"), false},
                    {QStringLiteral("panel"), panel},
                    {QStringLiteral("visible"), QJsonValue::Null},
                    {QStringLiteral("effectivelyVisible"), QJsonValue::Null},
                    {QStringLiteral("suppressedByFocusMode"), false}};

        const bool requestedVisible = params.value(QStringLiteral("visible")).toBool();
        if (panel == QLatin1String("tools"))
            m_toolPanelUserClosed = !requestedVisible;
        action->setChecked(requestedVisible);
        if (m_focusMode && requestedVisible) {
            if (panel == QLatin1String("tools")) {
                // 聚焦模式下工具面板保持隐藏（userClosed 已在上方按请求值写入）。
                m_toolBoxDock->setVisible(false);
            } else if (panel == QLatin1String("bottom")) {
                m_focusSavedLogVisible = true;
                m_logDock->setVisible(false);
            }
        } else if (m_focusMode && panel == QLatin1String("bottom")) {
            m_focusSavedLogVisible = false;
        }

        const bool actionVisible = action->isChecked();
        const bool effectivelyVisible = panelWidget->isVisible();
        const bool suppressedByFocusMode = m_focusMode && actionVisible && !effectivelyVisible;
        if (actionVisible != requestedVisible)
            return {
                {QStringLiteral("error"), QStringLiteral("Panel visibility action did not accept the requested state")},
                {QStringLiteral("errorCode"), QStringLiteral("VISIBILITY_UPDATE_FAILED")},
                {QStringLiteral("retryable"), false},
                {QStringLiteral("panel"), panel},
                {QStringLiteral("visible"), actionVisible},
                {QStringLiteral("effectivelyVisible"), effectivelyVisible},
                {QStringLiteral("suppressedByFocusMode"), suppressedByFocusMode}};
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("panel"), panel},
                {QStringLiteral("visible"), actionVisible},
                {QStringLiteral("effectivelyVisible"), effectivelyVisible},
                {QStringLiteral("suppressedByFocusMode"), suppressedByFocusMode}};
    }

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return error(QStringLiteral("No project is open"), QStringLiteral("NO_PROJECT"));

    if (toolName == QLatin1String("select_flow_module")) {
        const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
        if (instanceId.trimmed().isEmpty())
            return error(QStringLiteral("A non-empty module instance ID is required"), QStringLiteral("INVALID_PARAM"));
        int matches = 0;
        for (const ModuleInstance& instance : project->modules()) {
            if (instance.id == instanceId)
                ++matches;
        }
        if (matches == 0)
            return error(QStringLiteral("Module instance was not found"), QStringLiteral("MODULE_NOT_FOUND"));
        if (matches > 1)
            return error(QStringLiteral("Module instance ID is ambiguous"), QStringLiteral("INSTANCE_ID_AMBIGUOUS"));
        if (!m_inspectorPanel)
            return error(QStringLiteral("Module selection requires an available inspector"),
                         QStringLiteral("GUI_UNAVAILABLE"));
        if (m_inspectorPanel->isPinned() && !m_selectedModuleId.isEmpty() && m_selectedModuleId != instanceId)
            return error(QStringLiteral("Inspector is pinned to another module"), QStringLiteral("INSPECTOR_PINNED"));
        selectModule(instanceId, true, false);
        if (m_selectedModuleId != instanceId)
            return error(QStringLiteral("Module selection did not complete"), QStringLiteral("SELECTION_FAILED"));
        m_inspectorPanel->showParamsTab();
        return {{QStringLiteral("status"), QStringLiteral("selected")},
                {QStringLiteral("instanceId"), instanceId},
                {QStringLiteral("inspectorVisible"), !m_inspectorClosed},
                {QStringLiteral("paramsTabVisible"), true}};
    }

    if (toolName == QLatin1String("get_data_source_view_state")) {
        QJsonArray states;
        const QList<DataSource> sources = project->dataSources();
        QSet<QString> ids;
        for (const DataSource& source : sources) {
            if (ids.contains(source.id))
                return error(QStringLiteral("Project contains duplicate data source IDs"),
                             QStringLiteral("DATA_SOURCE_ID_AMBIGUOUS"));
            ids.insert(source.id);
        }
        for (const DataSource& source : sources) {
            const QString viewportId = m_dataSourceDisplay->viewportId(source.id);
            const bool dedicated = !viewportId.isEmpty() && m_displayManager && m_displayManager->viewport(viewportId);
            states.append(QJsonObject{{QStringLiteral("id"), source.id},
                                      {QStringLiteral("displayed"), m_dataSourceDisplay->hasData(source.id)},
                                      {QStringLiteral("visible"), !m_dataSourceDisplay->isHidden(source.id)},
                                      {QStringLiteral("inDedicatedViewport"), dedicated}});
        }
        return {{QStringLiteral("status"), QStringLiteral("ok")},
                {QStringLiteral("dataSources"), states},
                {QStringLiteral("total"), states.size()}};
    }

    const QString dataSourceId = params.value(QStringLiteral("dataSourceId")).toString();
    QString errorCode;
    if (toolName == QLatin1String("display_data_source_in_dedicated_viewport")) {
        QString viewportId;
        bool created = false;
        if (!displayDataSourceInDedicatedViewportById(dataSourceId, &errorCode, &viewportId, &created))
            return error(tr("Could not display data source %1 in its dedicated viewport").arg(dataSourceId), errorCode);
        return {{QStringLiteral("status"), QStringLiteral("displayed")},
                {QStringLiteral("dataSourceId"), dataSourceId},
                {QStringLiteral("viewportId"), viewportId},
                {QStringLiteral("created"), created}};
    }
    if (toolName == QLatin1String("display_data_source")) {
        if (!displayDataSourceById(dataSourceId, &errorCode))
            return error(tr("Could not display data source %1").arg(dataSourceId), errorCode);
        ViewportWidget* viewport = primaryDataSourceViewport();
        return {{QStringLiteral("status"), QStringLiteral("displayed")},
                {QStringLiteral("dataSourceId"), dataSourceId},
                {QStringLiteral("viewportId"), viewport ? viewport->viewportId() : QString()}};
    }
    if (toolName == QLatin1String("set_data_source_visibility")) {
        const bool visible = params.value(QStringLiteral("visible")).toBool();
        if (!setDataSourceVisibilityById(dataSourceId, visible, &errorCode))
            return error(tr("Could not change visibility for data source %1").arg(dataSourceId), errorCode);
        const bool displayed = m_dataSourceDisplay->hasData(dataSourceId);
        return {{QStringLiteral("status"), visible ? QStringLiteral("visible") : QStringLiteral("hidden")},
                {QStringLiteral("dataSourceId"), dataSourceId},
                {QStringLiteral("displayed"), displayed}};
    }
    return error(QStringLiteral("Unsupported data source GUI action"), QStringLiteral("UNSUPPORTED_TOOL"));
}

} // namespace DeepLux
