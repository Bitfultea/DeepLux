#include "AgentActor.h"
#include "AgentController.h"
#include "AgentRunWaiter.h"
#include "AgentToolImage.h"
#include "AnnotationSessionExport.h"
#include "AnnotationSessionTransform.h"
#include "SamPredictor.h"
#include "ToolSchema.h"
#include "base/ModuleBase.h"
#include "common/Logger.h"
#include "common/UserManager.h"
#include "communication/CommunicationManager.h"
#include "device/CameraManager.h"
#include "device/CameraParameterWrite.h"
#include "display/DisplayData.h"
#include "engine/FlowExecutionService.h"
#include "engine/FlowGraphAnalyzer.h"
#include "engine/RunEngine.h"
#include "interface/ICamera.h"
#include "io/LabelMeImporter.h"
#include "io/PlyLoader.h"
#include "io/TiffLoader.h"
#include "manager/GlobalVarManager.h"
#include "manager/PluginManager.h"
#include "manager/ProjectManager.h"
#include "model/Annotation.h"
#include "model/AnnotationMaskOps.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaType>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QThread>
#include <QUndoCommand>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#elif defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#endif

#include "AgentActorInternal.h"

namespace DeepLux {

using namespace AgentActorDetail;

// B3 / P0-2：Agent 结构编辑直接调用 Project::addModule/addConnection 等细粒度 API，
// 这些 API 不会发出带来源的 structureChanged。用 RAII 作用域在命令应用结束时
// 补发一次 structureChanged(Agent)，供 GUI 侧撤销命令做跨栈失效判定。
// 作用域只发信号、零状态修改，不改变 Agent 命令既有的撤销语义。
class StructureEditScope {
public:
    explicit StructureEditScope(StructureEditOrigin origin) : m_origin(origin) {}
    ~StructureEditScope() {
        if (Project* project = ProjectManager::instance().currentProject()) {
            project->notifyStructureChange(m_origin);
        }
    }
    Q_DISABLE_COPY(StructureEditScope)

private:
    StructureEditOrigin m_origin;
};

// --- Undo Commands ---

class AgentAddModuleCmd : public QUndoCommand {
public:
    AgentAddModuleCmd(const QString& moduleId, const QString& instanceId, const QString& displayName,
                      QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_moduleId(moduleId), m_instanceId(instanceId), m_displayName(displayName) {}

    void undo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (proj)
            proj->removeModule(m_instanceId, Project::ModuleOrderChangeSource::Agent);
    }
    void redo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (!proj)
            return;
        ModuleInstance inst;
        inst.id = m_instanceId;
        inst.moduleId = m_moduleId;
        inst.name = m_displayName;
        proj->addModule(inst, -1, Project::ModuleOrderChangeSource::Agent);
    }

    QString instanceId() const {
        return m_instanceId;
    }

private:
    QString m_moduleId;
    QString m_instanceId;
    QString m_displayName;
};

class AgentRemoveModuleCmd : public QUndoCommand {
public:
    AgentRemoveModuleCmd(const QString& instanceId, QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_instanceId(instanceId) {
        Project* proj = ProjectManager::instance().currentProject();
        if (proj) {
            const std::optional<ModuleInstance> inst = proj->moduleById(instanceId);
            if (inst)
                m_backup = *inst;
            const QList<ModuleInstance> modules = proj->modules();
            for (int i = 0; i < modules.size(); ++i) {
                if (modules[i].id == instanceId) {
                    m_index = i;
                    break;
                }
            }
            // 阶7 Agent 评审修复（P1-3）：Project::removeModule 不级联删连接，
            // 由命令备份关联连接并在 redo/undo 两侧维护连接一致性
            const QList<ModuleConnection> connections = proj->connections();
            for (int i = 0; i < connections.size(); ++i) {
                const ModuleConnection& c = connections[i];
                if (c.fromModuleId == instanceId || c.toModuleId == instanceId)
                    m_connBackup.append(qMakePair(i, c));
            }
        }
    }
    void undo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (proj && !m_backup.id.isEmpty()) {
            proj->addModule(m_backup, m_index, Project::ModuleOrderChangeSource::Agent);
            for (const auto& entry : m_connBackup)
                proj->addConnection(entry.second, entry.first);
        }
    }
    void redo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (!proj)
            return;
        for (const auto& entry : m_connBackup) {
            const ModuleConnection& c = entry.second;
            proj->removeConnectionWithPorts(c.fromModuleId, c.fromPort, c.toModuleId, c.toPort);
        }
        proj->removeModule(m_instanceId, Project::ModuleOrderChangeSource::Agent);
    }

private:
    QString m_instanceId;
    ModuleInstance m_backup;
    int m_index = -1;
    QList<QPair<int, ModuleConnection>> m_connBackup;
};

class AgentMoveModuleCmd : public QUndoCommand {
public:
    AgentMoveModuleCmd(Project* project, const QString& instanceId, int oldIndex, int newIndex,
                       const QStringList& oldOrder, std::function<void()> expired)
        : m_project(project), m_instanceId(instanceId), m_oldIndex(oldIndex), m_newIndex(newIndex),
          m_expectedOrder(oldOrder), m_externalGeneration(project ? project->moduleOrderExternalGeneration() : 0),
          m_expired(std::move(expired)) {}

    void undo() override {
        apply(m_oldIndex);
    }
    void redo() override {
        apply(m_newIndex);
    }

private:
    static QStringList orderOf(const Project* project) {
        QStringList order;
        if (project) {
            const QList<ModuleInstance> modules = project->modules();
            order.reserve(modules.size());
            for (const ModuleInstance& module : modules)
                order.append(module.id);
        }
        return order;
    }

    void apply(int index) {
        if (m_invalid) {
            if (m_expired)
                m_expired();
            return;
        }
        Project* project = ProjectManager::instance().currentProject();
        if (!m_project || project != m_project || project->moduleOrderExternalGeneration() != m_externalGeneration ||
            orderOf(project) != m_expectedOrder || !project->moduleById(m_instanceId) ||
            !project->moveModule(m_instanceId, index, Project::ModuleOrderChangeSource::Agent)) {
            m_invalid = true;
            if (m_expired)
                m_expired();
            return;
        }
        m_expectedOrder = orderOf(project);
    }

    QPointer<Project> m_project;
    QString m_instanceId;
    int m_oldIndex;
    int m_newIndex;
    QStringList m_expectedOrder;
    quint64 m_externalGeneration = 0;
    std::function<void()> m_expired;
    bool m_invalid = false;
};

class AgentSetModulePositionCmd : public QUndoCommand {
public:
    AgentSetModulePositionCmd(Project* project, const QString& instanceId, int oldX, int oldY, int newX, int newY,
                              quint64 expectedAgentGeneration, std::function<void(bool)> expired)
        : m_project(project), m_instanceId(instanceId), m_expectedX(oldX), m_expectedY(oldY), m_oldX(oldX),
          m_oldY(oldY), m_newX(newX), m_newY(newY), m_expectedAgentGeneration(expectedAgentGeneration),
          m_expired(std::move(expired)) {
        setText(QStringLiteral("Set module position %1").arg(instanceId));
    }

    void undo() override {
        apply(m_oldX, m_oldY, false);
    }

    void redo() override {
        apply(m_newX, m_newY, true);
    }

private:
    void expire(bool redo) {
        if (m_invalid)
            return;
        m_invalid = true;
        if (m_expired)
            m_expired(redo);
    }

