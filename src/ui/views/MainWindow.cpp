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

#ifdef DEEPLUX_BUILD_TESTS
AgentChatPanel* MainWindow::agentChatPanel() const {
    return m_agentChatPanel.data();
}
#endif

// 前向声明
class FlowCanvas;
class ModuleInspectorPanel;

/**
 * @brief 参数编辑撤销命令
 *
 * 同时更新工程（Project::setModuleParam）和运行时模块（IModule::setParam）。
 * undo/redo 均走此路径，确保两者保持一致。
 */
class SetModuleParamCommand : public QUndoCommand {
public:
    SetModuleParamCommand(IModule* module, Project* project, const QString& instanceId, const QJsonObject& before,
                          const QJsonObject& after, ModuleInspectorPanel* inspector, std::function<void(bool)> result,
                          QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_module(module), m_project(project), m_inspector(inspector), m_instanceId(instanceId),
          m_before(before), m_after(after), m_result(std::move(result)),
          m_expectedInstanceGeneration(project->parameterInstanceGeneration(instanceId)) {
        for (const QString& key : changedKeys(before, after)) {
            m_expected.insert(key, state(before, key));
            m_expectedAgentGenerations.insert(key, project->parameterGenerations(instanceId, key).agent);
        }
        setText(QCoreApplication::translate("MainWindow", "修改参数 %1").arg(instanceId));
    }

    void undo() override {
        apply(m_before);
    }
    void redo() override {
        apply(m_after);
    }

private:
    struct ValueState {
        bool present = false;
        QJsonValue value;
    };

    static QSet<QString> changedKeys(const QJsonObject& before, const QJsonObject& after) {
        QSet<QString> keys;
        for (auto it = before.constBegin(); it != before.constEnd(); ++it) {
            if (!after.contains(it.key()) || after.value(it.key()) != it.value())
                keys.insert(it.key());
        }
        for (auto it = after.constBegin(); it != after.constEnd(); ++it) {
            if (!before.contains(it.key()))
                keys.insert(it.key());
        }
        return keys;
    }

    static ValueState state(const QJsonObject& object, const QString& key) {
        return ValueState{object.contains(key), object.value(key)};
    }

    void expire() {
        if (m_invalid)
            return;
        m_invalid = true;
        if (m_result)
            m_result(false);
    }

    void apply(const QJsonObject& target) {
        if (m_invalid) {
            if (m_result)
                m_result(false);
            return;
        }
        Project* project = m_project.data();
        IModule* module = m_module.data();
        if (!project || ProjectManager::instance().currentProject() != project || !module ||
            project->parameterInstanceGeneration(m_instanceId) != m_expectedInstanceGeneration) {
            expire();
            return;
        }
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        if (!current) {
            expire();
            return;
        }

        QJsonObject candidate = current->params;
        const QList<QString> keys = m_expectedAgentGenerations.keys();
        for (const QString& key : keys) {
            const ValueState expected = m_expected.value(key);
            const ValueState actual = state(current->params, key);
            const Project::ParameterGenerations generations = project->parameterGenerations(m_instanceId, key);
            if (generations.agent != m_expectedAgentGenerations.value(key) || actual.present != expected.present ||
                (actual.present && actual.value != expected.value)) {
                expire();
                return;
            }
            const ValueState desired = state(target, key);
            if (desired.present)
                candidate.insert(key, desired.value);
            else
                candidate.remove(key);
        }

        QJsonObject effective = module->defaultParams();
        for (auto it = candidate.constBegin(); it != candidate.constEnd(); ++it)
            effective.insert(it.key(), it.value());
        QString validationError;
        if (!module->validateParams(effective, validationError)) {
            expire();
            return;
        }

        QJsonObject runtimeParams = module->currentParams();
        const QJsonObject defaults = module->defaultParams();
        for (const QString& key : keys) {
            if (candidate.contains(key))
                runtimeParams.insert(key, candidate.value(key));
            else if (defaults.contains(key))
                runtimeParams.insert(key, defaults.value(key));
            else
                runtimeParams.remove(key);
        }
        module->setParams(runtimeParams);
        ModuleInstance updated = *current;
        updated.params = candidate;
        project->updateModule(m_instanceId, updated, Project::PositionChangeSource::Unspecified,
                              Project::ParameterChangeSource::Gui);
        for (const QString& key : keys)
            m_expected.insert(key, state(candidate, key));
        if (m_result)
            m_result(true);

        // 撤销/重做后延迟刷新检查器
        if (m_inspector && m_inspector->currentInstanceId() == m_instanceId) {
            QPointer<ModuleInspectorPanel> inspector = m_inspector;
            QMetaObject::invokeMethod(
                inspector.data(),
                [inspector]() {
                    if (inspector)
                        inspector->refreshFromModule();
                },
                Qt::QueuedConnection);
        }
    }

    QPointer<IModule> m_module;
    QPointer<Project> m_project;
    QPointer<ModuleInspectorPanel> m_inspector;
    QString m_instanceId;
    QJsonObject m_before;
    QJsonObject m_after;
    QHash<QString, ValueState> m_expected;
    QHash<QString, quint64> m_expectedAgentGenerations;
    std::function<void(bool)> m_result;
    quint64 m_expectedInstanceGeneration = 0;
    bool m_invalid = false;
};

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

QString pluginConfigDialogStyle(bool isDark) {
    const QString bg = isDark ? QStringLiteral("#1e1e1e") : QStringLiteral("#f5f5f5");
    const QString surface = isDark ? QStringLiteral("#252525") : QStringLiteral("#ffffff");
    const QString border = isDark ? QStringLiteral("#3b4148") : QStringLiteral("#dce2e8");
    const QString text = isDark ? QStringLiteral("#ffffff") : QStringLiteral("#212121");
    const QString secondary = isDark ? QStringLiteral("#3a3a3a") : QStringLiteral("#f3f4f6");
    const QString secondaryHover = isDark ? QStringLiteral("#4a4a4a") : QStringLiteral("#e5e7eb");

    return QStringLiteral(
               "QDialog#PluginConfigDialog { background-color: %1; color: %4; }"
               "QDialog#PluginConfigDialog QScrollArea#PluginConfigScrollArea { background-color: %1; border: none; }"
               "QDialog#PluginConfigDialog QScrollArea#PluginConfigScrollArea QWidget { background-color: %2; }"
               "QDialog#PluginConfigDialog QPushButton#PluginConfigOkButton { background-color: #0078d7; color: "
               "#ffffff; "
               "border: 1px solid #005a9e; border-radius: 4px; padding: 5px 14px; min-height: 28px; }"
               "QDialog#PluginConfigDialog QPushButton#PluginConfigOkButton:hover { background-color: #1e8ad6; }"
               "QDialog#PluginConfigDialog QPushButton#PluginConfigCancelButton { background-color: %5; color: %4; "
               "border: 1px solid %3; border-radius: 4px; padding: 5px 14px; min-height: 28px; }"
               "QDialog#PluginConfigDialog QPushButton#PluginConfigCancelButton:hover { background-color: %6; }")
        .arg(bg, surface, border, text, secondary, secondaryHover);
}

void applyPluginConfigTheme(QWidget* root, bool isDark) {
    if (!root) {
        return;
    }

    const QString surface = isDark ? QStringLiteral("#252525") : QStringLiteral("#ffffff");
    const QString input = isDark ? QStringLiteral("#333333") : QStringLiteral("#ffffff");
    const QString border = isDark ? QStringLiteral("#555555") : QStringLiteral("#cccccc");
    const QString text = isDark ? QStringLiteral("#ffffff") : QStringLiteral("#212121");
    const QString accent = QStringLiteral("#0078d7");
    const QString hover = isDark ? QStringLiteral("#1e8ad6") : QStringLiteral("#1e8ad6");
    const QString spinButton = isDark ? QStringLiteral("#444444") : QStringLiteral("#e5e7eb");
    const QString spinHover = isDark ? QStringLiteral("#555555") : QStringLiteral("#d1d5db");

    const QString containerStyle = QStringLiteral("background-color: %1; color: %2;").arg(surface, text);
    const QString labelStyle = QStringLiteral("color: %1; background-color: transparent; border: none;").arg(text);
    const QString inputStyle =
        QStringLiteral("QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QTextEdit { background-color: %1; color: %2; "
                       "border: 1px solid %3; border-radius: 4px; padding: 5px 8px; min-height: 26px; }"
                       "QLineEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus, QComboBox:focus, QTextEdit:focus { "
                       "border: 1px solid %4; }"
                       "QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, "
                       "QDoubleSpinBox::down-button { background-color: %5; border-radius: 2px; }"
                       "QSpinBox::up-button:hover, QSpinBox::down-button:hover, QDoubleSpinBox::up-button:hover, "
                       "QDoubleSpinBox::down-button:hover { background-color: %6; }"
                       "QComboBox QAbstractItemView { background-color: %1; color: %2; border: 1px solid %3; "
                       "selection-background-color: %4; selection-color: #ffffff; outline: 0; }"
                       "QComboBox::drop-down { border: none; width: 20px; }"
                       "QComboBox::down-arrow { image: none; border-left: 5px solid transparent; "
                       "border-right: 5px solid transparent; border-top: 5px solid %2; }")
            .arg(input, text, border, accent, spinButton, spinHover);
    const QString buttonStyle =
        QStringLiteral("QPushButton { background-color: %1; color: #ffffff; border: 1px solid #005a9e; "
                       "border-radius: 4px; padding: 5px 14px; min-height: 28px; }"
                       "QPushButton:hover { background-color: %2; }"
                       "QPushButton:disabled { background-color: %3; color: %4; border-color: %3; }")
            .arg(accent, hover, spinButton, isDark ? QStringLiteral("#9ca3af") : QStringLiteral("#777777"));
    const QString optionStyle =
        QStringLiteral("QCheckBox { color: %1; background-color: transparent; spacing: 6px; }"
                       "QCheckBox::indicator { width: 16px; height: 16px; border: 1px solid %2; "
                       "border-radius: 3px; background-color: %3; }"
                       "QCheckBox::indicator:checked { background-color: %4; border-color: %4; }")
            .arg(text, border, input, accent);
    const QString groupStyle =
        QStringLiteral("QGroupBox { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; "
                       "font-weight: bold; margin-top: 12px; padding-top: 12px; }"
                       "QGroupBox::title { subcontrol-origin: margin; left: 12px; padding: 0 4px; "
                       "background-color: %1; }")
            .arg(surface, text, border);

    if (QLayout* rootLayout = root->layout()) {
        const QMargins margins = rootLayout->contentsMargins();
        if (margins.isNull())
            rootLayout->setContentsMargins(12, 12, 12, 12);
        rootLayout->setSpacing(qMax(rootLayout->spacing(), 8));
    }

    for (QFormLayout* form : root->findChildren<QFormLayout*>()) {
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        form->setHorizontalSpacing(12);
        form->setVerticalSpacing(10);
    }

    QList<QWidget*> widgets{root};
    widgets.append(root->findChildren<QWidget*>());
    for (QWidget* widget : widgets) {
        if (qobject_cast<QLineEdit*>(widget) || qobject_cast<QSpinBox*>(widget) ||
            qobject_cast<QDoubleSpinBox*>(widget) || qobject_cast<QComboBox*>(widget) ||
            qobject_cast<QTextEdit*>(widget)) {
            widget->setStyleSheet(inputStyle);
            widget->setMinimumHeight(qMax(widget->minimumHeight(), widget->fontMetrics().height() + 14));
        } else if (qobject_cast<QPushButton*>(widget)) {
            widget->setStyleSheet(buttonStyle);
        } else if (QLabel* label = qobject_cast<QLabel*>(widget)) {
            label->setWordWrap(true);
            label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            label->setMinimumHeight(qMax(label->minimumHeight(), label->fontMetrics().height() + 6));
            label->setStyleSheet(labelStyle);
        } else if (qobject_cast<QCheckBox*>(widget)) {
            widget->setStyleSheet(optionStyle);
        } else if (qobject_cast<QGroupBox*>(widget)) {
            widget->setStyleSheet(groupStyle);
        } else {
            widget->setStyleSheet(containerStyle);
        }
    }
}
} // namespace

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
                    const auto cloud = MeasurementData::pointCloud(out, nullptr);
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

    // Connect viewport creating to forward picking signals
    connect(m_displayManager, &DisplayManager::viewportCreated, this, &MainWindow::onViewportCreated);
    // 关掉显示着点云的视口后，渲染模式菜单不能停留在「仍然可用」的状态。
    connect(m_displayManager, &DisplayManager::viewportDestroyed, this, &MainWindow::updateRenderModeComboForViewports);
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
            if (cloudBounds &&
                (m_fitOverlayAppliedViewportId != viewportId || m_fitOverlayAppliedCloudBounds != cloudBounds)) {
                updateFitResultOverlay3D(m_latestDisplayFrame.moduleDataSnapshot);
            }
        }
    });

    // Connect Agent action log to UI (will be set after m_agentActionLogWidget is created)

    // 阶段 9: 加载持久化设置
    loadSettings();
}

