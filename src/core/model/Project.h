#pragma once

#include "../display/ViewportBinding.h"
#include "../engine/TriggerGroup.h"
#include "../platform/Platform.h"
#include "DataSource.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUuid>
#include <memory>
#include <optional>

namespace DeepLux {

/**
 * @brief 模块连接
 *
 * 格式 3.0 使用稳定字符串端口 ID（fromPort/toPort）。
 * fromOutput/toInput 保留为旧 2.0 整数序号，仅用于迁移与兼容。
 */
struct ModuleConnection {
    QString fromModuleId;
    QString toModuleId;
    int fromOutput = 0;
    int toInput = 0;
    QString fromPort; // 3.0: 源端口 ID（如 "image"）
    QString toPort;   // 3.0: 目标端口 ID
    QString edgeType; // 3.0: "data" 或 "control"

    QJsonObject toJson() const;
    static ModuleConnection fromJson(const QJsonObject& json);
};

/**
 * @brief 流程（3.0）：一个工程可含多个流程，现阶段至少 main
 */
struct ProjectFlow {
    QString id = QStringLiteral("main");
    QString name;
    QStringList nodeIds; // 该流程包含的模块实例 ID（有序）

    QJsonObject toJson() const;
    static ProjectFlow fromJson(const QJsonObject& json);
};

/**
 * @brief 迁移记录（3.0）
 */
struct MigrationRecord {
    QString originalVersion;
    QDateTime migratedAt;
    QStringList warnings; // 自动修复/警告/阻塞项

    QJsonObject toJson() const;
    static MigrationRecord fromJson(const QJsonObject& json);
};

/**
 * @brief 模块实例
 */
struct ModuleInstance {
    QString id;
    QString moduleId;
    QString name;
    int posX = 0;
    int posY = 0;
    QJsonObject params;
    QString note;            // 3.0: 备注
    bool enabled = true;     // 3.0: 启用状态
    bool breakpoint = false; // 3.0: 断点

    QJsonObject toJson() const;
    static ModuleInstance fromJson(const QJsonObject& json);
};

/**
 * @brief 相机配置
 */
struct CameraConfig {
    QString id;
    QString type;
    QString serialNumber;
    QJsonObject config;

    QJsonObject toJson() const;
    static CameraConfig fromJson(const QJsonObject& json);
};

/**
 * @brief 结构事务候选：完整的模块顺序 + 完整连接列表
 *
 * orderedIds 必须是当前工程模块 ID 的一个完整排列；connections 为事务提交后的
 * 全量连接。图/端口/控制结构校验由调用方（FlowGraphAnalyzer）负责，Project
 * 只做与引擎无关的结构前置校验。
 */
struct FlowGraphCandidate {
    QStringList orderedIds;
    QList<ModuleConnection> connections;
};

/**
 * @brief 结构编辑来源，用于区分 GUI / Agent / 系统触发的结构变更
 */
enum class StructureEditOrigin { Gui, Agent, System };

/**
 * @brief 项目类
 */
class DEEPLUX_API Project : public QObject {
    Q_OBJECT

public:
    enum class PositionChangeSource { Unspecified, Gui, Agent };
    enum class ParameterChangeSource { Unknown, Gui, Agent };
    enum class RuntimeField { Note, Enabled, Breakpoint };
    enum class RuntimeFieldChangeSource { External, Agent };
    enum class ModuleOrderChangeSource { External, Agent };
    struct PositionGenerations {
        quint64 gui = 0;
        quint64 agent = 0;
    };
    struct ParameterGenerations {
        quint64 gui = 0;
        quint64 agent = 0;
    };
    struct RuntimeFieldExternalGenerations {
        quint64 note = 0;
        quint64 enabled = 0;
        quint64 breakpoint = 0;
    };

    explicit Project(QObject* parent = nullptr);
    ~Project() override;

    // 基本信息
    QString id() const {
        return m_id;
    }
    quint64 runtimeIdentity() const {
        return m_runtimeIdentity;
    }
    QString name() const {
        return m_name;
    }
    void setName(const QString& name);

    QString filePath() const {
        return m_filePath;
    }
    void setFilePath(const QString& path);

    QDateTime created() const {
        return m_created;
    }
    QDateTime modifiedTime() const {
        return m_modifiedTime;
    }