    void apply(int x, int y, bool redo) {
        if (m_invalid) {
            if (m_expired)
                m_expired(redo);
            return;
        }
        Project* project = m_project.data();
        if (!project || ProjectManager::instance().currentProject() != project) {
            expire(redo);
            return;
        }
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        const Project::PositionGenerations generations = project->positionGenerations(m_instanceId);
        if (!current || current->posX != m_expectedX || current->posY != m_expectedY ||
            generations.agent != m_expectedAgentGeneration) {
            expire(redo);
            return;
        }
        if (current->posX == x && current->posY == y)
            return;
        ModuleInstance updated = *current;
        updated.posX = x;
        updated.posY = y;
        project->updateModule(m_instanceId, updated, Project::PositionChangeSource::Agent);
        m_expectedX = updated.posX;
        m_expectedY = updated.posY;
    }

private:
    QPointer<Project> m_project;
    QString m_instanceId;
    int m_expectedX;
    int m_expectedY;
    int m_oldX = 0;
    int m_oldY = 0;
    int m_newX;
    int m_newY;
    quint64 m_expectedAgentGeneration = 0;
    std::function<void(bool)> m_expired;
    bool m_invalid = false;
};

class AgentRenameModuleCmd : public QUndoCommand {
public:
    AgentRenameModuleCmd(const QString& instanceId, const QString& oldName, const QString& newName)
        : m_instanceId(instanceId), m_oldName(oldName), m_newName(newName) {}

    void undo() override {
        apply(m_oldName);
    }
    void redo() override {
        apply(m_newName);
    }

private:
    void apply(const QString& name) {
        Project* project = ProjectManager::instance().currentProject();
        if (!project)
            return;
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        if (!current)
            return;
        ModuleInstance updated = *current;
        updated.name = name;
        project->updateModule(m_instanceId, updated);
    }

    QString m_instanceId;
    QString m_oldName;
    QString m_newName;
};

class AgentRuntimeFieldCmd : public QUndoCommand {
public:
    AgentRuntimeFieldCmd(Project* project, const QString& instanceId, Project::RuntimeField field,
                         const QVariant& before, const QVariant& after, quint64 externalGeneration,
                         quint64 instanceGeneration, std::function<void()> expired)
        : m_project(project), m_instanceId(instanceId), m_field(field), m_expectedValue(before), m_before(before),
          m_after(after), m_externalGeneration(externalGeneration), m_instanceGeneration(instanceGeneration),
          m_expired(std::move(expired)) {
        setText(QStringLiteral("Set module runtime field %1").arg(instanceId));
    }

    void undo() override {
        apply(m_before);
    }

    void redo() override {
        apply(m_after);
    }

private:
    QVariant currentValue(const ModuleInstance& instance) const {
        switch (m_field) {
        case Project::RuntimeField::Note:
            return instance.note;
        case Project::RuntimeField::Enabled:
            return instance.enabled;
        case Project::RuntimeField::Breakpoint:
            return instance.breakpoint;
        }
        return {};
    }

    void writeValue(ModuleInstance& instance, const QVariant& value) const {
        switch (m_field) {
        case Project::RuntimeField::Note:
            instance.note = value.toString();
            break;
        case Project::RuntimeField::Enabled:
            instance.enabled = value.toBool();
            break;
        case Project::RuntimeField::Breakpoint:
            instance.breakpoint = value.toBool();
            break;
        }
    }

    void notifyExpired() const {
        if (m_expired)
            m_expired();
    }

    void apply(const QVariant& value) {
        if (m_invalid) {
            notifyExpired();
            return;
        }
        Project* project = m_project.data();
        if (!project || ProjectManager::instance().currentProject() != project ||
            project->parameterInstanceGeneration(m_instanceId) != m_instanceGeneration ||
            project->runtimeFieldExternalGeneration(m_instanceId, m_field) != m_externalGeneration) {
            m_invalid = true;
            notifyExpired();
            return;
        }
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        if (!current || currentValue(*current) != m_expectedValue) {
            m_invalid = true;
            notifyExpired();
            return;
        }
        if (m_expectedValue == value)
            return;

        ModuleInstance updated = *current;
        writeValue(updated, value);
        project->updateModule(m_instanceId, updated, Project::PositionChangeSource::Unspecified,
                              Project::ParameterChangeSource::Unknown, Project::RuntimeFieldChangeSource::Agent);
        if (m_field == Project::RuntimeField::Enabled)
            RunEngine::instance().setModuleDisabled(m_instanceId, !value.toBool());
        else if (m_field == Project::RuntimeField::Breakpoint)
            RunEngine::instance().setBreakpoint(m_instanceId, value.toBool());
        m_expectedValue = value;
    }

    QPointer<Project> m_project;
    QString m_instanceId;
    Project::RuntimeField m_field;
    QVariant m_expectedValue;
    QVariant m_before;
    QVariant m_after;
    quint64 m_externalGeneration = 0;
    quint64 m_instanceGeneration = 0;
    std::function<void()> m_expired;
    bool m_invalid = false;
};

class AgentSetModuleParamsCmd : public QUndoCommand {
public:
    AgentSetModuleParamsCmd(Project* project, const QString& instanceId, const QJsonObject& before,
                            const QJsonObject& after, std::function<void()> expired, QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_project(project), m_instanceId(instanceId), m_before(before), m_after(after),
          m_expectedInstanceGeneration(project->parameterInstanceGeneration(instanceId)),
          m_expired(std::move(expired)) {
        const QSet<QString> keys = changedKeys(before, after);
        for (const QString& key : keys)
            m_expectedGuiGenerations.insert(key, project->parameterGenerations(instanceId, key).gui);
        setText(QStringLiteral("Set module parameters %1").arg(instanceId));
    }

    void undo() override {
        apply(false);
    }
    void redo() override {
        apply(true);
    }

private:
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

    void expire() {
        if (m_invalid)
            return;
        m_invalid = true;
        if (m_expired)
            m_expired();
    }

    void apply(bool redo) {
        if (m_invalid) {
            if (m_expired)
                m_expired();
            return;
        }
        Project* project = m_project.data();
        if (!project || ProjectManager::instance().currentProject() != project ||
            project->parameterInstanceGeneration(m_instanceId) != m_expectedInstanceGeneration) {
            expire();
            return;
        }
        const std::optional<ModuleInstance> current = project->moduleById(m_instanceId);
        if (!current) {
            expire();
            return;
        }

        const QJsonObject& expected = redo ? m_before : m_after;
        const QJsonObject& target = redo ? m_after : m_before;
        QJsonObject candidate = current->params;
        for (const QString& key : m_expectedGuiGenerations.keys()) {
            const Project::ParameterGenerations generations = project->parameterGenerations(m_instanceId, key);
            const QJsonObject& expectedState = m_expectedParams.isEmpty() ? expected : m_expectedParams;
            const bool expectedPresent = expectedState.contains(key);
            if (generations.gui != m_expectedGuiGenerations.value(key) ||
                current->params.contains(key) != expectedPresent ||
                (expectedPresent && current->params.value(key) != expectedState.value(key))) {
                expire();
                return;
            }
            if (target.contains(key))
                candidate.insert(key, target.value(key));
            else
                candidate.remove(key);
        }

        PluginManager::ModulePtr module = PluginManager::instance().createManagedModule(current->moduleId);
        if (!module) {
            expire();
            return;
        }
        QJsonObject effective = module->defaultParams();
        for (auto it = candidate.constBegin(); it != candidate.constEnd(); ++it)
            effective.insert(it.key(), it.value());
        QString validationError;
        if (!module->validateParams(effective, validationError)) {
            expire();
            return;
        }

        ModuleInstance updated = *current;
        updated.params = candidate;
        project->updateModule(m_instanceId, updated, Project::PositionChangeSource::Unspecified,
                              Project::ParameterChangeSource::Agent);
        m_expectedParams = candidate;
    }

    QPointer<Project> m_project;
    QString m_instanceId;
    QJsonObject m_before;
    QJsonObject m_after;
    QJsonObject m_expectedParams;
    QHash<QString, quint64> m_expectedGuiGenerations;
    quint64 m_expectedInstanceGeneration = 0;
    std::function<void()> m_expired;
    bool m_invalid = false;
};

class AgentConnectCmd : public QUndoCommand {
public:
    AgentConnectCmd(const QString& fromId, const QString& fromPort, const QString& toId, const QString& toPort,
                    const QString& edgeType, QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_fromId(fromId), m_toId(toId), m_fromPort(fromPort), m_toPort(toPort),
          m_edgeType(edgeType) {
        setText(QString("Connect %1 → %2").arg(fromId, toId));
    }

    void undo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (!proj)
            return;
        proj->removeConnectionWithPorts(m_fromId, m_fromPort, m_toId, m_toPort);
    }
    void redo() override {
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (!proj)
            return;
        ModuleConnection conn;
        conn.fromModuleId = m_fromId;
        conn.toModuleId = m_toId;
        conn.fromPort = m_fromPort;
        conn.toPort = m_toPort;
        conn.edgeType = m_edgeType;
        proj->addConnection(conn);
    }

private:
    QString m_fromId, m_toId, m_fromPort, m_toPort, m_edgeType;
};

class AgentDisconnectCmd : public QUndoCommand {
public:
    AgentDisconnectCmd(const ModuleConnection& connection, int originalIndex, QUndoCommand* parent = nullptr)
        : QUndoCommand(parent), m_connection(connection), m_originalIndex(originalIndex) {
        setText(QString("Disconnect %1 → %2").arg(connection.fromModuleId, connection.toModuleId));
    }