MainWindow::~MainWindow() {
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

    int totalPlugins =
        PluginManager::instance().availableModules().size() + PluginManager::instance().availableCameras().size();

    connect(
        &PluginManager::instance(), &PluginManager::pluginLoaded, this,
        [this](const QString& name) {
            m_splashScreen->appendLog(QString("<span style='color: #3498db;'>✓</span> %1").arg(name));
        },
        Qt::QueuedConnection);

    connect(
        &PluginManager::instance(), &PluginManager::pluginLoadFailed, this,
        [this](const QString& name, const QString& error) {
            Q_UNUSED(error);
            m_failedPlugins.append(name);
            m_splashScreen->appendLog(QString("<span style='color: #e94560;'>✗</span> %1").arg(name));
        },
        Qt::QueuedConnection);

    connect(
        &PluginManager::instance(), &PluginManager::pluginLoadProgress, this,
        [this, totalPlugins](int current, int total, const QString& name) {
            const int progressTotal = qMax(1, total);
            int progress = 30 + (current * 65) / progressTotal;
            m_splashScreen->setProgress(progress, tr("加载: %1 (%2/%3)").arg(name).arg(current).arg(total));
        },
        Qt::QueuedConnection);

    connect(
        &PluginManager::instance(), &PluginManager::allPluginsLoaded, this,
        [this]() {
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
        Qt::QueuedConnection);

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
    if (m_displayManager) {
        clearMeasurementOverlays();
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
        }
    }

    // 刷新数据源面板
    if (m_dataSourcePanel) {
        m_dataSourcePanel->refreshFromProject(project);
    }
    updateProjectContext(project);

    // 连接 Project 信号
    disconnect(project, nullptr, this, nullptr);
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
        for (const ModuleInstance& module : project->modules()) {
            markModuleDirty(module.id);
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
        for (const ModuleInstance& module : project->modules()) {
            markModuleDirty(module.id);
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
            for (const ModuleInstance& module : project->modules()) {
                markModuleDirty(module.id);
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
}

void MainWindow::onProjectClosed() {
    if (m_flowLayoutCoordinator) {
        m_flowLayoutCoordinator->setProject(nullptr);
    }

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
    if (m_displayManager) {
        clearMeasurementOverlays();
    }

    // P0: 先清空检查器，防止悬空模块指针
    m_selectedModuleId.clear();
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
    updateProjectContext(nullptr);
}

void MainWindow::onViewportCreated(const QString& /*viewportId*/, ViewportWidget* viewport) {
    if (!viewport)
        return;
    installViewportColorModeMenu(viewport);
    // 视口也是一块区域面板，角部同样要圆（标题条与底部状态条都是面板色）。
    attachPanelCorner(viewport);
    refreshPanelCorners();
    const QString viewportId = viewport->viewportId();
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

        if (target->isImage() && QImage(target->filePath).isNull())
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

    if (ext == "ply") {
        ok = PlyLoader::load(filePath, pc, error);
    } else if (ext == "tif" || ext == "tiff") {
        TiffLoader::Config cfg;
        cfg.step = (fileInfo.size() > LARGE_TIFF_THRESHOLD) ? TIFF_STEP_LARGE : TIFF_STEP_NORMAL;
        ok = TiffLoader::load(filePath, pc, error, cfg);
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
        cv::Mat mat = cv::imread(filePath.toStdString(), cv::IMREAD_UNCHANGED);
        Logger::instance().info(QString("[imp3D] cv::imread: empty=%1, type=%2, channels=%3")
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

// ========== 阶段 8: 高级配置弹窗 ==========

void MainWindow::openAdvancedPluginConfig(const QString& instanceId) {
    if (instanceId.isEmpty() || !m_flowModules.contains(instanceId)) {
        return;
    }

    IModule* module = m_flowModules.value(instanceId);
    if (!module) {
        return;
    }

    // Keep the runtime-effective values for draft comparison and the sparse
    // project values for exact Undo (missing keys must not become JSON null).
    const QJsonObject effectiveParamsBefore = module->currentParams();
    Project* projectAtOpen = ProjectManager::instance().currentProject();
    const std::optional<ModuleInstance> instanceAtOpen =
        projectAtOpen ? projectAtOpen->moduleById(instanceId) : std::nullopt;
    const QJsonObject projectParamsBefore = instanceAtOpen ? instanceAtOpen->params : QJsonObject{};
    QPointer<Project> projectPtrAtOpen(projectAtOpen);

    // 阶段 1: 创建草稿模块（clone），配置控件绑定草稿，不直接修改运行模块
    IModule* draft = module->clone();
    if (!draft) {
        Logger::instance().warning(tr("该模块不支持克隆，无法打开配置"), "Config");
        return;
    }

    QWidget* configWidget = draft->createConfigWidget();
    if (!configWidget) {
        delete draft;
        Logger::instance().warning(tr("该模块没有配置选项"), "Config");
        return;
    }

    QString displayName = instanceId;
    QTreeWidgetItem* item = m_processTreeController ? m_processTreeController->instanceItem(instanceId) : nullptr;
    if (item) {
        displayName = item->text(0);
    }

    QDialog* dialog = new QDialog(this);
    dialog->setObjectName("PluginConfigDialog");
    dialog->setWindowTitle(tr("配置 - %1").arg(displayName));
    dialog->setMinimumSize(460, 480);
    dialog->setStyleSheet(pluginConfigDialogStyle(m_isDarkTheme));
    QVBoxLayout* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);
    addMeasurementConfigAction(layout, module->moduleId(), instanceId, dialog);
    configWidget->setObjectName("PluginConfigContent");
    applyPluginConfigTheme(configWidget, m_isDarkTheme);
    QScrollArea* scrollArea = new QScrollArea(dialog);
    scrollArea->setObjectName("PluginConfigScrollArea");
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setWidget(configWidget);
    layout->addWidget(scrollArea, 1);

    // 阶段 1: 校验错误提示标签
    QLabel* errorLabel = new QLabel(dialog);
    errorLabel->setObjectName("PluginConfigErrorLabel");
    errorLabel->setStyleSheet(
        QString("color: %1; font-weight: bold; padding: 4px;").arg(m_isDarkTheme ? "#F87171" : "#DC2626"));
    errorLabel->setWordWrap(true);
    errorLabel->hide();
    layout->addWidget(errorLabel);

    QHBoxLayout* btnLayout = new QHBoxLayout();
    QPushButton* okBtn = new QPushButton(tr("确定"));
    okBtn->setObjectName("PluginConfigOkButton");
    okBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Confirm, 16, QColor("#16A34A")));
    QPushButton* cancelBtn = new QPushButton(tr("取消"));
    cancelBtn->setObjectName("PluginConfigCancelButton");
    cancelBtn->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Cancel, 16, QColor("#DC2626")));
    btnLayout->addStretch();
    btnLayout->addWidget(okBtn);
    btnLayout->addWidget(cancelBtn);
    layout->addLayout(btnLayout);

    // 校验、忙态复验和实际提交均在 dialog 仍打开时完成；拒绝时保留草稿。
    QPointer<IModule> modulePtr(module);
    QPointer<IModule> draftPtr(draft);
    connect(okBtn, &QPushButton::clicked, this,
            [this, modulePtr, draftPtr, errorLabel, dialog, effectiveParamsBefore, projectParamsBefore,
             projectPtrAtOpen, displayName, instanceId]() {
                if (!modulePtr || !draftPtr)
                    return;
                if (rejectBusyFlowEdit(tr("提交模块配置"))) {
                    errorLabel->setText(tr("运行或维护期间不能提交配置；草稿已保留"));
                    errorLabel->show();
                    return;
                }
                const QJsonObject draftParams = draftPtr->currentParams();
                QString error;
                if (!modulePtr->validateParams(draftParams, error)) {
                    errorLabel->setText(error);
                    errorLabel->show();
                    return;
                }

                Project* project = ProjectManager::instance().currentProject();
                const std::optional<ModuleInstance> current = project ? project->moduleById(instanceId) : std::nullopt;
                if (!project || project != projectPtrAtOpen.data() || !current || !m_paramUndoStack) {
                    errorLabel->setText(tr("工程或模块已关闭，配置未提交"));
                    errorLabel->show();
                    return;
                }
                QJsonObject projectParamsAfter = projectParamsBefore;
                QSet<QString> candidateKeys;
                for (auto it = effectiveParamsBefore.constBegin(); it != effectiveParamsBefore.constEnd(); ++it)
                    candidateKeys.insert(it.key());
                for (auto it = draftParams.constBegin(); it != draftParams.constEnd(); ++it)
                    candidateKeys.insert(it.key());
                for (const QString& key : candidateKeys) {
                    if (key.startsWith('_'))
                        continue;
                    const bool beforePresent = effectiveParamsBefore.contains(key);
                    const bool afterPresent = draftParams.contains(key);
                    if (beforePresent == afterPresent &&
                        (!beforePresent || effectiveParamsBefore.value(key) == draftParams.value(key)))
                        continue;
                    if (afterPresent)
                        projectParamsAfter.insert(key, draftParams.value(key));
                    else
                        projectParamsAfter.remove(key);
                }
                if (projectParamsAfter != projectParamsBefore) {
                    auto applied = std::make_shared<bool>(false);
                    m_paramUndoStack->push(new SetModuleParamCommand(
                        modulePtr, project, instanceId, projectParamsBefore, projectParamsAfter, m_inspectorPanel,
                        [this, displayName, applied](bool succeeded) {
                            *applied = succeeded;
                            if (!succeeded)
                                statusBar()->showMessage(tr("配置 %1 已过期，未应用任何更改").arg(displayName), 5000);
                        }));
                    if (!*applied) {
                        errorLabel->setText(tr("配置期间参数已被其他入口修改；草稿仍保留，请重新确认"));
                        errorLabel->show();
                        return;
                    }
                }

                if (draftParams.value("_clearPointsRequested").toBool())
                    QMetaObject::invokeMethod(modulePtr, "clearPointsPublic", Qt::DirectConnection);

                if (m_inspectorPanel && m_selectedModuleId == instanceId) {
                    QPointer<ModuleInspectorPanel> inspector = m_inspectorPanel;
                    QMetaObject::invokeMethod(
                        this,
                        [inspector]() {
                            if (inspector)
                                inspector->refreshFromModule();
                        },
                        Qt::QueuedConnection);
                }
                m_modulesNeedSync = true;
                Logger::instance().info(tr("模块参数已更新：%1").arg(displayName), "Config");
                dialog->accept();
            });
    connect(cancelBtn, &QPushButton::clicked, dialog, &QDialog::reject);

    // exec() 返回后 delete dialog，级联销毁所有子对象（含 configWidget、scrollArea 等）。
    const int result = dialog->exec();
    delete dialog;
    delete draft;

    if (result != QDialog::Accepted) {
        Logger::instance().info(tr("已取消配置修改：%1").arg(displayName), "Config");
    }
}

// ========== 阶段 8: 聚焦模式 ==========

void MainWindow::toggleFocusMode() {
    m_focusMode = !m_focusMode;
    if (m_focusModeAction && m_focusModeAction->isChecked() != m_focusMode) {
        const QSignalBlocker blocker(m_focusModeAction);
        m_focusModeAction->setChecked(m_focusMode);
    }

    if (m_focusMode) {
        m_focusSavedMainSizes = m_mainSplitter->sizes();
        m_focusSavedRightTopSizes = m_rightTopSplitter->sizes();
        m_focusSavedRightSplitterSizes = m_rightSplitter->sizes();
        m_focusSavedLogVisible = m_logDock ? m_logDock->isVisible() : false;

        if (m_toolBoxDock)
            m_toolBoxDock->setVisible(false);
        if (m_processTabWidget)
            m_processTabWidget->parentWidget()->setVisible(false);
        if (m_inspectorPanel)
            m_inspectorPanel->setVisible(false);
        if (m_logDock)
            m_logDock->setVisible(false);
    } else {
        if (m_processTabWidget)
            m_processTabWidget->parentWidget()->setVisible(true);
        if (m_inspectorPanel && !m_inspectorClosed)
            m_inspectorPanel->setVisible(true);
        // 高: 恢复日志面板到进入焦点前状态
        if (m_logDock)
            m_logDock->setVisible(m_focusSavedLogVisible);

        if (!m_focusSavedMainSizes.isEmpty())
            m_mainSplitter->setSizes(m_focusSavedMainSizes);
        if (!m_focusSavedRightTopSizes.isEmpty())
            m_rightTopSplitter->setSizes(m_focusSavedRightTopSizes);
        if (!m_focusSavedRightSplitterSizes.isEmpty())
            m_rightSplitter->setSizes(m_focusSavedRightSplitterSizes);
        updateToolPanelResponsiveVisibility();
    }
}

void MainWindow::_phase8_openAdvancedPluginConfig(const QString& instanceId) {
    openAdvancedPluginConfig(instanceId);
}

void MainWindow::_phase8_toggleFocusMode() {
    toggleFocusMode();
}

void MainWindow::clearExecutionHighlight(QTreeWidgetItem* item) {
    if (!item) {
        return;
    }
    // 使用 data role 替代 setBackground — 清除状态
    item->setData(0, Qt::UserRole + 5, QString());
    item->setIcon(1, QIcon());
    if (m_flowCanvas) {
        m_flowCanvas->setNodeExecutionState(item->data(0, Qt::UserRole + 1).toString(), QString(), QString());
    }
}

#ifdef DEEPLUX_BUILD_TESTS
void MainWindow::setProcessItemStatusForTest(int topLevelIndex, const QString& status, const QString& timeText) {
    if (!m_processTreeController) {
        return;
    }
    setProcessItemStatus(m_processTreeController->topLevelItem(topLevelIndex), status, timeText);
}
#endif

void MainWindow::setProcessItemStageText(QTreeWidgetItem* item, const QString& text) {
    if (!item) {
        return;
    }
    // 阶段文字（如「等待拾取 1/2」）是运行中的更具体状态，单独写入右列；
    // 不塞进 setProcessItemStatus 的 timeText，避免与「运行中不显示耗时」的契约互相覆盖。
    item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
    item->setText(1, text);
    item->setFont(1, QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 2));
}

