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

namespace {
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

    // exec() 返回后通过 QPointer 守卫再 delete dialog，避免 exec() 期间主窗口析构导致双重释放。
    QPointer<QDialog> guardedDialog(dialog);
    const int result = dialog->exec();
    delete guardedDialog.data();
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
    if (QObject* object = dynamic_cast<QObject*>(module)) {
        const bool alreadyTracked = m_flowModuleGuardsForTest.contains(module);
        m_flowModuleGuardsForTest.insert(module, object);
        if (!alreadyTracked) {
            connect(object, &QObject::destroyed, this, [this, module]() {
                for (auto it = m_flowModules.begin(); it != m_flowModules.end();) {
                    if (it.value() == module)
                        it = m_flowModules.erase(it);
                    else
                        ++it;
                }
                m_borrowedFlowModulesForTest.remove(module);
                m_flowModuleGuardsForTest.remove(module);
            });
        }
    }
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
        m_selectedRegionId.clear();
        if (m_flowCanvas) {
            m_flowCanvas->scene()->clearSelection();
            FlowNodeItem* nodeItem = m_flowCanvas->nodeItem(instanceId);
            if (nodeItem) {
                QSignalBlocker blocker(m_flowCanvas);
                nodeItem->setSelected(true);
            }
        }
        if (m_measurementResultsPanel) {
            m_measurementResultsPanel->highlightModule(instanceId);
        }
        return;
    }

    m_selectedModuleId = instanceId;
    m_selectedRegionId.clear();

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
        if (m_measurementResultsPanel) {
            m_measurementResultsPanel->highlightModule(QString());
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
            refreshInspectorInputSources(instanceId);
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
    // 多视口绑定路由（Phase 1）：切换选择后仅重渲 FollowSelection 视口（媒体表身份校验），
    // PinnedNode/FlowOverview 视口不被选择抢占；单视口/无同轮帧时内部直接返回。
    refreshSelectionBoundViewports(instanceId);
    // 同步测量结果总表高亮
    if (m_measurementResultsPanel) {
        m_measurementResultsPanel->highlightModule(instanceId);
    }

    // 切换模块后按当前选中支路刷新测量叠加，避免旧支路叠加残留
    // （选中节点不属于任何测量支路时会清除叠加）。
    updateMeasurementResultOnOverlay();
}

void MainWindow::refreshInspectorInputSources(const QString& instanceId) {
    if (!m_inspectorPanel || instanceId.isEmpty()) {
        return;
    }
    IModule* targetModule = m_flowModules.value(instanceId, nullptr);
    Project* project = ProjectManager::instance().currentProject();
    if (!targetModule || !project || m_inspectorPanel->currentInstanceId() != instanceId) {
        m_inspectorPanel->setInputPortBindings({});
        return;
    }

    QList<PortSpec> inputSpecs = targetModule->inputPorts();
    if (inputSpecs.isEmpty()) {
        const PluginInfo targetInfo = PluginManager::instance().pluginInfo(targetModule->moduleId());
        inputSpecs = targetInfo.inputPorts;
    }

    QList<PortSpec> dataInputs;
    for (const PortSpec& inSpec : inputSpecs) {
        if (!inSpec.control) {
            dataInputs.append(inSpec);
        }
    }
    if (dataInputs.isEmpty()) {
        m_inspectorPanel->setInputPortBindings({});
        return;
    }

    const QList<ModuleInstance> allModules = project->modules();
    const QList<ModuleConnection> allConnections = project->connections();
    QHash<QString, QString> displayNames;
    for (const ModuleInstance& inst : allModules) {
        const QString name =
            inst.name.trimmed().isEmpty() ? toolDisplayName(inst.moduleId, inst.name) : inst.name.trimmed();
        displayNames.insert(inst.id, name);
    }

    auto normalizePort = [](const QString& port) { return port.isEmpty() ? QStringLiteral("image") : port; };

    QList<ModuleInspectorPanel::InputPortBindingInfo> bindings;
    bindings.reserve(dataInputs.size());
    for (const PortSpec& inSpec : dataInputs) {
        ModuleInspectorPanel::InputPortBindingInfo binding;
        binding.portId = inSpec.id;
        binding.portLabel = inSpec.displayName.isEmpty() ? inSpec.id : inSpec.displayName;
        binding.multiple = inSpec.multiple;

        for (const ModuleConnection& conn : allConnections) {
            if (conn.edgeType == QLatin1String("control") || conn.toModuleId != instanceId) {
                continue;
            }
            if (normalizePort(conn.toPort) != normalizePort(inSpec.id)) {
                continue;
            }
            const QString fromPort = normalizePort(conn.fromPort);
            if (binding.currentFromModuleId.isEmpty()) {
                binding.currentFromModuleId = conn.fromModuleId;
                binding.currentFromPortId = fromPort;
            }
            const QString srcName = displayNames.value(conn.fromModuleId, conn.fromModuleId);
            binding.currentSummary.append(QStringLiteral("%1.%2").arg(srcName, fromPort));
        }

        for (const ModuleInstance& cand : allModules) {
            if (cand.id == instanceId) {
                continue;
            }
            if (FlowCanvas::dataEdgeWouldCreateCycle(allConnections, cand.id, instanceId)) {
                continue;
            }
            QList<PortSpec> candOutputs;
            if (IModule* liveCand = m_flowModules.value(cand.id, nullptr)) {
                candOutputs = liveCand->outputPorts();
            }
            if (candOutputs.isEmpty()) {
                candOutputs = PluginManager::instance().pluginInfo(cand.moduleId).outputPorts;
            }
            if (candOutputs.isEmpty()) {
                PortSpec fallbackOut;
                fallbackOut.id = QStringLiteral("image");
                fallbackOut.displayName = tr("输出");
                fallbackOut.type = DataType::Image2D;
                candOutputs.append(fallbackOut);
            }

            QList<PortSpec> compatibleOutputs;
            for (const PortSpec& outSpec : candOutputs) {
                if (!outSpec.control && FlowCanvas::portsCompatible(outSpec, inSpec)) {
                    compatibleOutputs.append(outSpec);
                }
            }
            if (compatibleOutputs.isEmpty()) {
                continue;
            }
            const QString modTitle = displayNames.value(cand.id, cand.id);
            for (const PortSpec& outSpec : compatibleOutputs) {
                ModuleInspectorPanel::InputSourceOption opt;
                opt.fromModuleId = cand.id;
                opt.fromPortId = outSpec.id;
                if (outSpec.id == QLatin1String("regions") && outSpec.multiple) {
                    opt.label = tr("%1 → 全部区域 (自动批处理)").arg(modTitle);
                } else if (outSpec.id.startsWith(QLatin1String("region:"))) {
                    const QString regionName = outSpec.displayName.isEmpty() ? outSpec.id : outSpec.displayName;
                    opt.label = tr("%1 → %2").arg(modTitle, regionName);
                } else if (compatibleOutputs.size() == 1 && outSpec.id == QLatin1String("image")) {
                    opt.label = modTitle;
                } else {
                    const QString outTitle = outSpec.displayName.isEmpty() ? outSpec.id : outSpec.displayName;
                    opt.label = tr("%1 → %2").arg(modTitle, outTitle);
                }
                binding.options.append(std::move(opt));
            }
        }

        if (!binding.options.isEmpty() || !binding.currentFromModuleId.isEmpty()) {
            bindings.append(std::move(binding));
        }
    }

    m_inspectorPanel->setInputPortBindings(bindings);
}