    void undo() override {
        // undo of disconnect = reconnect
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (!proj)
            return;
        proj->addConnection(m_connection, m_originalIndex);
    }
    void redo() override {
        // redo of disconnect = disconnect again
        StructureEditScope scope(StructureEditOrigin::Agent);
        Project* proj = ProjectManager::instance().currentProject();
        if (proj)
            proj->removeConnectionWithPorts(m_connection.fromModuleId, m_connection.fromPort, m_connection.toModuleId,
                                            m_connection.toPort);
    }

private:
    ModuleConnection m_connection;
    int m_originalIndex;
};

// --- AgentActor ---

// --- Tool Handlers ---

// 阶段1 §3：切换前未保存检查（create/open 共用）——委托 ProjectManager::resolveUnsavedForSwitch
// 共享实现（GUI/CLI/Agent 同一逻辑源）。返回空对象=可继续；否则为已构造的失败响应
QJsonObject guardUnsavedProject(const QJsonObject& params) {
    const QString onUnsaved = params.value(QStringLiteral("onUnsaved")).toString(QStringLiteral("cancel"));
    const auto policy = onUnsaved == QLatin1String("save")      ? ProjectManager::UnsavedPolicy::Save
                        : onUnsaved == QLatin1String("discard") ? ProjectManager::UnsavedPolicy::Discard
                                                                : ProjectManager::UnsavedPolicy::Cancel;
    QString code, message;
    if (ProjectManager::instance().resolveUnsavedForSwitch(policy, &code, &message))
        return {};
    QJsonObject details;
    if (code == QLatin1String("PROJECT_UNSAVED"))
        details.insert(
            QStringLiteral("options"),
            QJsonArray::fromStringList({QStringLiteral("save"), QStringLiteral("discard"), QStringLiteral("cancel")}));
    return makeToolError(message, code, false, details);
}

QJsonObject AgentActor::createProject(const QJsonObject& params) {
    QString name = params.value("name").toString("unnamed");
    const QJsonObject guard = guardUnsavedProject(params);
    if (!guard.isEmpty())
        return guard;
    Project* project = ProjectManager::instance().newProject();
    if (!project)
        return makeToolError("Failed to create project", QStringLiteral("INVALID_STATE"));
    project->setName(name);
    return QJsonObject{{"status", "created"}, {"name", name}};
}

QJsonObject AgentActor::addModule(const QJsonObject& params) {
    QString plugin = params.value("plugin").toString();
    QString instanceName = params.value("instanceName").toString().trimmed();
    if (plugin.isEmpty())
        return makeToolError("Missing 'plugin' parameter", QStringLiteral("MISSING_PARAM"));
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    PluginManager& manager = PluginManager::instance();
    const PluginInfo info = manager.pluginInfo(plugin);
    if (info.name.isEmpty())
        return makeToolError(QString("Plugin not found: %1").arg(plugin), QStringLiteral("PLUGIN_NOT_FOUND"));
    PluginManager::ModulePtr module = manager.createManagedModule(info.name);
    if (!module)
        return makeToolError(QString("Plugin is not loaded: %1").arg(plugin), QStringLiteral("PLUGIN_NOT_LOADED"));

    const QString instanceId = instanceName.isEmpty()
                                   ? QString("%1_%2").arg(info.name, QUuid::createUuid().toString(QUuid::WithoutBraces))
                                   : instanceName;
    if (project->moduleById(instanceId))
        return makeToolError(QString("Module instance already exists: %1").arg(instanceId),
                             QStringLiteral("INVALID_PARAM"));

    const QString displayName = instanceName.isEmpty() ? module->name() : instanceName;
    pushUndoCommand(new AgentAddModuleCmd(info.name, instanceId, displayName));
    return QJsonObject{{"status", "added"}, {"plugin", info.name}, {"instanceId", instanceId}};
}

QJsonObject AgentActor::removeModule(const QJsonObject& params) {
    QString instanceId = params.value("instanceId").toString();
    if (instanceId.isEmpty())
        return makeToolError("Missing 'instanceId' parameter", QStringLiteral("MISSING_PARAM"));
    // 阶段1 §1（F10）：未知实例必须失败，不得以空撤销命令谎称完成删除
    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    if (!proj->moduleById(instanceId))
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    pushUndoCommand(new AgentRemoveModuleCmd(instanceId));
    return QJsonObject{{"status", "removed"}, {"instanceId", instanceId}};
}

QJsonObject AgentActor::moveModule(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const QList<ModuleInstance> modules = project->modules();
    int oldIndex = -1;
    int matchingIds = 0;
    for (int i = 0; i < modules.size(); ++i) {
        if (modules[i].id == instanceId) {
            ++matchingIds;
            oldIndex = i;
        }
    }
    if (oldIndex < 0)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    if (matchingIds > 1)
        return makeToolError(QString("Module instance ID is ambiguous: %1").arg(instanceId),
                             QStringLiteral("INVALID_STATE"));
    const QJsonValue indexValue = params.value(QStringLiteral("index"));
    const double index = indexValue.toDouble(-1);
    if (!indexValue.isDouble() || !std::isfinite(index) || std::floor(index) != index || index < 0 ||
        index >= modules.size())
        return makeToolError("index must be an integer within the current module list",
                             QStringLiteral("INVALID_PARAM"));
    const int newIndex = static_cast<int>(index);
    if (oldIndex == newIndex)
        return toolNoOp(QStringLiteral("module already at requested index"));
    QStringList oldOrder;
    oldOrder.reserve(modules.size());
    for (const ModuleInstance& module : modules)
        oldOrder.append(module.id);
    pushUndoCommand(new AgentMoveModuleCmd(project, instanceId, oldIndex, newIndex, oldOrder,
                                           [this]() { m_moduleOrderUndoExpired = true; }));
    return QJsonObject{{"status", "moved"}, {"instanceId", instanceId}, {"oldIndex", oldIndex}, {"index", newIndex}};
}

QJsonObject AgentActor::setModulePosition(const QJsonObject& params) {
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const QJsonValue xValue = params.value(QStringLiteral("x"));
    const QJsonValue yValue = params.value(QStringLiteral("y"));
    auto parseCoordinate = [](const QJsonValue& value, int* coordinate) {
        if (!value.isDouble())
            return false;
        const double number = value.toDouble();
        if (!std::isfinite(number) || std::floor(number) != number || number < std::numeric_limits<int>::min() ||
            number > std::numeric_limits<int>::max())
            return false;
        *coordinate = static_cast<int>(number);
        return true;
    };

    int x = 0;
    int y = 0;
    if (!parseCoordinate(xValue, &x) || !parseCoordinate(yValue, &y))
        return makeToolError(QStringLiteral("x and y must be signed 32-bit integers"), QStringLiteral("INVALID_PARAM"));

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError(QStringLiteral("No project opened"), QStringLiteral("NO_PROJECT"));
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QStringLiteral("Module not found: %1").arg(instanceId),
                             QStringLiteral("INSTANCE_NOT_FOUND"));