void MainWindow::setProcessItemStatus(QTreeWidgetItem* item, const QString& status, const QString& timeText) {
    if (!item) {
        return;
    }
    // P1: 用 DecorationRole 渲染状态点，而非只存 UserRole
    item->setData(0, Qt::UserRole + 5, status);
    if (m_flowCanvas) {
        m_flowCanvas->setNodeExecutionState(item->data(0, Qt::UserRole + 1).toString(), status, timeText);
    }
    // 状态点由 ProcessNodeDelegate 画在第 0 列最左；此处只准备可见文字语义。
    const ThemeTokens stateTokens = ThemeManager::tokens(m_isDarkTheme);
    QString statusText = status;
    if (status == "running") {
        statusText = tr("运行中");
    } else if (status == "success") {
        statusText = tr("成功");
    } else if (status == "failure") {
        statusText = tr("失败");
    } else if (status == "dirty") {
        statusText = tr("待更新");
    } else if (status == "paused") {
        statusText = tr("已暂停");
    } else if (status == "skipped") {
        statusText = tr("已跳过");
    }
    // 色点之外保留文字状态（tooltip），避免灰度下单一颜色承载状态。
    item->setToolTip(0, statusText);
    // 状态点已由 ProcessNodeDelegate 画在第 0 列最左（设计稿 .node .st），
    // 不再占用第 1 列的 DecorationRole，否则会和耗时文字挤在同一格里。
    item->setIcon(1, QIcon());
    // 设计稿 .node .ms：耗时用次级文字色，运行中跟随主色。
    item->setForeground(1, QColor(status == QLatin1String("running") ? stateTokens.accent : stateTokens.text2));
    if (status == QLatin1String("running")) {
        // 运行中右列显示可见状态文字，占用原耗时列；该行不显示耗时。
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setText(1, tr("运行中"));
        item->setFont(1, QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 2));
    } else if (!timeText.isEmpty()) {
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setText(1, timeText);
        item->setFont(1, QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 2));
    } else {
        // 非运行中且没有耗时数据时清空右列，避免残留上一轮的「运行中」。
        item->setText(1, QString());
    }
}

