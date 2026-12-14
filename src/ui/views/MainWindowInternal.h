#pragma once

#include "../widgets/ModuleInspectorPanel.h"
#include "core/common/UserManager.h"
#include "core/interface/IModule.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSet>
#include <QStandardPaths>
#include <QUndoCommand>
#include <functional>

namespace DeepLux {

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

namespace MainWindowDetail {

inline bool guiUserHasPermission(const QString& permission) {
    const UserManager& users = UserManager::instance();
    return users.isLoggedIn() && users.currentUser().type != UserType::Guest && users.hasPermission(permission);
}

inline void showGuiPermissionDenied(QWidget* parent, const QString& action) {
    QMessageBox::warning(parent, QObject::tr("权限不足"),
                         QObject::tr("您没有权限执行此操作：%1。", "Permission denied: %1").arg(action));
}

// 阶段1 §3（计划 §6.3）：GUI 侧未保存三态询问——保存后继续/放弃后继续/取消。
// 无未保存修改时返回值无关紧要（共享判定必然放行）；实际保护判定由
// ProjectManager::resolveUnsavedForSwitch 执行（GUI/CLI/Agent 同一逻辑源）。
inline ProjectManager::UnsavedPolicy askUnsavedPolicy(QWidget* parent, const QString& title) {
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
inline bool prepareUnsavedSwitch(QWidget* parent, const QString& title, ProjectManager::UnsavedPolicy* policyOut) {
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

} // namespace MainWindowDetail

} // namespace DeepLux