    if (instance->posX == x && instance->posY == y) {
        emit modulePositionSyncRequested(instanceId);
        return toolNoOp(QStringLiteral("module already at requested position"));
    }

    m_positionUndoExpired = false;
    const Project::PositionGenerations generations = project->positionGenerations(instanceId);
    pushUndoCommand(new AgentSetModulePositionCmd(project, instanceId, instance->posX, instance->posY, x, y,
                                                  generations.agent, [this, instanceId](bool redo) {
                                                      m_positionUndoExpired = true;
                                                      emit positionUndoExpired(instanceId, redo);
                                                  }));
    return QJsonObject{{"status", QStringLiteral("updated")},
                       {"instanceId", instanceId},
                       {"oldX", instance->posX},
                       {"oldY", instance->posY},
                       {"x", x},
                       {"y", y}};
}

QJsonObject AgentActor::renameModule(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    const QJsonValue value = params.value(QStringLiteral("name"));
    if (!value.isString() || value.toString().trimmed().isEmpty())
        return makeToolError("name must be a non-empty string", QStringLiteral("INVALID_PARAM"));
    const QString name = value.toString().trimmed();
    if (instance->name == name)
        return toolNoOp(QStringLiteral("module already has requested name"));
    pushUndoCommand(new AgentRenameModuleCmd(instanceId, instance->name, name));
    return QJsonObject{{"status", "renamed"}, {"instanceId", instanceId}, {"oldName", instance->name}, {"name", name}};
}

QJsonObject AgentActor::setModuleEnabled(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    const QJsonValue enabledValue = params.value(QStringLiteral("enabled"));
    if (!enabledValue.isBool())
        return makeToolError("enabled must be a boolean", QStringLiteral("INVALID_PARAM"));
    const bool enabled = enabledValue.toBool();
    if (instance->enabled == enabled)
        return toolNoOp(QStringLiteral("module already has requested enabled state"));
    m_runtimeFieldUndoExpired = false;
    pushUndoCommand(new AgentRuntimeFieldCmd(
        project, instanceId, Project::RuntimeField::Enabled, instance->enabled, enabled,
        project->runtimeFieldExternalGeneration(instanceId, Project::RuntimeField::Enabled),
        project->parameterInstanceGeneration(instanceId), [this]() { m_runtimeFieldUndoExpired = true; }));
    return QJsonObject{
        {"status", "updated"}, {"instanceId", instanceId}, {"oldEnabled", instance->enabled}, {"enabled", enabled}};
}

QJsonObject AgentActor::setBreakpoint(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    const QJsonValue enabledValue = params.value(QStringLiteral("enabled"));
    if (!enabledValue.isBool())
        return makeToolError("enabled must be a boolean", QStringLiteral("INVALID_PARAM"));
    const bool enabled = enabledValue.toBool();
    if (instance->breakpoint == enabled)
        return toolNoOp(QStringLiteral("module breakpoint already has requested state"));
    m_runtimeFieldUndoExpired = false;
    pushUndoCommand(new AgentRuntimeFieldCmd(
        project, instanceId, Project::RuntimeField::Breakpoint, instance->breakpoint, enabled,
        project->runtimeFieldExternalGeneration(instanceId, Project::RuntimeField::Breakpoint),
        project->parameterInstanceGeneration(instanceId), [this]() { m_runtimeFieldUndoExpired = true; }));
    return QJsonObject{{"status", "updated"},
                       {"instanceId", instanceId},
                       {"oldBreakpoint", instance->breakpoint},
                       {"breakpoint", enabled}};
}

QJsonObject AgentActor::setModuleNote(const QJsonObject& params) {
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));
    const QJsonValue noteValue = params.value(QStringLiteral("note"));
    if (!noteValue.isString())
        return makeToolError("note must be a string", QStringLiteral("INVALID_PARAM"));
    const QString note = noteValue.toString();
    if (instance->note == note)
        return toolNoOp(QStringLiteral("module note already has requested value"));
    m_runtimeFieldUndoExpired = false;
    pushUndoCommand(new AgentRuntimeFieldCmd(
        project, instanceId, Project::RuntimeField::Note, instance->note, note,
        project->runtimeFieldExternalGeneration(instanceId, Project::RuntimeField::Note),
        project->parameterInstanceGeneration(instanceId), [this]() { m_runtimeFieldUndoExpired = true; }));
    return QJsonObject{{"status", "updated"}, {"instanceId", instanceId}, {"oldNote", instance->note}, {"note", note}};
}

QJsonObject AgentActor::setParam(const QJsonObject& params) {
    QJsonObject request{{"instanceId", params.value(QStringLiteral("instanceId"))},
                        {"values", QJsonObject{{params.value(QStringLiteral("key")).toString(),
                                                params.value(QStringLiteral("value"))}}}};
    return editModuleParams(request, false, true);
}

QJsonObject AgentActor::setModuleParams(const QJsonObject& params) {
    return editModuleParams(params, false, false);
}

QJsonObject AgentActor::resetModuleParams(const QJsonObject& params) {
    return editModuleParams(params, true, false);
}