void MainWindow::showProcessModuleOutput(QTreeWidgetItem* item, bool userInitiated) {
    if (!item || item->data(0, Qt::UserRole).toString() != QStringLiteral("flow_item")) {
        return;
    }

    const QString instanceId = item->data(0, Qt::UserRole + 1).toString();
    if (instanceId.isEmpty()) {
        return;
    }

    // 统一走 selectModule 入口
    // 树点击仍负责展开检查器并保持原固定行为，但同一模块已显示时不重建属性控件。
    selectModule(instanceId, userInitiated, userInitiated, false);
}

void MainWindow::pushParamCommand(const QString& instanceId, const QString& key, const QVariant& value) {
    if (!m_paramUndoStack)
        return;

    Project* project = ProjectManager::instance().currentProject();
    IModule* module = m_flowModules.value(instanceId, nullptr);

    const std::optional<ModuleInstance> instance = project ? project->moduleById(instanceId) : std::nullopt;
    if (!module || !instance)
        return;
    const QJsonObject before = instance->params;
    QJsonObject after = before;
    after.insert(key, QJsonValue::fromVariant(value));
    auto* cmd = new SetModuleParamCommand(
        module, project, instanceId, before, after, m_inspectorPanel, [this, key](bool succeeded) {
            if (!succeeded)
                statusBar()->showMessage(tr("参数 %1 的撤销已失效，工程未修改").arg(key), 5000);
        });
    m_paramUndoStack->push(cmd);
}

