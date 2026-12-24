#pragma once

#include "platform/Platform.h"

#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <optional>

namespace DeepLux {

class Project;

/**
 * @brief 记忆作用域：Project=按工程隔离；Domain=跨工程领域配方；User=全局用户偏好
 */
enum class MemoryScope { Project, Domain, User };

/**
 * @brief 记忆类型：纠正 / 偏好 / 失败教训 / 工作流配方
 */
enum class MemoryKind { Correction, Preference, FailureLesson, WorkflowRecipe };

/**
 * @brief 记忆生命周期状态；Superseded 与 Disabled 不参与检索与召回
 */
enum class MemoryStatus { Candidate, Active, Pinned, Superseded, Disabled };

// 枚举 <-> 字符串转换；无法识别的字符串回退默认值（Project / Preference / Candidate）
DEEPLUX_API QString scopeToString(MemoryScope scope);
DEEPLUX_API MemoryScope scopeFromString(const QString& text);
DEEPLUX_API QString kindToString(MemoryKind kind);
DEEPLUX_API MemoryKind kindFromString(const QString& text);
DEEPLUX_API QString statusToString(MemoryStatus status);
DEEPLUX_API MemoryStatus statusFromString(const QString& text);

/**
 * @brief 单条结构化记忆（设计：docs/superpowers/plans/2026-12-23-agent-self-evolution-plan.md）
 */
struct DEEPLUX_API AgentMemoryEntry {
    QString id; // "mem_<12-hex>"
    MemoryScope scope = MemoryScope::Project;
    MemoryKind kind = MemoryKind::Preference;
    MemoryStatus status = MemoryStatus::Active;
    QString conflictKey;   // 归一化冲突键（trimmed+lowercase），如 "cropimage:mode"
    QString rule;          // 简明可执行指令（<= 1000 字符）
    QString rationale;     // 证据/依据（<= 1000 字符），如 agent_did -> user_fixed_to
    QString source;        // explicit | confirm_reject | undo | post_edit_override | tune_rollback | workflow_distill
    QStringList plugins;   // 触发插件 ID/名称
    QStringList tools;     // 触发工具名
    QStringList keywords;  // 触发中英文关键词
    int evidenceCount = 1; // 同规则重复证据计数（>= 2 时候选自动晋升）
    int hitCount = 0;      // 被 recallForContext 召回次数
    QString createdAt;     // ISO-8601 UTC
    QString updatedAt;     // ISO-8601 UTC
    QString lastHitAt;     // ISO-8601 UTC（空 = 从未召回）
    QString supersededBy;  // status == Superseded 时指向更新的条目 id

    QJsonObject toJson() const;
    static AgentMemoryEntry fromJson(const QJsonObject& obj);
};

/**
 * @brief Agent 自进化结构化记忆存储（Phase 1-3）
 *
 * 存储路径（自动遵循 DEEPLUX_APP_DATA_DIR 测试隔离）：
 * - Project: <AppData>/agent_sessions/<projectKey>/memory.json（project == nullptr 时返回空/false）
 * - Domain:  <AppData>/agent_memory/domain_memory.json
 * - User:    <AppData>/agent_memory/user_prefs.json
 * - 工具用量: <AppData>/agent_memory/tool_usage.json
 * 所有 JSON 写入均经 QSaveFile(setDirectWriteFallback(false)) 原子提交。
 *
 * 全部 API 为静态方法；内部 QMutex 保护进程内待验证观察状态与文件读改写，可跨线程调用。
 * 安全不变量：记忆自进化绝不放宽 ToolSchema dangerous/readOnly 策略、确认门或文件输出授权。
 */
class DEEPLUX_API AgentMemoryStore {
public:
    // ---- Phase 1：核心 CRUD 与召回 ----

    /// 写入/更新一条记忆：rule 去空白后为空则拒绝；rule/rationale 截断到 1000 字符；
    /// conflictKey 归一化（trimmed+lowercase）；id 为空时生成 "mem_<12-hex>"。
    /// 同作用域文件内按 conflictKey 做证据累积/自动晋升/冲突取代（Pinned 仅 explicit 来源可取代）；
    /// entry.id 命中已有条目时按 ID 直接编辑可变字段。成功时 *outId 为最终条目 id。
    static bool upsertEntry(const Project* project, AgentMemoryEntry entry, QString* outId = nullptr);

    /// 列出记忆；includeInactive == false 时排除 Superseded/Disabled。
    static QList<AgentMemoryEntry> listEntries(const Project* project,
                                               std::optional<MemoryScope> scopeFilter = std::nullopt,
                                               bool includeInactive = false);

    /// 检索：ASCII 词元 + CJK 2-gram 计分，activePlugins 命中加分，状态权重（Pinned > Active > Candidate），
    /// Project 作用域亲和加分；排除 Superseded/Disabled。query 与 activePlugins 均为空时
    /// 按状态 > 证据数 > 更新时间返回头部 Pinned/Active 条目。
    static QList<AgentMemoryEntry> searchEntries(const Project* project, const QString& query,
                                                 const QStringList& activePlugins = {}, int limit = 5,
                                                 std::optional<MemoryScope> scopeFilter = std::nullopt);

    /// 召回并注入动态上下文：紧凑 bullet 行（- [<scope>/<kind>/<status> id=<id>] <rule>），
    /// 在 maxChars 内干净截断；对召回条目累加 hitCount 并刷新 lastHitAt。无命中返回空串。
    static QString recallForContext(const Project* project, const QString& recentQuery,
                                    const QStringList& activePlugins = {}, int maxEntries = 5, int maxChars = 1200);