QJsonObject AgentActor::editModuleParams(const QJsonObject& params, bool reset, bool legacySingle) {
    const QString instanceId = params.value(QStringLiteral("instanceId")).toString();
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const std::optional<ModuleInstance> instance = project->moduleById(instanceId);
    if (!instance)
        return makeToolError(QString("Module not found: %1").arg(instanceId), QStringLiteral("INSTANCE_NOT_FOUND"));

    const QJsonValue input = params.value(reset ? QStringLiteral("keys") : QStringLiteral("values"));
    if ((reset && !input.isArray()) || (!reset && !input.isObject()))
        return makeToolError(reset ? "'keys' must be an array" : "'values' must be an object",
                             QStringLiteral("INVALID_PARAM"));
    if (reset && input.toArray().isEmpty())
        return makeToolError("'keys' must not be empty", QStringLiteral("INVALID_PARAM"));
    if (!reset && QJsonDocument(input.toObject()).toJson(QJsonDocument::Compact).size() > 65536)
        return makeToolError("Parameter update exceeds 64 KiB", QStringLiteral("INVALID_PARAM"));

    PluginManager& manager = PluginManager::instance();
    PluginManager::ModulePtr module = manager.createManagedModule(instance->moduleId);
    if (!module)
        return makeToolError(QString("Cannot create module for validation: %1").arg(instance->moduleId),
                             QStringLiteral("PLUGIN_NOT_LOADED"));
    const QJsonObject defaults = module->defaultParams();
    const QJsonObject uiParams =
        manager.pluginInfo(instance->moduleId).ui.value(QStringLiteral("parameters")).toObject();
    QJsonObject next = instance->params;
    QStringList changedKeys;
    if (reset) {
        for (const QJsonValue& item : input.toArray()) {
            if (!item.isString() || item.toString().isEmpty() || changedKeys.contains(item.toString()))
                return makeToolError("'keys' must contain unique nonempty strings", QStringLiteral("INVALID_PARAM"));
            const QString key = item.toString();
            if (!defaults.contains(key) && !uiParams.contains(key))
                return makeToolError(QString("Unknown parameter '%1'").arg(key), QStringLiteral("INVALID_PARAM"));
            if (uiParams.value(key).toObject().value(QStringLiteral("readOnly")).toBool())
                return makeToolError(QString("Parameter '%1' is read-only").arg(key), QStringLiteral("INVALID_PARAM"));
            next.remove(key);
            changedKeys.append(key);
        }
    } else {
        const QJsonObject values = input.toObject();
        for (auto it = values.begin(); it != values.end(); ++it) {
            const QString key = it.key();
            if (!defaults.contains(key) && !uiParams.contains(key))
                return makeToolError(QString("Unknown parameter '%1'").arg(key), QStringLiteral("INVALID_PARAM"));
            if (uiParams.value(key).toObject().value(QStringLiteral("readOnly")).toBool())
                return makeToolError(QString("Parameter '%1' is read-only").arg(key), QStringLiteral("INVALID_PARAM"));
            const QJsonValue reference = defaults.value(key);
            QJsonValue value = it.value();
            if (legacySingle && value.isString()) {
                const QString text = value.toString().trimmed();
                if (reference.isDouble()) {
                    bool ok = false;
                    const double number = text.toDouble(&ok);
                    if (!ok || !std::isfinite(number))
                        return makeToolError(QString("Value '%1' is not a finite number for key %2").arg(text, key),
                                             QStringLiteral("INVALID_PARAM"));
                    value = number;
                } else if (reference.isBool()) {
                    if (text.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
                        value = true;
                    else if (text.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0)
                        value = false;
                    else
                        return makeToolError(QString("Value '%1' is not a boolean for key %2").arg(text, key),
                                             QStringLiteral("INVALID_PARAM"));
                }
            }
            const bool nullable =
                reference.isNull() || uiParams.value(key).toObject().value(QStringLiteral("nullable")).toBool();
            if (value.isNull() && !nullable)
                return makeToolError(QString("Null is not allowed for '%1'").arg(key), QStringLiteral("INVALID_PARAM"));
            const QJsonArray acceptedTypes = uiParams.value(key).toObject().value("acceptedTypes").toArray();
            const QString valueType = value.isString()   ? QStringLiteral("string")
                                      : value.isArray()  ? QStringLiteral("array")
                                      : value.isObject() ? QStringLiteral("object")
                                      : value.isBool()   ? QStringLiteral("boolean")
                                      : value.isDouble() ? QStringLiteral("number")
                                                         : QStringLiteral("null");
            if (!reference.isUndefined() && !reference.isNull() && value.type() != reference.type() &&
                !acceptedTypes.contains(valueType))
                return makeToolError(QString("Wrong JSON type for '%1'").arg(key), QStringLiteral("INVALID_PARAM"));
            if (value.isDouble() && !std::isfinite(value.toDouble()))
                return makeToolError(QString("Non-finite value for '%1'").arg(key), QStringLiteral("INVALID_PARAM"));
            next.insert(key, value);
            changedKeys.append(key);
        }
    }

    if (instance->moduleId == QLatin1String("MeasurementInput") &&
        next.contains(QStringLiteral("pick_coordinate_frame")) &&
        std::any_of(changedKeys.cbegin(), changedKeys.cend(), [](const QString& key) {
            return key == QLatin1String("mode") || key == QLatin1String("point") || key == QLatin1String("line") ||
                   key == QLatin1String("line1") || key == QLatin1String("line2");
        })) {
        next.insert(QStringLiteral("pick_coordinate_frame"), QStringLiteral("Unspecified"));
        if (!changedKeys.contains(QStringLiteral("pick_coordinate_frame")))
            changedKeys.append(QStringLiteral("pick_coordinate_frame"));
    }

    if (next == instance->params)
        return toolNoOp(QStringLiteral("Module parameters already have the requested values"));
    QJsonObject effective = defaults;
    for (auto it = next.begin(); it != next.end(); ++it)
        effective.insert(it.key(), it.value());
    QString error;
    if (!module->validateParams(effective, error)) {
        emit toolError(reset ? "reset_module_params" : legacySingle ? "set_param" : "set_module_params", error);
        return makeToolError(error, QStringLiteral("VALIDATION_FAILED"));
    }
    m_parameterUndoExpired = false;
    pushUndoCommand(new AgentSetModuleParamsCmd(project, instanceId, instance->params, next,
                                                [this]() { m_parameterUndoExpired = true; }));
    QJsonObject result{{"status", legacySingle ? "param_set"
                                  : reset      ? "params_reset"
                                               : "params_set"},
                       {"instanceId", instanceId},
                       {"keys", QJsonArray::fromStringList(changedKeys)},
                       {"effectiveParams", effective}};
    if (legacySingle)
        result.insert(QStringLiteral("key"), changedKeys.first());
    return result;
}

QJsonObject AgentActor::connectModules(const QJsonObject& params) {
    QString fromId = params.value("fromId").toString();
    QString toId = params.value("toId").toString();

    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));
    const std::optional<ModuleInstance> fromModule = proj->moduleById(fromId);
    const std::optional<ModuleInstance> toModule = proj->moduleById(toId);
    if (!fromModule)
        return makeToolError(QString("Module not found: %1").arg(fromId), QStringLiteral("INSTANCE_NOT_FOUND"));
    if (!toModule)
        return makeToolError(QString("Module not found: %1").arg(toId), QStringLiteral("INSTANCE_NOT_FOUND"));

    PluginManager& manager = PluginManager::instance();
    const PluginInfo fromInfo = manager.pluginInfo(fromModule->moduleId);
    const PluginInfo toInfo = manager.pluginInfo(toModule->moduleId);
    if (fromInfo.name.isEmpty() || toInfo.name.isEmpty())
        return makeToolError("Cannot resolve plugin metadata for connection", QStringLiteral("PLUGIN_NOT_FOUND"));

    QString fromPort = params.value("fromPort").toString().trimmed();
    if (fromPort.isEmpty())
        fromPort = params.value("port").toString().trimmed();
    if (fromPort.isEmpty())
        fromPort = QStringLiteral("image");
    QString toPort = params.value("toPort").toString().trimmed();
    const QList<PortSpec> fromOutputs = resolveModuleOutputPorts(*fromModule, fromInfo);
    const PortSpec* output = findPort(fromOutputs, fromPort);
    const bool fromIsControl = fromPort == QLatin1String("next") || (output && output->control);
    if (toPort.isEmpty()) {
        toPort = fromIsControl ? QStringLiteral("control")
                               : (findPort(toInfo.inputPorts, fromPort) ? fromPort : QStringLiteral("image"));
    }
    const PortSpec* input = findPort(toInfo.inputPorts, toPort);
    const bool toIsControl = toPort == QLatin1String("control") || (input && input->control);
    if (!output && fromPort != QLatin1String("next"))
        return makeToolError(QString("Output port not found: %1.%2").arg(fromId, fromPort),
                             QStringLiteral("INVALID_PARAM"));
    if (!input && toPort != QLatin1String("control"))
        return makeToolError(QString("Input port not found: %1.%2").arg(toId, toPort), QStringLiteral("INVALID_PARAM"));
    if (fromIsControl != toIsControl) {
        return makeToolError(QString("Control connections require a control source and target: %1.%2 -> %3.%4")
                                 .arg(fromId, fromPort, toId, toPort),
                             QStringLiteral("VALIDATION_FAILED"));
    }
    if (!fromIsControl && !portTypesCompatible(*output, *input)) {
        return makeToolError(QString("Incompatible ports: %1.%2 -> %3.%4").arg(fromId, fromPort, toId, toPort),
                             QStringLiteral("VALIDATION_FAILED"));
    }

    for (const ModuleConnection& connection : proj->connections()) {
        if (connection.fromModuleId == fromId && connection.fromPort == fromPort && connection.toModuleId == toId &&
            connection.toPort == toPort) {
            return QJsonObject{{"status", "already_connected"}, {"from", fromId},   {"to", toId},
                               {"fromPort", fromPort},          {"toPort", toPort}, {"edgeType", connection.edgeType}};
        }
        if (!fromIsControl && !input->multiple && connection.toModuleId == toId && connection.toPort == toPort)
            return makeToolError(QString("Input port already connected: %1.%2").arg(toId, toPort),
                                 QStringLiteral("VALIDATION_FAILED"));
    }

    const QString edgeType = fromIsControl ? QStringLiteral("control") : QStringLiteral("data");
    pushUndoCommand(new AgentConnectCmd(fromId, fromPort, toId, toPort, edgeType));

    return QJsonObject{{"status", "connected"}, {"from", fromId},   {"to", toId},
                       {"fromPort", fromPort},  {"toPort", toPort}, {"edgeType", edgeType}};
}