bool MainWindow::rejectBusyFlowEdit(const QString& action) {
    if (!RunEngine::instance().isBusy())
        return false;
    statusBar()->showMessage(tr("运行或维护期间不能%1").arg(action), 5000);
    return true;
}

void MainWindow::markModuleDirty(const QString& instanceId) {
    if (instanceId.isEmpty()) {
        return;
    }

    QSet<QString> affected{instanceId};
    if (Project* project = ProjectManager::instance().currentProject()) {
        const QList<ModuleConnection> connections = project->connections();
        if (connections.isEmpty()) {
            bool downstream = false;
            for (const ModuleInstance& module : project->modules()) {
                downstream = downstream || module.id == instanceId;
                if (downstream) {
                    affected.insert(module.id);
                }
            }
        } else {
            QStringList pending{instanceId};
            while (!pending.isEmpty()) {
                const QString source = pending.takeFirst();
                for (const ModuleConnection& connection : connections) {
                    if (connection.fromModuleId == source && !affected.contains(connection.toModuleId)) {
                        affected.insert(connection.toModuleId);
                        pending.append(connection.toModuleId);
                    }
                }
            }
        }
    }

    RunEngine& engine = RunEngine::instance();
    for (const QString& id : affected) {
        m_dirtyModuleIds.insert(id);
        m_moduleExecutionTimes.remove(id);
        engine.invalidateModuleOutput(id);
        if (m_processTreeController) {
            setProcessItemStatus(m_processTreeController->instanceItem(id), QStringLiteral("dirty"), tr("待运行"));
        }
    }
    if (m_inspectorPanel && affected.contains(m_selectedModuleId)) {
        m_inspectorPanel->setDirty(true);
    }
}