void MainWindow::onInspectorInputSourceChanged(const QString& instanceId, const QString& toPortId,
                                               const QString& fromModuleId, const QString& fromPortId) {
    if (rejectBusyFlowEdit(tr("设置模块输入来源"))) {
        refreshInspectorInputSources(instanceId);
        return;
    }
    Project* project = ProjectManager::instance().currentProject();
    if (!project || !project->findModule(instanceId)) {
        return;
    }

    const auto normalizePort = [](const QString& port) { return port.isEmpty() ? QStringLiteral("image") : port; };
    const QString targetPort = normalizePort(toPortId);
    const QString sourcePort = normalizePort(fromPortId);
    const QList<ModuleConnection> allConnections = project->connections();

    if (fromModuleId.isEmpty()) {
        for (const ModuleConnection& c : allConnections) {
            if (c.edgeType != QLatin1String("control") && c.toModuleId == instanceId &&
                normalizePort(c.toPort) == targetPort) {
                project->removeConnectionWithPorts(c.fromModuleId, c.fromPort, c.toModuleId, c.toPort);
            }
        }
        refreshInspectorInputSources(instanceId);
        return;
    }

    if (!project->findModule(fromModuleId)) {
        refreshInspectorInputSources(instanceId);
        return;
    }
    if (FlowCanvas::dataEdgeWouldCreateCycle(allConnections, fromModuleId, instanceId)) {
        statusBar()->showMessage(tr("该数据来源会形成循环依赖，已取消切换"), 5000);
        refreshInspectorInputSources(instanceId);
        return;
    }

    QList<ModuleConnection> existing;
    bool alreadyExact = false;
    for (const ModuleConnection& c : allConnections) {
        if (c.edgeType != QLatin1String("control") && c.toModuleId == instanceId &&
            normalizePort(c.toPort) == targetPort) {
            existing.append(c);
            if (c.fromModuleId == fromModuleId && normalizePort(c.fromPort) == sourcePort) {
                alreadyExact = true;
            }
        }
    }
    if (alreadyExact && existing.size() == 1) {
        return;
    }

    for (const ModuleConnection& c : existing) {
        project->removeConnectionWithPorts(c.fromModuleId, c.fromPort, c.toModuleId, c.toPort);
    }

    ModuleConnection nextConn;
    nextConn.fromModuleId = fromModuleId;
    nextConn.fromPort = sourcePort;
    nextConn.toModuleId = instanceId;
    nextConn.toPort = targetPort;
    nextConn.edgeType = QStringLiteral("data");
    project->addConnection(nextConn);
    refreshInspectorInputSources(instanceId);
}

} // namespace DeepLux