QJsonObject AgentActor::disconnectModules(const QJsonObject& params) {
    QString fromId = params.value("fromId").toString();
    QString toId = params.value("toId").toString();
    const QString fromPort = params.value("fromPort").toString().trimmed();
    const QString toPort = params.value("toPort").toString().trimmed();

    Project* proj = ProjectManager::instance().currentProject();
    if (!proj)
        return makeToolError("No project opened", QStringLiteral("NO_PROJECT"));

    QList<ModuleConnection> matches;
    int matchedIndex = -1;
    const QList<ModuleConnection> connections = proj->connections();
    for (int i = 0; i < connections.size(); ++i) {
        const ModuleConnection& connection = connections.at(i);
        if (connection.fromModuleId == fromId && connection.toModuleId == toId &&
            (fromPort.isEmpty() || connection.fromPort == fromPort) &&
            (toPort.isEmpty() || connection.toPort == toPort)) {
            matches.append(connection);
            matchedIndex = i;
        }
    }
    if (matches.isEmpty())
        return makeToolError("Connection not found", QStringLiteral("INSTANCE_NOT_FOUND"), false,
                             QJsonObject{{"target", QStringLiteral("connection")}});
    if (matches.size() > 1)
        return makeToolError("Multiple connections match; specify fromPort and toPort",
                             QStringLiteral("INVALID_PARAM"));

    const ModuleConnection connection = matches.first();
    pushUndoCommand(new AgentDisconnectCmd(connection, matchedIndex));

    return QJsonObject{{"status", "disconnected"},
                       {"from", fromId},
                       {"to", toId},
                       {"fromPort", connection.fromPort},
                       {"toPort", connection.toPort},
                       {"edgeType", connection.edgeType}};
}

QJsonObject AgentActor::runFlow(const QJsonObject& params, const QJsonObject& folderDeleteTargetAuthorization) {
    const QString mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("once"));
    if (mode != QLatin1String("once") && mode != QLatin1String("cycle"))
        return makeToolError(QStringLiteral("mode must be once or cycle"), QStringLiteral("INVALID_PARAM"));

    Project* project = ProjectManager::instance().currentProject();

    FlowExecutionService& service = FlowExecutionService::instance();
    RunEngine& engine = RunEngine::instance();
    if (service.isActive() || engine.isBusy())
        return makeToolError(QStringLiteral("Flow is already running"), QStringLiteral("ENGINE_BUSY"), true);

    QString loadError;
    if (project && !ensureEngineLoaded(&loadError))
        return makeToolError(loadError, QStringLiteral("ENGINE_LOAD_FAILED"), true);
    if (engine.modules().isEmpty())
        return makeToolError(project ? QStringLiteral("No modules to run") : QStringLiteral("No project opened"),
                             project ? QStringLiteral("INVALID_STATE") : QStringLiteral("NO_PROJECT"));

    FlowExecutionService::JobRequest request;
    request.authorization = folderDeleteTargetAuthorization;
    const bool wait = params.value(QStringLiteral("wait")).toBool(true);
    bool started = false;
    if (mode == QLatin1String("cycle")) {
        const QJsonValue cyclesValue = params.value(QStringLiteral("maxCycles"));
        const double cyclesNumber = cyclesValue.toDouble(-1.0);
        if (!cyclesValue.isDouble() || std::floor(cyclesNumber) != cyclesNumber || cyclesNumber < 1 ||
            cyclesNumber > kMaxAgentCycleIterations)
            return makeToolError(QStringLiteral("cycle mode requires integer maxCycles in the range 1..10"),
                                 cyclesValue.isUndefined() ? QStringLiteral("MISSING_PARAM")
                                                           : QStringLiteral("INVALID_PARAM"));
        request.maxCycles = static_cast<int>(cyclesNumber);
        started = service.startCycle(&request);
    } else {
        if (params.contains(QStringLiteral("maxCycles")))
            return makeToolError(QStringLiteral("maxCycles is only valid for cycle mode"),
                                 QStringLiteral("INVALID_PARAM"));
        started = wait || service.startSingle(&request);
    }
    if (!started)
        return makeToolError(QStringLiteral("Flow is already running"), QStringLiteral("ENGINE_BUSY"), true);

    if (mode == QLatin1String("once") && wait) {
        const int timeoutMs = params.value(QStringLiteral("timeoutMs")).toInt(60000);
        const RunWaitResult run = runAndWait(mode, timeoutMs, false, folderDeleteTargetAuthorization);
        if (!run.started || run.startFailed) {
            const QString error = run.startError.isEmpty() ? run.error : run.startError;
            return makeToolError(error.isEmpty() ? QStringLiteral("Flow did not start") : error,
                                 QStringLiteral("RUN_START_FAILED"), true);
        }
        establishUndoBarrier();
        if (run.timedOut)
            return QJsonObject{{QStringLiteral("status"), QStringLiteral("timeout")},
                               {QStringLiteral("runId"), run.runId},
                               {QStringLiteral("elapsedMs"), run.elapsedMs},
                               {QStringLiteral("error"), QStringLiteral("Flow exceeded the requested wait timeout")},
                               {QStringLiteral("errorCode"), QStringLiteral("RUN_TIMEOUT")},
                               {QStringLiteral("retryable"), false}};
        if (run.aborted)
            return QJsonObject{{QStringLiteral("status"), QStringLiteral("cancelled")},
                               {QStringLiteral("runId"), run.runId},
                               {QStringLiteral("error"), QStringLiteral("Flow was cancelled")},
                               {QStringLiteral("errorCode"), QStringLiteral("USER_CANCELLED")},
                               {QStringLiteral("retryable"), false}};
        if (run.pausedAtBreakpoint || run.pausedByUser)
            return QJsonObject{{QStringLiteral("status"), QStringLiteral("paused")},
                               {QStringLiteral("runId"), run.runId},
                               {QStringLiteral("pauseReason"),
                                run.pausedAtBreakpoint ? QStringLiteral("breakpoint") : QStringLiteral("user")},
                               {QStringLiteral("elapsedMs"), run.elapsedMs}};

        QJsonObject result{{QStringLiteral("status"), run.ok ? QStringLiteral("completed") : QStringLiteral("failed")},
                           {QStringLiteral("mode"), mode},
                           {QStringLiteral("async"), false},
                           {QStringLiteral("runId"), run.runId},
                           {QStringLiteral("success"), run.ok},
                           {QStringLiteral("elapsedMs"), run.elapsedMs},
                           {QStringLiteral("totalRuns"), run.totalRuns},
                           {QStringLiteral("successRuns"), run.successRuns}};
        if (!run.failedModule.isEmpty())
            result.insert(QStringLiteral("failedModule"), run.failedModule);
        if (!run.error.isEmpty()) {
            result.insert(QStringLiteral("error"), run.error);
            result.insert(QStringLiteral("errorCode"), QStringLiteral("RUN_FAILED"));
            result.insert(QStringLiteral("retryable"), false);
        }
        return result;
    }
    establishUndoBarrier();
    QJsonObject result{{QStringLiteral("status"), QStringLiteral("started")},
                       {QStringLiteral("mode"), mode},
                       {QStringLiteral("async"), true},
                       {QStringLiteral("runId"), request.runId}};
    if (mode == QLatin1String("cycle")) {
        result.insert(QStringLiteral("sessionId"), request.sessionId);
        result.insert(QStringLiteral("maxCycles"), request.maxCycles);
        result.insert(QStringLiteral("note"), QStringLiteral("cycle mode ignores wait"));
    }
    return result;
}