#ifdef DEEPLUX_BUILD_TESTS
void MainWindow::registerFlowModule(const QString& instanceId, IModule* module) {
    IModule* replaced = nullptr;
    if (IModule* previous = m_flowModules.value(instanceId, nullptr); previous && previous != module) {
        const bool borrowed = m_borrowedFlowModulesForTest.remove(previous) > 0;
        const auto guard = m_flowModuleGuardsForTest.find(previous);
        const bool alreadyDestroyed = guard != m_flowModuleGuardsForTest.end() && guard.value().isNull();
        const bool stillInEngine = RunEngine::instance().modules().contains(qobject_cast<ModuleBase*>(previous));
        m_flowModuleGuardsForTest.remove(previous);
        m_flowModules.remove(instanceId);
        if (!borrowed && !alreadyDestroyed && !stillInEngine)
            replaced = previous;
    }
    // Test/support integrations may register an already-created ModuleBase directly rather than through
    // PluginManager::createModule. Preserve the project-declared type identity in that case.
    if (ModuleBase* moduleBase = qobject_cast<ModuleBase*>(module)) {
        if (!moduleBase->property("deeplux.pluginId").isValid()) {
            const auto instance = ProjectManager::instance().currentProject()
                                      ? ProjectManager::instance().currentProject()->moduleById(instanceId)
                                      : std::nullopt;
            if (instance)
                moduleBase->setProperty("deeplux.pluginId", instance->moduleId);
        }
    }
    m_flowModules.insert(instanceId, module);
    m_borrowedFlowModulesForTest.remove(module);
    if (QObject* object = dynamic_cast<QObject*>(module))
        m_flowModuleGuardsForTest.insert(module, object);
    if (m_selectedModuleId == instanceId)
        selectModule(instanceId, false, true);
    if (replaced) {
        replaced->shutdown();
        if (!PluginManager::instance().destroyModule(replaced))
            delete replaced;
    }
}

void MainWindow::registerBorrowedFlowModule(const QString& instanceId, IModule* module) {
    registerFlowModule(instanceId, module);
    m_borrowedFlowModulesForTest.insert(module);
}
#endif

void MainWindow::setInspectorVisibility(bool visible) {
    if (!m_inspectorPanel)
        return;

    if (!visible) {
        if (m_inspectorClosed && !m_inspectorPanel->isVisible())
            return;
        m_inspectorClosed = true;
        m_inspectorPanel->setVisible(false);
        m_inspectorPanel->clear();
        return;
    }

    const bool wasClosed = m_inspectorClosed;
    m_inspectorClosed = false;
    m_inspectorPanel->setVisible(true);
    if (!wasClosed)
        return;

    Project* project = ProjectManager::instance().currentProject();
    if (project && !m_selectedModuleId.isEmpty() && project->findModule(m_selectedModuleId))
        selectModule(m_selectedModuleId, true);
    else {
        m_inspectorPanel->clear();
        adaptInspectorLayout();
    }
}

#ifdef DEEPLUX_BUILD_TESTS
void MainWindow::resetInspectorClosed() {
    m_inspectorClosed = false;
    if (m_inspectorPanel) {
        m_inspectorPanel->setVisible(true);
    }
}
#endif