    // 模块管理
    QList<ModuleInstance> modules() const {
        return m_modules;
    }
    void addModule(const ModuleInstance& module, int index = -1,
                   ModuleOrderChangeSource source = ModuleOrderChangeSource::External);
    void removeModule(const QString& instanceId, ModuleOrderChangeSource source = ModuleOrderChangeSource::External);
    void updateModule(const QString& instanceId, const ModuleInstance& module,
                      PositionChangeSource positionSource = PositionChangeSource::Unspecified,
                      ParameterChangeSource parameterSource = ParameterChangeSource::Unknown,
                      RuntimeFieldChangeSource runtimeFieldSource = RuntimeFieldChangeSource::External);
    PositionGenerations positionGenerations(const QString& instanceId) const;
    ParameterGenerations parameterGenerations(const QString& instanceId, const QString& key) const;
    quint64 parameterInstanceGeneration(const QString& instanceId) const;
    quint64 runtimeFieldExternalGeneration(const QString& instanceId, RuntimeField field) const;
    quint64 moduleOrderExternalGeneration() const {
        return m_moduleOrderExternalGeneration;
    }
    bool setModuleParam(const QString& instanceId, const QString& key, const QJsonValue& value,
                        ParameterChangeSource source = ParameterChangeSource::Unknown);
    bool removeModuleParam(const QString& instanceId, const QString& key,
                           ParameterChangeSource source = ParameterChangeSource::Unknown);
    bool moveModule(const QString& instanceId, int newIndex,
                    ModuleOrderChangeSource source = ModuleOrderChangeSource::External);
    /// 仅更新节点坐标；发 modulePositionChanged（不发 moduleUpdated）。
    void setModulePosition(const QString& instanceId, int x, int y);
    /// 按给定完整顺序重排模块；成功发 modulesReordered。
    bool reorderModules(const QStringList& orderedIds);
    /// 原子结构事务：仅做结构前置校验，成功时一次性替换模块顺序与连接。
    bool applyStructureTransaction(const FlowGraphCandidate& candidate, StructureEditOrigin origin, QString* error);
    /// 模块顺序 + 连接声明顺序（含声明下标）的 SHA-1；绝不排序连接。
    QString structureFingerprint() const;
    /// 由候选快照计算同一指纹（只读，允许在事务提交前预测提交后的指纹）。
    static QString structureFingerprintFor(const QStringList& orderedIds, const QList<ModuleConnection>& connections);
    /// 仅发出 structureChanged(origin)，不修改任何状态。
    /// 供 Agent 结构 undo 命令等"直接调用 addModule/addConnection 的调用方"补齐来源信号。
    void notifyStructureChange(StructureEditOrigin origin);
    /// 当前会话标识：新建/加载工程都会生成新值。
    QUuid sessionToken() const;
    bool layoutInitialized() const {
        return m_layoutInitialized;
    }
    void setLayoutInitialized(bool initialized);
    /// 返回指向 QList 内部元素的指针——调用方不得跨 addModule/removeModule 持有此指针
    ModuleInstance* findModule(const QString& instanceId);
    /// 按值返回模块实例，适合跨 undo/redo、add/remove 等模型变更边界使用
    std::optional<ModuleInstance> moduleById(const QString& instanceId) const;

    // 连接管理
    QList<ModuleConnection> connections() const {
        return m_connections;
    }
    void addConnection(const ModuleConnection& conn, int index = -1);
    void removeConnection(const QString& fromId, const QString& toId);
    void removeConnectionWithPorts(const QString& fromId, const QString& fromPort, const QString& toId,
                                   const QString& toPort);
    void setConnections(const QList<ModuleConnection>& conns);

    // 相机配置
    QList<CameraConfig> cameras() const {
        return m_cameras;
    }
    void addCamera(const CameraConfig& camera);
    void removeCamera(const QString& cameraId);
    const CameraConfig* findCamera(const QString& cameraId) const;

    // 数据源管理
    QList<DataSource> dataSources() const {
        return m_dataSources;
    }
    quint64 dataSourceCollectionGeneration() const {
        return m_dataSourceCollectionGeneration;
    }
    void addDataSource(const DataSource& ds);
    void removeDataSource(const QString& id);
    /// 按值返回拷贝以避免悬垂指针——DataSource 是轻量结构体，拷贝开销可忽略
    std::optional<DataSource> findDataSource(const QString& id) const;

    // 流程（3.0）
    QList<ProjectFlow> flows() const {
        return m_flows;
    }
    void setFlows(const QList<ProjectFlow>& flows);
    ProjectFlow flow(const QString& flowId) const;
    QString activeFlowId() const {
        return m_activeFlowId.isEmpty() ? QStringLiteral("main") : m_activeFlowId;
    }
    void setActiveFlowId(const QString& flowId);
    bool addFlow(const QString& id, const QString& name);
    bool removeFlow(const QString& id);
    bool assignModuleToFlow(const QString& moduleId, const QString& flowId);
    QList<ModuleInstance> modulesInFlow(const QString& flowId) const;
    QList<ModuleConnection> connectionsInFlow(const QString& flowId) const;