QJsonObject AgentActor::stepOnce(const QJsonObject& params, const QJsonObject& folderDeleteTargetAuthorization) {
    Q_UNUSED(params);
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy())
        return makeToolError(QStringLiteral("Flow is running; single-step is unavailable"),
                             QStringLiteral("ENGINE_BUSY"), true);

    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError(QStringLiteral("No project opened"), QStringLiteral("NO_PROJECT"));

    // 若 MainWindow 在场，让它先执行既有 GUI→Engine 同步；无 GUI 的调用方仍走下方加载回退。
    emit runEngineSyncRequested();
    const QByteArray fingerprint = QCryptographicHash::hash(
        QJsonDocument(project->toJson()).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1);
    const QList<ModuleBase*> runtimeModules = engine.modules();
    const QList<ModuleInstance> projectModules = project->modules();
    bool runtimeMatchesProject = runtimeModules.size() == projectModules.size();
    for (int i = 0; runtimeMatchesProject && i < projectModules.size(); ++i) {
        runtimeMatchesProject = runtimeModules[i] && runtimeModules[i]->instanceName() == projectModules[i].id;
    }
    if (m_stepProjectId != project->id() || m_stepProjectFingerprint != fingerprint || !runtimeMatchesProject) {
        QString loadError;
        const QMetaObject::Connection errorConn = QObject::connect(
            &engine, &RunEngine::errorOccurred, &engine, [&loadError](const QString& error) { loadError = error; });
        const bool loaded = engine.loadProject(project);
        QObject::disconnect(errorConn);
        if (!loaded) {
            m_stepProjectId.clear();
            m_stepProjectFingerprint.clear();
            return makeToolError(loadError.isEmpty() ? QStringLiteral("Failed to load project") : loadError,
                                 QStringLiteral("INVALID_STATE"));
        }
        m_stepProjectId = project->id();
        m_stepProjectFingerprint = fingerprint;
    }

    if (engine.modules().isEmpty())
        return makeToolError(QStringLiteral("No modules to run"), QStringLiteral("INVALID_STATE"));
    const QStringList validationErrors = engine.validateFlow();
    if (!validationErrors.isEmpty())
        return makeToolError(validationErrors.join(QLatin1Char('\n')), QStringLiteral("FLOW_INVALID"));
    FlowExecutionService::JobRequest request;
    request.authorization = folderDeleteTargetAuthorization;
    // 连续单步共享 RunEngine 的累计 runId；仅在没有 step 游标时由 Service 分配新 runId。
    request.runId = engine.stepRunId();
    if (!FlowExecutionService::instance().stepOnce(&request))
        return makeToolError(QStringLiteral("Single-step execution failed"), QStringLiteral("STEP_FAILED"), true);
    establishUndoBarrier();
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("started")},
                       {QStringLiteral("runId"), request.runId},
                       {QStringLiteral("async"), true}};
}

QJsonObject AgentActor::resetStep(const QJsonObject& params) {
    Q_UNUSED(params);
    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy())
        return makeToolError(QStringLiteral("Flow is running; step position cannot be reset"),
                             QStringLiteral("ENGINE_BUSY"), true);
    engine.resetStepState();
    if (const Project* project = ProjectManager::instance().currentProject()) {
        m_stepProjectId = project->id();
        m_stepProjectFingerprint = QCryptographicHash::hash(
            QJsonDocument(project->toJson()).toJson(QJsonDocument::Compact), QCryptographicHash::Sha1);
    } else {
        m_stepProjectId.clear();
        m_stepProjectFingerprint.clear();
    }
    return QJsonObject{{"status", "reset"}, {"nextStep", "flow_entry"}};
}

QJsonObject AgentActor::validateFlow(const QJsonObject& params) {
    Q_UNUSED(params);
    Project* project = ProjectManager::instance().currentProject();
    if (!project)
        return makeToolError(QStringLiteral("No project opened"), QStringLiteral("NO_PROJECT"));

    RunEngine& engine = RunEngine::instance();
    if (engine.isBusy())
        return makeToolError(QStringLiteral("Flow is running; validation is unavailable"),
                             QStringLiteral("ENGINE_BUSY"), true);

    // Validation is read-only: never request GUI synchronization here, because a sync can reset
    // shared outputs and single-step state. Out-of-sync runtimes fail closed below.
    const QStringList messages = engine.validateProjectFlow(project);
    if (messages.size() == 1 && messages.first().startsWith(QLatin1String("Flow is running")))
        return makeToolError(messages.first(), QStringLiteral("ENGINE_BUSY"), true);
    if (messages.size() == 1 && messages.first().startsWith(QLatin1String("Runtime modules are out of sync")))
        return makeToolError(messages.first(), QStringLiteral("ENGINE_OUT_OF_SYNC"), true,
                             {{QStringLiteral("recommendedTool"), QStringLiteral("validate_workflow")}});

    QJsonArray issues;
    const QRegularExpression requiredInput(QStringLiteral("^节点 (.+) 的必需输入端口 (.+) 无上游连接$"));
    const QRegularExpression disabledOutput(QStringLiteral("^禁用节点 (.+) 无法旁路输出端口 (.+)，但被下游依赖$"));
    const QRegularExpression incompatibleEdge(
        QStringLiteral("^Connection ([^\\s.]+)\\.([^\\s ]+) \\(([^)]+)\\) is incompatible with "
                       "([^\\s.]+)\\.([^\\s ]+) \\(([^)]+)\\)$"));
    const QRegularExpression endpoint(QStringLiteral("([^.\\s]+)\\.([^.\\s]+)"));
    for (const QString& message : messages) {
        QJsonObject issue{{QStringLiteral("message"), message}, {QStringLiteral("scope"), QStringLiteral("project")}};
        QRegularExpressionMatch match = requiredInput.match(message);
        if (!match.hasMatch())
            match = disabledOutput.match(message);
        if (match.hasMatch()) {
            issue.insert(QStringLiteral("moduleId"), match.captured(1));
            issue.insert(QStringLiteral("portId"), match.captured(2));
        } else if ((match = incompatibleEdge.match(message)).hasMatch()) {
            issue.insert(QStringLiteral("sourceModuleId"), match.captured(1));
            issue.insert(QStringLiteral("sourcePortId"), match.captured(2));
            issue.insert(QStringLiteral("targetModuleId"), match.captured(4));
            issue.insert(QStringLiteral("targetPortId"), match.captured(5));
        } else if (message.contains(QLatin1String(". ")) || message.contains(QLatin1Char('.'))) {
            match = endpoint.match(message);
            if (match.hasMatch()) {
                issue.insert(QStringLiteral("moduleId"), match.captured(1));
                issue.insert(QStringLiteral("portId"), match.captured(2));
            }
        }
        issues.append(issue);
    }

    return QJsonObject{
        {QStringLiteral("status"), messages.isEmpty() ? QStringLiteral("valid") : QStringLiteral("invalid")},
        {QStringLiteral("valid"), messages.isEmpty()},
        {QStringLiteral("errors"), issues}};
}