void MainWindow::selectModule(const QString& instanceId, bool revealInspector, bool force, bool refreshInspector) {
    // 如果检查器已固定且 instanceId 不同，不切换
    if (!force && m_inspectorPanel && m_inspectorPanel->isPinned() && !m_selectedModuleId.isEmpty() &&
        instanceId != m_selectedModuleId) {
        const QString pinnedId = m_selectedModuleId;
        QTimer::singleShot(0, this, [this, pinnedId]() {
            if (!m_inspectorPanel || !m_inspectorPanel->isPinned() || m_selectedModuleId != pinnedId) {
                return;
            }
            if (m_processTreeController) {
                if (QTreeWidgetItem* item = m_processTreeController->instanceItem(pinnedId)) {
                    QSignalBlocker blocker(m_processTree);
                    m_processTreeController->setCurrentItem(item);
                }
            }
            if (m_flowCanvas) {
                QSignalBlocker blocker(m_flowCanvas);
                m_flowCanvas->selectNode(pinnedId);
            }
        });
        return;
    }

    // 切换模块即结束上一个 CropImage 的视窗框选会话，避免在新模块视口里继续写入旧参数。
    if (m_cropRegionPick.active() && instanceId != m_cropRegionPick.instanceId)
        endCropRegionPick();

    // 如果检查器已关闭且用户显式重新打开（revealInspector=true）
    if (m_inspectorClosed && revealInspector) {
        m_inspectorClosed = false;
        if (m_inspectorPanel) {
            m_inspectorPanel->setVisible(true);
        }
        adaptInspectorLayout();
    }

    // 如果检查器已关闭，不自动展开
    if (m_inspectorClosed && !revealInspector) {
        m_selectedModuleId = instanceId;
        if (m_flowCanvas) {
            m_flowCanvas->scene()->clearSelection();
            FlowNodeItem* nodeItem = m_flowCanvas->nodeItem(instanceId);
            if (nodeItem) {
                QSignalBlocker blocker(m_flowCanvas);
                nodeItem->setSelected(true);
            }
        }
        return;
    }

    m_selectedModuleId = instanceId;

    if (IModule* module = m_flowModules.value(instanceId, nullptr);
        module && module->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput")) {
        m_activeMeasurementInputId = instanceId;
    }

    if (instanceId.isEmpty()) {
        // 清空选择（含关闭检查器路径）：同步清除测量叠加，避免旧结果残留
        if (m_inspectorPanel) {
            m_inspectorPanel->clear();
        }
        if (m_flowCanvas) {
            m_flowCanvas->scene()->clearSelection();
        }
        clearMeasurementOverlays();
        return;
    }

    QTreeWidgetItem* selectedTreeItem = nullptr;

    // 同步流程树选中（用 QSignalBlocker 防止递归选择）
    if (m_processTreeController) {
        selectedTreeItem = m_processTreeController->instanceItem(instanceId);
        if (selectedTreeItem) {
            QSignalBlocker blocker(m_processTree);
            m_processTreeController->setCurrentItem(selectedTreeItem);
        }
    }

    // 同步画布选中（用 QSignalBlocker 防止递归选择）
    if (m_flowCanvas) {
        FlowNodeItem* nodeItem = m_flowCanvas->nodeItem(instanceId);
        if (nodeItem) {
            QSignalBlocker blocker(m_flowCanvas);
            m_flowCanvas->scene()->clearSelection();
            nodeItem->setSelected(true);
        }
    }

    // 更新检查器
    if (m_inspectorPanel) {
        IModule* module = m_flowModules.value(instanceId, nullptr);
        if (module) {
            // P1-6: 直接用 moduleId() 查询，pluginInfo() 内部支持 id/name/大小写多级匹配
            const QString moduleId = module->moduleId();
            PluginInfo info = PluginManager::instance().pluginInfo(moduleId);
            if (m_inspectorPanel->currentInstanceId() != instanceId || (refreshInspector && force))
                m_inspectorPanel->setModule(module, instanceId, info);
            const bool dirty = m_dirtyModuleIds.contains(instanceId);
            m_inspectorPanel->setDirty(dirty);

            // 阶段 B 复核: 反映启用/断点/备注到检查器
            if (Project* project = ProjectManager::instance().currentProject()) {
                if (auto inst = project->moduleById(instanceId)) {
                    m_inspectorPanel->setRuntimeState(inst->enabled, inst->breakpoint, inst->note);
                }
            }

            // 恢复该节点最近一次的真实执行状态；失败节点可能没有有效图像输出。
            const ImageData output = RunEngine::instance().moduleOutput(instanceId);
            const QString executionState =
                selectedTreeItem ? selectedTreeItem->data(0, Qt::UserRole + 5).toString() : QString();
            const bool hasCompletedState =
                executionState == QStringLiteral("success") || executionState == QStringLiteral("failure");
            if (!dirty && (hasCompletedState || output.isValid())) {
                int elapsed = m_moduleExecutionTimes.value(instanceId, 0);
                m_inspectorPanel->setOutput(output, executionState != QStringLiteral("failure"), elapsed);
            }

            if (revealInspector) {
                // 确保检查器可见（如果被折叠则展开）
                m_inspectorPanel->setVisible(true);
                adaptInspectorLayout();
            }
        } else {
            m_inspectorPanel->clear();
        }
    }

    // 同时显示模块输出到主视图（传入模块身份，记录模块→视口归属）
    const ImageData output = RunEngine::instance().moduleOutput(instanceId);
    const bool displayedCropSource = displayCropSourceForEditing(instanceId);
    if (!displayedCropSource && !m_dirtyModuleIds.contains(instanceId) && output.isValid() &&
        dynamic_cast<IDisplayPort*>(m_flowModules.value(instanceId, nullptr))) {
        displayImage(output, QString(), instanceId);
    }
    // 切换模块后按当前选中支路刷新测量叠加，避免旧支路叠加残留
    // （选中节点不属于任何测量支路时会清除叠加）。
    updateMeasurementResultOnOverlay();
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

void MainWindow::adaptInspectorLayout() {
    if (!m_inspectorPanel) {
        return;
    }

    const int windowWidth = width();
    const int minMainView = 520; // 主视图最小宽度
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    if (m_inspectorClosed || m_inspectorPanel->userOverrideMode()) {
        return;
    }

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
    int flowPanelWidth = 0;
    if (m_rightTopSplitter && m_rightTopSplitter->count() >= 1) {
        flowPanelWidth = m_rightTopSplitter->sizes().value(0, 300);
    }
    const int desiredFlowWidth = (windowWidth < 1200) ? 260 : metrics.flowPanelWidth;
    QWidget* procPanel = findChild<QWidget*>("ProcessPanelWidget");
    if (procPanel) {
        procPanel->setMinimumWidth(desiredFlowWidth);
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

    // 可用宽度 = 窗口宽度 - 左侧 - 流程面板 - splitter handle 宽度
    const int handleW = metrics.splitterHandleWidth * 3;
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

namespace {
bool guiUserHasPermission(const QString& permission) {
    const UserManager& users = UserManager::instance();
    return users.isLoggedIn() && users.currentUser().type != UserType::Guest && users.hasPermission(permission);
}

void showGuiPermissionDenied(QWidget* parent, const QString& action) {
    QMessageBox::warning(parent, QObject::tr("权限不足"),
                         QObject::tr("您没有权限执行此操作：%1。", "Permission denied: %1").arg(action));
}

// 阶段1 §3（计划 §6.3）：GUI 侧未保存三态询问——保存后继续/放弃后继续/取消。
// 无未保存修改时返回值无关紧要（共享判定必然放行）；实际保护判定由
// ProjectManager::resolveUnsavedForSwitch 执行（GUI/CLI/Agent 同一逻辑源）。
ProjectManager::UnsavedPolicy askUnsavedPolicy(QWidget* parent, const QString& title) {
    Project* current = ProjectManager::instance().currentProject();
    if (!current || !current->isModified())
        return ProjectManager::UnsavedPolicy::Cancel;

    QMessageBox box(parent);
    box.setWindowTitle(title);
    box.setIcon(QMessageBox::Warning);
    box.setText(QObject::tr("工程「%1」有未保存的修改，是否先保存？").arg(current->name()));
    QPushButton* saveBtn = nullptr;
    if (guiUserHasPermission(QStringLiteral("Save"))) {
        saveBtn = box.addButton(QObject::tr("保存后继续"), QMessageBox::AcceptRole);
    } else {
        box.setInformativeText(QObject::tr("当前用户没有保存权限，只能放弃修改或取消操作。"));
    }
    QPushButton* discardBtn = box.addButton(QObject::tr("放弃后继续"), QMessageBox::DestructiveRole);
    box.addButton(QObject::tr("取消"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() == saveBtn)
        return ProjectManager::UnsavedPolicy::Save;
    if (box.clickedButton() == discardBtn)
        return ProjectManager::UnsavedPolicy::Discard;
    return ProjectManager::UnsavedPolicy::Cancel; // 关闭对话框等同取消——默认保留当前工程
}

// 阶段1 复审2 R2：返回 false = 应中止整个操作（用户取消「另存为」或保存失败,零副作用）;
// 返回 true 时 *policyOut 为交给 *Checked 入口执行的策略。
// 「保存后继续」对无保存路径的新工程经另存为兑现语义;已有路径的保存由共享守卫完成。
bool prepareUnsavedSwitch(QWidget* parent, const QString& title, ProjectManager::UnsavedPolicy* policyOut) {
    const ProjectManager::UnsavedPolicy policy = askUnsavedPolicy(parent, title);
    *policyOut = policy;
    if (policy != ProjectManager::UnsavedPolicy::Save)
        return true; // Cancel → *Checked 按策略中止(PROJECT_UNSAVED);Discard → 放行
    if (!guiUserHasPermission(QStringLiteral("Save"))) {
        showGuiPermissionDenied(parent, QObject::tr("保存工程"));
        return false;
    }
    Project* current = ProjectManager::instance().currentProject();
    if (!current || !current->isModified() || !current->filePath().isEmpty())
        return true; // 无工程/无修改/已有路径：共享守卫可完成保存语义
    // 无保存路径的新工程 → 「另存为」
    const QString suggested = QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
                                  .filePath(current->name() + QStringLiteral(".dproj"));
    const QString path = QFileDialog::getSaveFileName(parent, QObject::tr("保存工程（另存为）"), suggested,
                                                      QObject::tr("工程文件 (*.dproj)"));
    if (path.isEmpty())
        return false; // 用户取消另存为 → 中止切换（等同取消,零副作用）
    if (!guiUserHasPermission(QStringLiteral("Save"))) {
        showGuiPermissionDenied(parent, QObject::tr("保存工程"));
        return false;
    }
    if (!ProjectManager::instance().saveProject(path)) {
        QMessageBox::critical(parent, title, QObject::tr("保存失败，操作已中止；当前工程保留。"));
        return false; // 保存失败不继续
    }
    return true; // 已落盘（修改标记清零）,共享守卫将放行
}
} // namespace

void MainWindow::closeEvent(QCloseEvent* event) {
    FlowExecutionService& service = FlowExecutionService::instance();
    // 后台执行（设计 §5.3 #7 / §8.1）：以 Service 状态判断是否有 job——Cycle 两轮之间
    // 引擎可能已 Idle，但 Service 仍 Running。有 job 时只请求停止并忽略本次关闭，
    // 由 jobFinished 再次触发 close；不得在 GUI 线程同步等待（gui 模块可能正阻塞回 GUI）。
    if (service.isActive() || RunEngine::instance().isBusy()) {
        m_closeWhenRunFinishes = true;
        if (service.isActive()) {
            m_closeAwaitingServiceJob = true;
            const auto retryDeferredClose = [this]() {
                if (!m_closeAwaitingServiceJob)
                    return;
                m_closeAwaitingServiceJob = false;
                m_closeWhenRunFinishes = false;
                close();
            };
            connect(&service, &FlowExecutionService::jobFinished, this,
                    [retryDeferredClose](FlowExecutionService::JobType, bool) { retryDeferredClose(); });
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
    auto cloud = MeasurementData::pointCloud(image, nullptr);
    if (cloud && !cloud->isEmpty()) {
        m_displayingModuleId.clear();
        m_displayingImage2D = false;
        DisplayData data;
        data.variant() = std::move(*cloud);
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

    Project* proj = ProjectManager::instance().currentProject();
    if (!proj) {
        return;
    }

    QString filePath = proj->filePath();
    if (filePath.isEmpty()) {
        filePath = QFileDialog::getSaveFileName(this, tr("保存工程"), QString(), tr("工程文件 (*.dproj)"));
        if (filePath.isEmpty()) {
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
    updateProjectContext(proj);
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
    if (frame.hasImage() && m_displayManager) {
        m_displayingModuleId = frame.moduleId;
        m_displayingImage2D = true;
        bool displayedDualData = false;
        if (frame.hasSnapshot()) {
            const QVariant pointCloudValue =
                frame.moduleDataSnapshot.value(frame.moduleId).value(QString::fromLatin1(MeasurementKeys::PointCloud));
            if (pointCloudValue.canConvert<PointCloudData>()) {
                PointCloudData cloud = pointCloudValue.value<PointCloudData>();
                if (!cloud.isEmpty()) {
                    DisplayData cloudData;
                    cloudData.variant() = std::move(cloud);
                    m_displayManager->displayDualData(frame.image, cloudData, 0, /*preserveView=*/true);
                    displayedDualData = true;
                }
            }
        }
        if (displayedDualData) {
            if (frame.hasSnapshot())
                updateMeasurementResultOnOverlay();
            return;
        }
        // 后台/周期刷新保留用户缩放与 ROI（设计 §7.4）。
        ImageData image(frame.image);
        image.setCoordinateProvenance(frame.coordinateProvenance);
        DisplayData display(image);
        display.setViewportId(frame.viewportId);
        m_displayManager->displayData(display, 0, /*preserveView=*/true);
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

    int row = m_logTable->rowCount();
    m_logTable->insertRow(row);

    // 时间
    QTableWidgetItem* timeItem = new QTableWidgetItem(entry.timestamp.toString("hh:mm:ss.zzz"));
    const ThemeTokens logTokens = ThemeManager::tokens(m_isDarkTheme);
    timeItem->setForeground(QColor(logTokens.text3));
    timeItem->setFont(QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 2));
    m_logTable->setItem(row, 0, timeItem);

    // 级别：彩色徽标 + 文字级别名，不只依赖颜色。
    QString levelStr = Logger::levelToString(entry.level);
    QTableWidgetItem* levelItem = new QTableWidgetItem(levelStr);
    const QString levelFg = entry.level == LogLevel::Error     ? logTokens.red
                            : entry.level == LogLevel::Warning ? logTokens.warn
                            : entry.level == LogLevel::Success ? logTokens.green
                                                               : logTokens.accent;
    levelItem->setForeground(QColor(levelFg));
    // 底色由 LogLevelBadgeDelegate 画成圆角徽标；整格 setBackground 会铺成方块，破坏行观感。
    levelItem->setFont(QFont(ThemeManager::monoFamily(), ThemeManager::layoutMetrics().baseFontSize - 3));
    levelItem->setTextAlignment(Qt::AlignCenter);
    m_logTable->setItem(row, 1, levelItem);

    // 消息
    QString fullMessage =
        entry.category.isEmpty() ? entry.message : QString("[%1] %2").arg(entry.category, entry.message);
    QTableWidgetItem* msgItem = new QTableWidgetItem(fullMessage);
    m_logTable->setItem(row, 2, msgItem);

    // 自动滚动到最后一行
    m_logTable->scrollToBottom();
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

    // 结构变化后结果缓存失效（与 connectionAdded/Removed 处理保持一致）。
    for (const ModuleInstance& instance : project->modules()) {
        markModuleDirty(instance.id);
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
        actor->setViewportImageProvider([guard](QString* error) -> QImage {
            if (guard) {
                if (ViewportWidget* viewport = guard->primaryDataSourceViewport()) {
                    const QImage image = viewport->currentImage();
                    if (!image.isNull())
                        return image;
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

} // namespace DeepLux