    // 多输入源同步组（TriggerGroup）
    QList<TriggerGroupSpec> triggerGroups() const {
        return m_triggerGroups;
    }
    void setTriggerGroups(const QList<TriggerGroupSpec>& groups);

    // 参数覆盖集合（3.0 recipes）
    QJsonObject recipes() const {
        return m_recipes;
    }
    void setRecipes(const QJsonObject& recipes);

    // 运行看板配置（3.0 dashboard）
    QJsonObject dashboard() const {
        return m_dashboard;
    }
    void setDashboard(const QJsonObject& dashboard);

    // 多视口分屏与声明式绑定配置
    ViewportLayoutPreset viewportLayout() const {
        return m_viewportLayout;
    }
    void setViewportLayout(ViewportLayoutPreset preset);
    QList<ViewportBinding> viewportBindings() const {
        return m_viewportBindings;
    }
    void setViewportBindings(const QList<ViewportBinding>& bindings);

    // 迁移记录（3.0）
    MigrationRecord migration() const {
        return m_migration;
    }
    void setMigration(const MigrationRecord& rec);

    // 格式版本
    QString formatVersion() const {
        return m_formatVersion;
    }
    void setFormatVersion(const QString& v) {
        m_formatVersion = v;
    }

    // 序列化
    QJsonObject toJson() const;
    // Execution identity excludes canvas-only coordinates and layout state.
    QByteArray executionFingerprint() const;
    bool fromJson(const QJsonObject& json);

    // 文件操作
    bool save(const QString& path = QString());
#ifdef DEEPLUX_ENABLE_TEST_HOOKS
    static void failNextSaveAfterBytesForTesting(qint64 bytes);
#endif
    bool load(const QString& path);

    bool isModified() const {
        return m_hasUnsavedChanges;
    }
    void setModified(bool modified);

signals:
    void nameChanged(const QString& name);
    void moduleAdded(const ModuleInstance& module);
    void moduleUpdated(const ModuleInstance& module);
    void modulePositionChanged(const QString& instanceId, int x, int y);
    void moduleRemoved(const QString& instanceId);
    void moduleMoved(const QString& instanceId, int newIndex);
    void connectionAdded(const ModuleConnection& conn);
    void connectionRemoved(const QString& fromId, const QString& toId);
    void connectionRemovedWithPorts(const QString& fromId, const QString& fromPort, const QString& toId,
                                    const QString& toPort);
    void dataSourceAdded(const DataSource& ds);
    void dataSourceRemoved(const QString& id);
    void modulesReordered();
    void structureChanged(StructureEditOrigin origin);
    void modifiedChanged(bool modified);
    void flowsChanged();
    void activeFlowChanged(const QString& flowId);

private:
    void touch(); // 更新修改时间
    void recordParameterChanges(const QString& instanceId, const QSet<QString>& keys, ParameterChangeSource source);

    QString m_id;
    quint64 m_runtimeIdentity = 0;
    QString m_name;
    QString m_filePath;
    QDateTime m_created;
    QDateTime m_modifiedTime;
    bool m_hasUnsavedChanges = false;

    QList<ModuleInstance> m_modules;
    QHash<QString, PositionGenerations> m_positionGenerations;
    QHash<QString, QHash<QString, ParameterGenerations>> m_parameterGenerations;
    QHash<QString, quint64> m_parameterInstanceGenerations;
    QHash<QString, RuntimeFieldExternalGenerations> m_runtimeFieldExternalGenerations;
    quint64 m_moduleOrderExternalGeneration = 0;
    QList<ModuleConnection> m_connections;
    QList<CameraConfig> m_cameras;
    QList<DataSource> m_dataSources;
    // Runtime-only confirmation epoch. Bumps on every successful collection replacement/add/remove.
    quint64 m_dataSourceCollectionGeneration = 0;

    // 3.0 新增
    QString m_formatVersion = QStringLiteral("3.0");
    QList<ProjectFlow> m_flows;
    QString m_activeFlowId = QStringLiteral("main");
    QList<TriggerGroupSpec> m_triggerGroups;
    QJsonObject m_recipes;
    QJsonObject m_dashboard;
    MigrationRecord m_migration;

    // B2：布局初始化标记与会话标识（fromJson 重新生成会话标识）
    bool m_layoutInitialized = false;
    QUuid m_sessionToken;
    ViewportLayoutPreset m_viewportLayout = ViewportLayoutPreset::Single;
    QList<ViewportBinding> m_viewportBindings;
};

} // namespace DeepLux

Q_DECLARE_METATYPE(DeepLux::ModuleInstance)
Q_DECLARE_METATYPE(DeepLux::StructureEditOrigin)