    /// 按 id 设置状态（scopeHint 为空时在全部作用域中查找）。
    static bool setEntryStatus(const Project* project, const QString& id, MemoryStatus status,
                               std::optional<MemoryScope> scopeHint = std::nullopt);

    /// 按 id 删除条目。
    static bool removeEntry(const Project* project, const QString& id,
                            std::optional<MemoryScope> scopeHint = std::nullopt);

    /// 清理超过 maxAgeDays 天仍未晋升的 Candidate 条目，返回删除数量。
    static int pruneStaleCandidates(const Project* project, int maxAgeDays = 30);

    // ---- Phase 2：隐式学习（后编辑覆盖 + 工作流提炼） ----

    /// 记录 Agent 对 (projectKey, instanceId, paramKey) 写入的参数值与时间戳（进程内，不落盘）。
    static void recordAgentParamEdit(const Project* project, const QString& instanceId, const QString& pluginId,
                                     const QJsonObject& patchedParams, qint64 nowMs = 0);

    /// 缓冲用户参数改动（进程内待验证观察，不落盘——过滤未经验证的滑杆拖动）；后写覆盖先写。
    static void observeUserParamEdit(const Project* project, const QString& instanceId, const QString& pluginId,
                                     const QJsonObject& oldParams, const QJsonObject& newParams, qint64 nowMs = 0);

    /// 流程验证通过（runFinished(success) / projectSaved）时排空该工程的待验证观察：
    /// 若窗口期内 Agent 写过同一 (instanceId, paramKey) 且用户值不同，则 upsert 一条
    /// Project 作用域 Correction 候选记忆（source=post_edit_override）。返回创建/更新的记忆数。
    static int onFlowVerified(const Project* project, qint64 nowMs = 0, qint64 overrideWindowMs = 300000);

    /// 清空观察状态：project 为空时清全部，否则仅清该工程。
    static void clearPendingObservations(const Project* project = nullptr);

    /// 从当前工程提炼工作流配方（模块顺序 + 关键连接含 region:* 端口 + 视口布局），
    /// upsert 后返回条目 id；失败返回空串。
    static QString distillWorkflowRecipe(const Project* project, const QString& title,
                                         MemoryScope scope = MemoryScope::Project);

    // ---- Phase 3：Playbook 导出与工具用量统计 ----

    /// 记录一次成功工具调用（全局 + 按工程计数，并登记工具类别）。
    /// persistToDisk=false 时仅更新进程内计数（零磁盘 I/O，不污染只读工具的文件系统契约），
    /// 可由 flushToolUsage() 在轮末保存会话时统一落盘。
    static void recordToolUsage(const Project* project, const QString& toolName, const QString& category,
                                bool persistToDisk = true);
    static void flushToolUsage();

    /// 工具用量计数：project 非空返回该工程计数，nullptr 返回全局计数。
    static QHash<QString, int> toolUsageCounts(const Project* project = nullptr);

    /// 按用量聚合的前 maxCategories 个工具类别名（用量降序，稳定排序）。
    static QStringList topToolCategories(const Project* project, int maxCategories = 2);

    /// 将记忆条目导出为 <knowledgeDir>/playbook_<纯字母数字id>.md（QSaveFile 原子写，
    /// 规范化路径必须严格位于 knowledgeDir 内）。成功返回文件路径，失败返回空串并置 *outError。
    static QString exportPlaybookToUserKnowledge(const Project* project, const QString& entryId,
                                                 const QString& knowledgeDir, QString* outError = nullptr);

private:
    struct AgentEditRecord {
        QString pluginId;
        QJsonValue value;
        qint64 timestampMs = 0;
    };
    struct PendingUserEdit {
        QString pluginId;
        QJsonValue oldValue;
        QJsonValue newValue;
        qint64 timestampMs = 0;
    };

    static QString memoryDirectory();
    static QString memoryFilePathFor(const Project* project, MemoryScope scope);
    static QString toolUsageFilePath();
    static QList<AgentMemoryEntry> loadEntries(const QString& path);
    static bool saveEntries(const QString& path, const QList<AgentMemoryEntry>& entries);
    static QList<AgentMemoryEntry> collectEntries(const Project* project, std::optional<MemoryScope> scopeFilter);

    // 以下辅助函数要求调用方已持有 s_mutex（避免递归加锁死锁）
    static QList<AgentMemoryEntry> searchEntriesLocked(const Project* project, const QString& query,
                                                       const QStringList& activePlugins, int limit,
                                                       std::optional<MemoryScope> scopeFilter);
    static QJsonObject readToolUsageRoot();
    static QHash<QString, int> toolUsageCountsLocked(const Project* project);

    inline static QMutex s_mutex;
    // projectKey -> instanceId -> paramKey -> Agent 写入的参数值记录
    inline static QHash<QString, QHash<QString, QHash<QString, AgentEditRecord>>> s_agentEdits;
    // projectKey -> instanceId -> paramKey -> 待流程验证确认的用户参数改动
    inline static QHash<QString, QHash<QString, QHash<QString, PendingUserEdit>>> s_pendingUserEdits;
    // 进程内工具用量缓冲（persistToDisk=false 时零磁盘 I/O，flushToolUsage 时合并落盘）
    inline static QHash<QString, int> s_memGlobalToolCounts;
    inline static QHash<QString, QHash<QString, int>> s_memProjectToolCounts;
    inline static QHash<QString, QString> s_memToolCategories;
};

} // namespace DeepLux