void AgentActor::noteRunEngineSynchronized(const Project* project) {
    if (!project) {
        m_stepProjectId.clear();
        m_stepProjectFingerprint.clear();
        m_engineProjectDirty = true;
        return;
    }
    m_engineProjectDirty = false;
    m_stepProjectId = project->id();
    m_stepProjectFingerprint = QCryptographicHash::hash(QJsonDocument(project->toJson()).toJson(QJsonDocument::Compact),
                                                        QCryptographicHash::Sha1);
}

QJsonObject AgentActor::stopFlow(const QJsonObject& params) {
    Q_UNUSED(params);
    FlowExecutionService& service = FlowExecutionService::instance();
    RunEngine& engine = RunEngine::instance();
    if (!service.isActive() && !engine.isRunning() && !engine.isPaused() && !engine.isExecuting())
        return toolNoOp(QStringLiteral("engine not running; nothing to stop"));
    if (service.isActive())
        service.stop();
    else
        engine.stop();
    return QJsonObject{
        {QStringLiteral("status"), (engine.isExecuting() || service.state() == FlowExecutionService::State::Stopping)
                                       ? QStringLiteral("stopping")
                                       : QStringLiteral("stopped")}};
}

QJsonObject AgentActor::openProject(const QJsonObject& params) {
    QString path = params.value("path").toString();
    if (path.isEmpty())
        return makeToolError("Missing 'path' parameter", QStringLiteral("MISSING_PARAM"));

    // 阶段1 §3：未保存工程切换保护（默认 cancel，零副作用保留当前工程）
    const QJsonObject guard = guardUnsavedProject(params);
    if (!guard.isEmpty())
        return guard;

    // ProjectManager::openProject 已重构为先验证候选后替换（F07）：
    // 打开失败时当前工程、修改标记与撤销历史保持可用
    Project* opened = ProjectManager::instance().openProject(path);
    if (!opened)
        return makeToolError(QStringLiteral("Failed to open project: %1").arg(path), QStringLiteral("OPEN_FAILED"));

    Project* proj = ProjectManager::instance().currentProject();
    return QJsonObject{{"status", "opened"}, {"name", proj ? proj->name() : "unknown"}};
}

QJsonObject AgentActor::pauseFlow(const QJsonObject& params) {
    Q_UNUSED(params);
    RunEngine& engine = RunEngine::instance();
    FlowExecutionService& service = FlowExecutionService::instance();
    if (!service.isActive() && !engine.isRunning())
        return toolNoOp(QStringLiteral("engine not running; nothing to pause"));
    if (engine.isPaused() || service.state() == FlowExecutionService::State::Paused)
        return toolNoOp(QStringLiteral("already paused"));
    const bool applied = service.isActive() ? service.pauseRun() : (engine.pause(), engine.isPaused());
    if (!applied)
        return toolNoOp(QStringLiteral("flow state changed before pause was applied"));
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("paused")}};
}

QJsonObject AgentActor::resumeFlow(const QJsonObject& params, const QJsonObject& folderDeleteTargetAuthorization) {
    Q_UNUSED(params);
    RunEngine& engine = RunEngine::instance();
    FlowExecutionService& service = FlowExecutionService::instance();
    // A Cycle job can pause between iterations while RunEngine is idle. In that window the
    // service owns the paused state and must accept resume even though RunEngine has no paused
    // execution segment to resume.
    if (service.isActive() && service.state() == FlowExecutionService::State::Paused) {
        if (!service.continueRun(folderDeleteTargetAuthorization))
            return makeToolError(QStringLiteral("Paused flow changed before resume could start"),
                                 QStringLiteral("CONFIRMATION_EXPIRED"));
        return QJsonObject{{QStringLiteral("status"), QStringLiteral("resumed")}};
    }
    const RunResumeSnapshot snapshot = engine.resumeSnapshot();
    if (snapshot.state != RunState::Paused)
        return toolNoOp(QStringLiteral("not paused"));
    return resumeFlowForSnapshot(snapshot.runId, snapshot.sessionId, static_cast<int>(snapshot.state),
                                 snapshot.lifecycleGeneration, folderDeleteTargetAuthorization);
}

void AgentActor::bindConfirmedResumeSnapshot(const QString& runId, const QString& sessionId, int state,
                                             int lifecycleGeneration) {
    m_confirmedResumeSnapshotValid = true;
    m_confirmedResumeRunId = runId;
    m_confirmedResumeSessionId = sessionId;
    m_confirmedResumeState = state;
    m_confirmedResumeLifecycleGeneration = lifecycleGeneration;
}

void AgentActor::clearConfirmedResumeSnapshot() {
    m_confirmedResumeSnapshotValid = false;
    m_confirmedResumeRunId.clear();
    m_confirmedResumeSessionId.clear();
    m_confirmedResumeState = 0;
    m_confirmedResumeLifecycleGeneration = 0;
}

QJsonObject AgentActor::resumeFlowForSnapshot(const QString& runId, const QString& sessionId, int state,
                                              int lifecycleGeneration,
                                              const QJsonObject& folderDeleteTargetAuthorization) {
    const RunResumeSnapshot current = RunEngine::instance().resumeSnapshot();
    if (current.runId != runId || current.sessionId != sessionId || static_cast<int>(current.state) != state ||
        current.lifecycleGeneration != lifecycleGeneration)
        return makeToolError(QStringLiteral("Paused run changed before resume could start"),
                             QStringLiteral("CONFIRMATION_EXPIRED"));
    FlowExecutionService& service = FlowExecutionService::instance();
    if (service.isActive()) {
        const bool cyclePausedBetweenIterations = static_cast<RunState>(state) == RunState::Idle &&
                                                  service.state() == FlowExecutionService::State::Paused &&
                                                  service.currentJob() == FlowExecutionService::JobType::Cycle;
        if (static_cast<RunState>(state) != RunState::Paused && !cyclePausedBetweenIterations)
            return toolNoOp(QStringLiteral("not paused when the resume confirmation was created"));
        if (!service.continueRun(folderDeleteTargetAuthorization))
            return makeToolError(QStringLiteral("Paused run changed before resume could start"),
                                 QStringLiteral("CONFIRMATION_EXPIRED"));
    } else if (static_cast<RunState>(state) != RunState::Paused ||
               !RunEngine::instance().resumeExpected(current, folderDeleteTargetAuthorization)) {
        return makeToolError(QStringLiteral("Paused run changed before resume could start"),
                             QStringLiteral("CONFIRMATION_EXPIRED"));
    }
    return QJsonObject{{QStringLiteral("status"), QStringLiteral("resumed")}};
}

} // namespace DeepLux
