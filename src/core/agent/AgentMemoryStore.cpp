#include "AgentMemoryStore.h"

#include "AgentSessionStore.h"
#include "model/Project.h"
#include "platform/PathUtils.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QPair>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace DeepLux {

namespace {

QString nowIsoUtc() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QJsonObject readJsonFile(const QString& path, bool* ok = nullptr) {
    if (ok)
        *ok = false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    if (ok)
        *ok = true;
    return doc.object();
}

bool writeJsonFile(const QString& path, const QJsonObject& obj) {
    const QFileInfo info(path);
    QDir().mkpath(info.absolutePath());
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

QStringList toStringList(const QJsonValue& value) {
    QStringList out;
    for (const QJsonValue& item : value.toArray()) {
        const QString text = item.toString();
        if (!text.isEmpty())
            out.append(text);
    }
    return out;
}

/// JSON 值 -> 简短文本（用于 Correction 记忆的 rule/rationale 表述）
QString jsonValueToText(const QJsonValue& value) {
    if (value.isString())
        return value.toString();
    if (value.isBool())
        return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble())
        return QString::number(value.toDouble());
    if (value.isObject())
        return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    if (value.isArray())
        return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    return value.toString(); // null / undefined 等
}

QString truncateText(const QString& text, int maxChars) {
    if (maxChars <= 0)
        return {};
    if (text.size() <= maxChars)
        return text;
    return text.left(qMax(0, maxChars - 3)) + QStringLiteral("...");
}

// ASCII 词元 + CJK 2-gram（与 readDocumentation 相同的分词手法，无需外部分词器）
QStringList tokenizeMemoryText(const QString& input) {
    const QString lower = input.toLower();
    QStringList tokens;
    static const QRegularExpression wordRe(QStringLiteral("[a-z0-9_.:-]+"));
    QRegularExpressionMatchIterator it = wordRe.globalMatch(lower);
    while (it.hasNext()) {
        const QString word = it.next().captured(0);
        if (!word.isEmpty())
            tokens.append(word);
    }
    // 提取连续 CJK 字符做 2-gram + 单字补齐，无需外部分词器即可匹配中文术语
    QString cjkRun;
    auto flushCjk = [&]() {
        if (cjkRun.isEmpty())
            return;
        if (cjkRun.size() == 1) {
            tokens.append(cjkRun);
        } else {
            for (int i = 0; i + 1 < cjkRun.size(); ++i)
                tokens.append(cjkRun.mid(i, 2));
            if (cjkRun.size() <= 6)
                tokens.append(cjkRun);
        }
        cjkRun.clear();
    };
    for (const QChar ch : lower) {
        if (ch.unicode() >= 0x4E00 && ch.unicode() <= 0x9FFF)
            cjkRun.append(ch);
        else
            flushCjk();
    }
    flushCjk();
    return tokens;
}

void mergeUniqueStrings(QStringList& target, const QStringList& extra) {
    for (const QString& item : extra) {
        const QString trimmed = item.trimmed();
        if (trimmed.isEmpty())
            continue;
        bool exists = false;
        for (const QString& have : target) {
            if (have.compare(trimmed, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists)
            target.append(trimmed);
    }
}

struct ScoredMemory {
    AgentMemoryEntry entry;
    double score = 0.0;
};

QString viewportPresetName(ViewportLayoutPreset preset) {
    switch (preset) {
    case ViewportLayoutPreset::Split2:
        return QStringLiteral("Split2");
    case ViewportLayoutPreset::Split3:
        return QStringLiteral("Split3");
    case ViewportLayoutPreset::Grid4:
        return QStringLiteral("Grid4");
    case ViewportLayoutPreset::Single:
        break;
    }
    return QStringLiteral("Single");
}

QString buildPlaybookMarkdown(const AgentMemoryEntry& entry) {
    QString markdown;
    markdown += QStringLiteral("## 记忆配方（%1/%2）：%3\n\n")
                    .arg(kindToString(entry.kind), scopeToString(entry.scope), entry.id);
    markdown += QStringLiteral("- Scope: %1\n").arg(scopeToString(entry.scope));
    markdown += QStringLiteral("- Kind: %1\n").arg(kindToString(entry.kind));
    markdown += QStringLiteral("- Status: %1\n").arg(statusToString(entry.status));
    if (!entry.source.isEmpty())
        markdown += QStringLiteral("- Source: %1\n").arg(entry.source);
    if (!entry.conflictKey.isEmpty())
        markdown += QStringLiteral("- ConflictKey: %1\n").arg(entry.conflictKey);
    if (!entry.plugins.isEmpty())
        markdown += QStringLiteral("- Plugins: %1\n").arg(entry.plugins.join(QStringLiteral(", ")));
    if (!entry.tools.isEmpty())
        markdown += QStringLiteral("- Tools: %1\n").arg(entry.tools.join(QStringLiteral(", ")));
    markdown += QLatin1Char('\n');
    markdown += QStringLiteral("## 规则\n\n%1\n\n").arg(entry.rule.simplified());
    markdown += QStringLiteral("## 依据\n\n%1\n")
                    .arg(entry.rationale.isEmpty() ? QStringLiteral("（无）") : entry.rationale.simplified());
    return markdown;
}

} // namespace

QString scopeToString(MemoryScope scope) {
    switch (scope) {
    case MemoryScope::Domain:
        return QStringLiteral("domain");
    case MemoryScope::User:
        return QStringLiteral("user");
    case MemoryScope::Project:
        break;
    }
    return QStringLiteral("project");
}

MemoryScope scopeFromString(const QString& text) {
    if (text.compare(QStringLiteral("domain"), Qt::CaseInsensitive) == 0)
        return MemoryScope::Domain;
    if (text.compare(QStringLiteral("user"), Qt::CaseInsensitive) == 0)
        return MemoryScope::User;
    return MemoryScope::Project;
}

QString kindToString(MemoryKind kind) {
    switch (kind) {
    case MemoryKind::Correction:
        return QStringLiteral("correction");
    case MemoryKind::FailureLesson:
        return QStringLiteral("failure_lesson");
    case MemoryKind::WorkflowRecipe:
        return QStringLiteral("workflow_recipe");
    case MemoryKind::Preference:
        break;
    }
    return QStringLiteral("preference");
}

MemoryKind kindFromString(const QString& text) {
    if (text.compare(QStringLiteral("correction"), Qt::CaseInsensitive) == 0)
        return MemoryKind::Correction;
    if (text.compare(QStringLiteral("failure_lesson"), Qt::CaseInsensitive) == 0)
        return MemoryKind::FailureLesson;
    if (text.compare(QStringLiteral("workflow_recipe"), Qt::CaseInsensitive) == 0)
        return MemoryKind::WorkflowRecipe;
    return MemoryKind::Preference;
}

QString statusToString(MemoryStatus status) {
    switch (status) {
    case MemoryStatus::Candidate:
        return QStringLiteral("candidate");
    case MemoryStatus::Pinned:
        return QStringLiteral("pinned");
    case MemoryStatus::Superseded:
        return QStringLiteral("superseded");
    case MemoryStatus::Disabled:
        return QStringLiteral("disabled");
    case MemoryStatus::Active:
        break;
    }
    return QStringLiteral("active");
}

MemoryStatus statusFromString(const QString& text) {
    if (text.compare(QStringLiteral("candidate"), Qt::CaseInsensitive) == 0)
        return MemoryStatus::Candidate;
    if (text.compare(QStringLiteral("pinned"), Qt::CaseInsensitive) == 0)
        return MemoryStatus::Pinned;
    if (text.compare(QStringLiteral("superseded"), Qt::CaseInsensitive) == 0)
        return MemoryStatus::Superseded;
    if (text.compare(QStringLiteral("disabled"), Qt::CaseInsensitive) == 0)
        return MemoryStatus::Disabled;
    return MemoryStatus::Active;
}

QJsonObject AgentMemoryEntry::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("scope"), scopeToString(scope));
    obj.insert(QStringLiteral("kind"), kindToString(kind));
    obj.insert(QStringLiteral("status"), statusToString(status));
    obj.insert(QStringLiteral("conflictKey"), conflictKey);
    obj.insert(QStringLiteral("rule"), rule);
    obj.insert(QStringLiteral("rationale"), rationale);
    obj.insert(QStringLiteral("source"), source);
    if (!plugins.isEmpty())
        obj.insert(QStringLiteral("plugins"), QJsonArray::fromStringList(plugins));
    if (!tools.isEmpty())
        obj.insert(QStringLiteral("tools"), QJsonArray::fromStringList(tools));
    if (!keywords.isEmpty())
        obj.insert(QStringLiteral("keywords"), QJsonArray::fromStringList(keywords));
    obj.insert(QStringLiteral("evidenceCount"), evidenceCount);
    obj.insert(QStringLiteral("hitCount"), hitCount);
    obj.insert(QStringLiteral("createdAt"), createdAt);
    obj.insert(QStringLiteral("updatedAt"), updatedAt);
    if (!lastHitAt.isEmpty())
        obj.insert(QStringLiteral("lastHitAt"), lastHitAt);
    if (!supersededBy.isEmpty())
        obj.insert(QStringLiteral("supersededBy"), supersededBy);
    return obj;
}

AgentMemoryEntry AgentMemoryEntry::fromJson(const QJsonObject& obj) {
    AgentMemoryEntry entry;
    entry.id = obj.value(QStringLiteral("id")).toString();
    entry.scope = scopeFromString(obj.value(QStringLiteral("scope")).toString());
    entry.kind = kindFromString(obj.value(QStringLiteral("kind")).toString());
    entry.status = statusFromString(obj.value(QStringLiteral("status")).toString());
    entry.conflictKey = obj.value(QStringLiteral("conflictKey")).toString();
    entry.rule = obj.value(QStringLiteral("rule")).toString();
    entry.rationale = obj.value(QStringLiteral("rationale")).toString();
    entry.source = obj.value(QStringLiteral("source")).toString();
    entry.plugins = toStringList(obj.value(QStringLiteral("plugins")));
    entry.tools = toStringList(obj.value(QStringLiteral("tools")));
    entry.keywords = toStringList(obj.value(QStringLiteral("keywords")));
    entry.evidenceCount = obj.value(QStringLiteral("evidenceCount")).toInt(1);
    entry.hitCount = obj.value(QStringLiteral("hitCount")).toInt();
    entry.createdAt = obj.value(QStringLiteral("createdAt")).toString();
    entry.updatedAt = obj.value(QStringLiteral("updatedAt")).toString();
    entry.lastHitAt = obj.value(QStringLiteral("lastHitAt")).toString();
    entry.supersededBy = obj.value(QStringLiteral("supersededBy")).toString();
    return entry;
}

QString AgentMemoryStore::memoryDirectory() {
    return QDir(PathUtils::appDataPath()).filePath(QStringLiteral("agent_memory"));
}

QString AgentMemoryStore::memoryFilePathFor(const Project* project, MemoryScope scope) {
    switch (scope) {
    case MemoryScope::Project: {
        const QString key = AgentSessionStore::projectKeyFor(project);
        if (key.isEmpty())
            return {};
        return QDir(AgentSessionStore::sessionDirectory()).filePath(QStringLiteral("%1/memory.json").arg(key));
    }
    case MemoryScope::Domain:
        return QDir(memoryDirectory()).filePath(QStringLiteral("domain_memory.json"));
    case MemoryScope::User:
        return QDir(memoryDirectory()).filePath(QStringLiteral("user_prefs.json"));
    }
    return {};
}

QString AgentMemoryStore::toolUsageFilePath() {
    return QDir(memoryDirectory()).filePath(QStringLiteral("tool_usage.json"));
}

QList<AgentMemoryEntry> AgentMemoryStore::loadEntries(const QString& path) {
    QList<AgentMemoryEntry> entries;
    if (path.isEmpty())
        return entries;
    const QJsonObject root = readJsonFile(path);
    for (const QJsonValue& item : root.value(QStringLiteral("entries")).toArray()) {
        if (item.isObject())
            entries.append(AgentMemoryEntry::fromJson(item.toObject()));
    }
    return entries;
}

bool AgentMemoryStore::saveEntries(const QString& path, const QList<AgentMemoryEntry>& entries) {
    if (path.isEmpty())
        return false;
    QJsonArray items;
    for (const AgentMemoryEntry& entry : entries)
        items.append(entry.toJson());
    return writeJsonFile(path, QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("entries"), items}});
}

QList<AgentMemoryEntry> AgentMemoryStore::collectEntries(const Project* project,
                                                         std::optional<MemoryScope> scopeFilter) {
    QList<AgentMemoryEntry> entries;
    const QList<MemoryScope> scopes{MemoryScope::Project, MemoryScope::Domain, MemoryScope::User};
    for (MemoryScope scope : scopes) {
        if (scopeFilter.has_value() && scope != scopeFilter.value())
            continue;
        const QString path = memoryFilePathFor(project, scope);
        if (path.isEmpty())
            continue; // Project 作用域缺工程上下文时干净跳过
        for (const AgentMemoryEntry& entry : loadEntries(path))
            entries.append(entry);
    }
    return entries;
}

bool AgentMemoryStore::upsertEntry(const Project* project, AgentMemoryEntry entry, QString* outId) {
    const QString path = memoryFilePathFor(project, entry.scope);
    if (path.isEmpty())
        return false;

    QMutexLocker locker(&s_mutex);

    // 归一化：rule 去空白且非空、限长；rationale 限长；conflictKey trimmed+lowercase
    entry.rule = entry.rule.trimmed();
    if (entry.rule.isEmpty())
        return false;
    if (entry.rule.size() > 1000)
        entry.rule = entry.rule.left(1000);
    if (entry.rationale.size() > 1000)
        entry.rationale = entry.rationale.left(1000);
    entry.conflictKey = entry.conflictKey.trimmed().toLower();

    const QString now = nowIsoUtc();
    const bool explicitSource = entry.source.compare(QStringLiteral("explicit"), Qt::CaseInsensitive) == 0;
    QList<AgentMemoryEntry> entries = loadEntries(path);

    // 按 ID 直接编辑：仅更新可变字段，不走冲突/晋升逻辑
    if (!entry.id.isEmpty()) {
        for (int i = 0; i < entries.size(); ++i) {
            if (entries[i].id != entry.id)
                continue;
            entries[i].rule = entry.rule;
            entries[i].rationale = entry.rationale;
            entries[i].status = entry.status;
            entries[i].plugins = entry.plugins;
            entries[i].tools = entry.tools;
            entries[i].keywords = entry.keywords;
            entries[i].conflictKey = entry.conflictKey;
            entries[i].updatedAt = now;
            if (entries[i].createdAt.isEmpty())
                entries[i].createdAt = now;
            if (!saveEntries(path, entries))
                return false;
            if (outId)
                *outId = entries[i].id;
            return true;
        }
    }

    if (entry.id.isEmpty())
        entry.id = QStringLiteral("mem_") + QUuid::createUuid().toString(QUuid::Id128).left(12);

    // 同作用域文件内的冲突/晋升逻辑：检查 Candidate/Active/Pinned（Pinned 仅 explicit 来源可取代）
    if (!entry.conflictKey.isEmpty()) {
        int matchIndex = -1;
        for (int i = 0; i < entries.size(); ++i) {
            const AgentMemoryEntry& other = entries[i];
            if (other.conflictKey != entry.conflictKey)
                continue;
            if (other.status == MemoryStatus::Superseded || other.status == MemoryStatus::Disabled)
                continue;
            // 优先命中 Pinned 条目以防被非 explicit 新条目绕过保护
            if (matchIndex < 0 || other.status == MemoryStatus::Pinned) {
                matchIndex = i;
                if (other.status == MemoryStatus::Pinned)
                    break;
            }
        }
        if (matchIndex >= 0) {
            AgentMemoryEntry& existing = entries[matchIndex];
            const bool sameRule = existing.rule.simplified().compare(entry.rule.simplified(), Qt::CaseInsensitive) == 0;
            if (sameRule) {
                // 同规则重复证据：累积计数、合并触发器，候选满 2 次证据自动晋升
                existing.evidenceCount += qMax(1, entry.evidenceCount);
                mergeUniqueStrings(existing.plugins, entry.plugins);
                mergeUniqueStrings(existing.tools, entry.tools);
                mergeUniqueStrings(existing.keywords, entry.keywords);
                existing.updatedAt = now;
                if (existing.status == MemoryStatus::Candidate && existing.evidenceCount >= 2)
                    existing.status = MemoryStatus::Active;
                if (entry.status == MemoryStatus::Pinned)
                    existing.status = MemoryStatus::Pinned;
                if (!saveEntries(path, entries))
                    return false;
                if (outId)
                    *outId = existing.id;
                return true;
            }
            if (existing.status == MemoryStatus::Pinned && !explicitSource) {
                // 绝不取代 Pinned 规则：新条目降级为 Candidate 并存
                entry.status = MemoryStatus::Candidate;
            } else {
                existing.status = MemoryStatus::Superseded;
                existing.supersededBy = entry.id;
                existing.updatedAt = now;
            }
        }
    }

    // 追加新条目
    if (entry.createdAt.isEmpty())
        entry.createdAt = now;
    entry.updatedAt = now;
    entries.append(entry);
    if (!saveEntries(path, entries))
        return false;
    if (outId)
        *outId = entry.id;
    return true;
}

QList<AgentMemoryEntry> AgentMemoryStore::listEntries(const Project* project, std::optional<MemoryScope> scopeFilter,
                                                      bool includeInactive) {
    QMutexLocker locker(&s_mutex);
    const QList<AgentMemoryEntry> entries = collectEntries(project, scopeFilter);
    if (includeInactive)
        return entries;
    QList<AgentMemoryEntry> active;
    for (const AgentMemoryEntry& entry : entries) {
        if (entry.status != MemoryStatus::Superseded && entry.status != MemoryStatus::Disabled)
            active.append(entry);
    }
    return active;
}

QList<AgentMemoryEntry> AgentMemoryStore::searchEntriesLocked(const Project* project, const QString& query,
                                                              const QStringList& activePlugins, int limit,
                                                              std::optional<MemoryScope> scopeFilter) {
    QList<AgentMemoryEntry> result;
    if (limit <= 0)
        return result;

    // 排除 Superseded / Disabled
    QList<AgentMemoryEntry> visible;
    for (const AgentMemoryEntry& entry : collectEntries(project, scopeFilter)) {
        if (entry.status != MemoryStatus::Superseded && entry.status != MemoryStatus::Disabled)
            visible.append(entry);
    }

    const QString trimmedQuery = query.trimmed();
    const bool hasQuery = !trimmedQuery.isEmpty();
    QStringList pluginTriggers;
    for (const QString& plugin : activePlugins) {
        const QString trimmed = plugin.trimmed();
        if (!trimmed.isEmpty())
            pluginTriggers.append(trimmed);
    }

    if (!hasQuery && pluginTriggers.isEmpty()) {
        // 无检索信号：按状态 > 证据数 > 更新时间返回头部 Pinned/Active 条目
        QList<AgentMemoryEntry> top;
        for (const AgentMemoryEntry& entry : visible) {
            if (entry.status == MemoryStatus::Pinned || entry.status == MemoryStatus::Active)
                top.append(entry);
        }
        std::stable_sort(top.begin(), top.end(), [](const AgentMemoryEntry& a, const AgentMemoryEntry& b) {
            const int rankA = a.status == MemoryStatus::Pinned ? 0 : 1;
            const int rankB = b.status == MemoryStatus::Pinned ? 0 : 1;
            if (rankA != rankB)
                return rankA < rankB;
            if (a.evidenceCount != b.evidenceCount)
                return a.evidenceCount > b.evidenceCount;
            if (a.updatedAt != b.updatedAt)
                return a.updatedAt > b.updatedAt; // ISO-8601 字符串可按字典序比较
            return a.id < b.id;
        });
        for (const AgentMemoryEntry& entry : top.mid(0, limit))
            result.append(entry);
        return result;
    }

    const QStringList rawQueryTokens = tokenizeMemoryText(trimmedQuery);
    const QSet<QString> queryTokens(rawQueryTokens.begin(), rawQueryTokens.end());

    QList<ScoredMemory> scored;
    for (const AgentMemoryEntry& entry : visible) {
        double contentScore = 0.0;
        if (hasQuery) {
            const QString haystack =
                (entry.rule + QLatin1Char(' ') + entry.rationale + QLatin1Char(' ') +
                 entry.keywords.join(QLatin1Char(' ')) + QLatin1Char(' ') + entry.plugins.join(QLatin1Char(' ')) +
                 QLatin1Char(' ') + entry.tools.join(QLatin1Char(' ')) + QLatin1Char(' ') + entry.conflictKey)
                    .toLower();
            const QStringList haystackTokens = tokenizeMemoryText(haystack);
            const QSet<QString> entryTokens(haystackTokens.begin(), haystackTokens.end());
            for (const QString& token : queryTokens) {
                if (entryTokens.contains(token))
                    contentScore += 1.0;
            }
        }
        for (const QString& trigger : pluginTriggers) {
            for (const QString& plugin : entry.plugins) {
                if (plugin.compare(trigger, Qt::CaseInsensitive) == 0) {
                    contentScore += 2.0;
                    break;
                }
            }
        }
        if (contentScore <= 0.0)
            continue; // 无词法/插件命中，不参与排序

        double score = contentScore;
        switch (entry.status) {
        case MemoryStatus::Pinned:
            score += 3.0;
            break;
        case MemoryStatus::Active:
            score += 1.5;
            break;
        case MemoryStatus::Candidate:
            score += 0.5;
            break;
        default:
            break; // Superseded/Disabled 已排除
        }
        if (project && entry.scope == MemoryScope::Project)
            score += 1.0; // Project 作用域亲和（有工程上下文时偏好工程内记忆）

        ScoredMemory item;
        item.entry = entry;
        item.score = score;
        scored.append(item);
    }

    std::stable_sort(scored.begin(), scored.end(), [](const ScoredMemory& a, const ScoredMemory& b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.entry.evidenceCount != b.entry.evidenceCount)
            return a.entry.evidenceCount > b.entry.evidenceCount;
        if (a.entry.updatedAt != b.entry.updatedAt)
            return a.entry.updatedAt > b.entry.updatedAt;
        return a.entry.id < b.entry.id;
    });
    for (const ScoredMemory& item : scored.mid(0, limit))
        result.append(item.entry);
    return result;
}

QList<AgentMemoryEntry> AgentMemoryStore::searchEntries(const Project* project, const QString& query,
                                                        const QStringList& activePlugins, int limit,
                                                        std::optional<MemoryScope> scopeFilter) {
    QMutexLocker locker(&s_mutex);
    return searchEntriesLocked(project, query, activePlugins, limit, scopeFilter);
}

QString AgentMemoryStore::recallForContext(const Project* project, const QString& recentQuery,
                                           const QStringList& activePlugins, int maxEntries, int maxChars) {
    if (maxEntries <= 0 || maxChars <= 0)
        return {};

    QMutexLocker locker(&s_mutex);
    const QList<AgentMemoryEntry> hits =
        searchEntriesLocked(project, recentQuery, activePlugins, maxEntries, std::nullopt);
    if (hits.isEmpty())
        return {};

    // 累加召回统计：按作用域文件分组，一次读改写
    const QString now = nowIsoUtc();
    QHash<QString, QStringList> idsByPath;
    for (const AgentMemoryEntry& hit : hits) {
        const QString path = memoryFilePathFor(project, hit.scope);
        if (path.isEmpty())
            continue;
        idsByPath[path].append(hit.id);
    }
    for (auto it = idsByPath.constBegin(); it != idsByPath.constEnd(); ++it) {
        QList<AgentMemoryEntry> entries = loadEntries(it.key());
        for (const QString& id : it.value()) {
            for (AgentMemoryEntry& entry : entries) {
                if (entry.id == id) {
                    entry.hitCount += 1;
                    entry.lastHitAt = now;
                    break;
                }
            }
        }
        saveEntries(it.key(), entries);
    }

    // 紧凑 bullet 列表，在 maxChars 内干净截断
    QString output;
    for (const AgentMemoryEntry& hit : hits) {
        const QString header =
            QStringLiteral("- [%1/%2/%3 id=%4]")
                .arg(scopeToString(hit.scope), kindToString(hit.kind), statusToString(hit.status), hit.id);
        QString line = header + QLatin1Char(' ') + hit.rule.simplified();
        if (!output.isEmpty()) {
            if (static_cast<int>(output.size()) + 1 + static_cast<int>(line.size()) > maxChars)
                break;
            output += QLatin1Char('\n');
        } else if (static_cast<int>(line.size()) > maxChars) {
            const int budget = maxChars - static_cast<int>(header.size()) - 3;
            if (budget <= 0)
                return {};
            line = header + QLatin1Char(' ') + hit.rule.simplified().left(budget) + QStringLiteral("...");
        }
        output += line;
    }
    return output;
}

bool AgentMemoryStore::setEntryStatus(const Project* project, const QString& id, MemoryStatus status,
                                      std::optional<MemoryScope> scopeHint) {
    if (id.isEmpty())
        return false;
    QMutexLocker locker(&s_mutex);
    QList<MemoryScope> scopes;
    if (scopeHint.has_value())
        scopes.append(*scopeHint);
    else
        scopes = {MemoryScope::Project, MemoryScope::Domain, MemoryScope::User};
    const QString now = nowIsoUtc();
    for (MemoryScope scope : scopes) {
        const QString path = memoryFilePathFor(project, scope);
        if (path.isEmpty())
            continue;
        QList<AgentMemoryEntry> entries = loadEntries(path);
        for (AgentMemoryEntry& entry : entries) {
            if (entry.id != id)
                continue;
            entry.status = status;
            entry.updatedAt = now;
            return saveEntries(path, entries);
        }
    }
    return false;
}

bool AgentMemoryStore::removeEntry(const Project* project, const QString& id, std::optional<MemoryScope> scopeHint) {
    if (id.isEmpty())
        return false;
    QMutexLocker locker(&s_mutex);
    QList<MemoryScope> scopes;
    if (scopeHint.has_value())
        scopes.append(*scopeHint);
    else
        scopes = {MemoryScope::Project, MemoryScope::Domain, MemoryScope::User};
    for (MemoryScope scope : scopes) {
        const QString path = memoryFilePathFor(project, scope);
        if (path.isEmpty())
            continue;
        QList<AgentMemoryEntry> entries = loadEntries(path);
        for (int i = 0; i < entries.size(); ++i) {
            if (entries[i].id != id)
                continue;
            entries.removeAt(i);
            return saveEntries(path, entries);
        }
    }
    return false;
}

int AgentMemoryStore::pruneStaleCandidates(const Project* project, int maxAgeDays) {
    QMutexLocker locker(&s_mutex);
    if (maxAgeDays < 0)
        maxAgeDays = 0;
    const QDateTime cutoff = QDateTime::currentDateTimeUtc().addDays(-maxAgeDays);
    int removed = 0;
    for (MemoryScope scope : {MemoryScope::Project, MemoryScope::Domain, MemoryScope::User}) {
        const QString path = memoryFilePathFor(project, scope);
        if (path.isEmpty())
            continue;
        QList<AgentMemoryEntry> entries = loadEntries(path);
        QList<AgentMemoryEntry> kept;
        for (const AgentMemoryEntry& entry : entries) {
            const QDateTime created = QDateTime::fromString(entry.createdAt, Qt::ISODate);
            const bool stale = entry.status == MemoryStatus::Candidate && created.isValid() && created < cutoff;
            if (stale) {
                removed += 1;
                continue;
            }
            kept.append(entry);
        }
        if (kept.size() != entries.size())
            saveEntries(path, kept);
    }
    return removed;
}

void AgentMemoryStore::recordAgentParamEdit(const Project* project, const QString& instanceId, const QString& pluginId,
                                            const QJsonObject& patchedParams, qint64 nowMs) {
    const QString projectKey = AgentSessionStore::projectKeyFor(project);
    if (projectKey.isEmpty() || instanceId.isEmpty())
        return;
    const qint64 timestampMs = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    QMutexLocker locker(&s_mutex);
    QHash<QString, AgentEditRecord>& byInstance = s_agentEdits[projectKey][instanceId];
    for (auto it = patchedParams.constBegin(); it != patchedParams.constEnd(); ++it) {
        AgentEditRecord record;
        record.pluginId = pluginId;
        record.value = it.value();
        record.timestampMs = timestampMs;
        byInstance[it.key()] = record;
    }
}

void AgentMemoryStore::observeUserParamEdit(const Project* project, const QString& instanceId, const QString& pluginId,
                                            const QJsonObject& oldParams, const QJsonObject& newParams, qint64 nowMs) {
    const QString projectKey = AgentSessionStore::projectKeyFor(project);
    if (projectKey.isEmpty() || instanceId.isEmpty())
        return;
    const qint64 timestampMs = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();

    QSet<QString> candidateKeys;
    for (auto it = oldParams.constBegin(); it != oldParams.constEnd(); ++it)
        candidateKeys.insert(it.key());
    for (auto it = newParams.constBegin(); it != newParams.constEnd(); ++it)
        candidateKeys.insert(it.key());

    QMutexLocker locker(&s_mutex);
    QHash<QString, PendingUserEdit>& byInstance = s_pendingUserEdits[projectKey][instanceId];
    for (const QString& key : candidateKeys) {
        const QJsonValue oldValue = oldParams.value(key);
        const QJsonValue newValue = newParams.value(key);
        if (oldValue == newValue)
            continue; // 无变化不缓冲
        PendingUserEdit pending;
        pending.pluginId = pluginId;
        pending.oldValue = oldValue;
        pending.newValue = newValue;
        pending.timestampMs = timestampMs;
        byInstance[key] = pending; // 后写覆盖先写（未验证的滑杆拖动被后续编辑过滤）
    }
}

int AgentMemoryStore::onFlowVerified(const Project* project, qint64 nowMs, qint64 overrideWindowMs) {
    const QString projectKey = AgentSessionStore::projectKeyFor(project);
    if (projectKey.isEmpty())
        return 0;
    const qint64 timestampMs = nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
    const qint64 windowMs = overrideWindowMs > 0 ? overrideWindowMs : 0;

    struct CorrectionSpec {
        QString instanceId;
        QString pluginId;
        QString paramKey;
        QString agentText;
        QString userText;
    };
    QList<CorrectionSpec> specs;

    {
        QMutexLocker locker(&s_mutex);
        auto pendingIt = s_pendingUserEdits.find(projectKey);
        if (pendingIt == s_pendingUserEdits.end())
            return 0;
        const QHash<QString, QHash<QString, PendingUserEdit>> pendingByInstance = pendingIt.value();
        s_pendingUserEdits.erase(pendingIt); // 排空：待验证观察随本次验证消费

        // 清理窗口期外的 Agent 编辑记录，防止进程内状态无限增长
        QHash<QString, QHash<QString, AgentEditRecord>> agentByInstance;
        auto agentIt = s_agentEdits.find(projectKey);
        if (agentIt != s_agentEdits.end()) {
            agentByInstance = agentIt.value();
            const qint64 oldestValid = timestampMs - windowMs;
            for (auto instIt = agentByInstance.begin(); instIt != agentByInstance.end();) {
                for (auto keyIt = instIt.value().begin(); keyIt != instIt.value().end();) {
                    if (keyIt.value().timestampMs < oldestValid)
                        keyIt = instIt.value().erase(keyIt);
                    else
                        ++keyIt;
                }
                if (instIt.value().isEmpty())
                    instIt = agentByInstance.erase(instIt);
                else
                    ++instIt;
            }
            s_agentEdits[projectKey] = agentByInstance;
        }

        for (auto instIt = pendingByInstance.constBegin(); instIt != pendingByInstance.constEnd(); ++instIt) {
            const auto agentInstIt = agentByInstance.constFind(instIt.key());
            if (agentInstIt == agentByInstance.constEnd())
                continue;
            for (auto paramIt = instIt.value().constBegin(); paramIt != instIt.value().constEnd(); ++paramIt) {
                const PendingUserEdit& pending = paramIt.value();
                const auto agentKeyIt = agentInstIt->constFind(paramIt.key());
                if (agentKeyIt == agentInstIt->constEnd())
                    continue;
                const AgentEditRecord& agentEdit = agentKeyIt.value();
                if (agentEdit.timestampMs < timestampMs - windowMs)
                    continue; // Agent 编辑不在覆盖窗口内
                if (agentEdit.value == pending.newValue)
                    continue; // 用户保留了 Agent 值，不构成覆盖

                QString pluginId = agentEdit.pluginId.isEmpty() ? pending.pluginId : agentEdit.pluginId;
                if (pluginId.isEmpty() && project) {
                    if (const std::optional<ModuleInstance> module = project->moduleById(instIt.key()))
                        pluginId = module->moduleId;
                }
                CorrectionSpec spec;
                spec.instanceId = instIt.key();
                spec.pluginId = pluginId;
                spec.paramKey = paramIt.key();
                spec.agentText = truncateText(jsonValueToText(agentEdit.value), 80);
                spec.userText = truncateText(jsonValueToText(pending.newValue), 80);
                specs.append(spec);
            }
        }
    }

    // 锁外落盘纠正记忆（upsertEntry 内部自行加锁，避免递归锁死锁）
    int created = 0;
    for (const CorrectionSpec& spec : specs) {
        AgentMemoryEntry entry;
        entry.scope = MemoryScope::Project;
        entry.kind = MemoryKind::Correction;
        entry.status = MemoryStatus::Candidate;
        entry.source = QStringLiteral("post_edit_override");
        entry.conflictKey = spec.pluginId + QLatin1Char(':') + spec.paramKey;
        if (!spec.pluginId.isEmpty())
            entry.plugins.append(spec.pluginId);
        entry.tools.append(QStringLiteral("set_module_params"));
        entry.tools.append(QStringLiteral("tune_node_with_rollback"));
        entry.rule =
            QStringLiteral("在实例 %1 上，参数 %2 应设为 %3").arg(spec.instanceId, spec.paramKey, spec.userText);
        entry.rationale = QStringLiteral("Agent set %1 to %2; user corrected to %1=%3 (post-edit override)")
                              .arg(spec.paramKey, spec.agentText, spec.userText);
        QString entryId;
        if (upsertEntry(project, entry, &entryId))
            created += 1;
    }
    return created;
}

void AgentMemoryStore::clearPendingObservations(const Project* project) {
    QMutexLocker locker(&s_mutex);
    if (!project) {
        s_agentEdits.clear();
        s_pendingUserEdits.clear();
        s_memGlobalToolCounts.clear();
        s_memProjectToolCounts.clear();
        s_memToolCategories.clear();
        return;
    }
    const QString projectKey = AgentSessionStore::projectKeyFor(project);
    if (projectKey.isEmpty())
        return;
    s_agentEdits.remove(projectKey);
    s_pendingUserEdits.remove(projectKey);
    s_memProjectToolCounts.remove(projectKey);
}

QString AgentMemoryStore::distillWorkflowRecipe(const Project* project, const QString& title, MemoryScope scope) {
    if (!project)
        return {};
    const QString recipeTitle = title.trimmed().isEmpty() ? QStringLiteral("未命名流程") : title.trimmed();
    const QString projectName =
        project->name().trimmed().isEmpty() ? QStringLiteral("未命名工程") : project->name().trimmed();

    QStringList moduleSequence;
    for (const ModuleInstance& module : project->modules()) {
        const QString pluginId = module.moduleId.isEmpty() ? module.name : module.moduleId;
        if (!pluginId.isEmpty())
            moduleSequence.append(pluginId);
    }
    if (moduleSequence.size() > 24)
        moduleSequence = moduleSequence.mid(0, 24);

    QStringList connectionTexts;
    for (const ModuleConnection& conn : project->connections()) {
        QString from = conn.fromModuleId;
        QString to = conn.toModuleId;
        if (!conn.fromPort.isEmpty())
            from += QLatin1Char('.') + conn.fromPort;
        if (!conn.toPort.isEmpty())
            to += QLatin1Char('.') + conn.toPort;
        connectionTexts.append(from + QStringLiteral(" -> ") + to);
    }
    if (connectionTexts.size() > 24)
        connectionTexts = connectionTexts.mid(0, 24);

    AgentMemoryEntry entry;
    entry.scope = scope;
    entry.kind = MemoryKind::WorkflowRecipe;
    entry.status = MemoryStatus::Active;
    entry.source = QStringLiteral("workflow_distill");
    entry.conflictKey = QStringLiteral("workflow:") + recipeTitle.simplified().toLower();
    mergeUniqueStrings(entry.plugins, moduleSequence);
    entry.tools = QStringList{QStringLiteral("add_module"), QStringLiteral("connect_modules")};
    const QString sequenceText =
        moduleSequence.isEmpty() ? QStringLiteral("（无）") : moduleSequence.join(QStringLiteral(" -> "));
    const QString connectionSummary =
        connectionTexts.isEmpty() ? QStringLiteral("（无）") : connectionTexts.join(QStringLiteral("; "));
    entry.rule = truncateText(QStringLiteral("流程配方「%1」（%2）：模块顺序 %3；关键连接 %4；视口布局 %5。")
                                  .arg(recipeTitle, projectName, sequenceText, connectionSummary,
                                       viewportPresetName(project->viewportLayout())),
                              900);

    QString entryId;
    return upsertEntry(project, entry, &entryId) ? entryId : QString();
}

QJsonObject AgentMemoryStore::readToolUsageRoot() {
    QJsonObject root = readJsonFile(toolUsageFilePath());
    if (!root.contains(QStringLiteral("counts")))
        root.insert(QStringLiteral("counts"), QJsonObject());
    return root;
}

void AgentMemoryStore::recordToolUsage(const Project* project, const QString& toolName, const QString& category,
                                       bool persistToDisk) {
    const QString name = toolName.trimmed();
    if (name.isEmpty())
        return;
    const QString projectKey = AgentSessionStore::projectKeyFor(project);
    const QString trimmedCategory = category.trimmed();

    QMutexLocker locker(&s_mutex);
    if (!persistToDisk) {
        s_memGlobalToolCounts[name] += 1;
        if (!projectKey.isEmpty())
            s_memProjectToolCounts[projectKey][name] += 1;
        if (!trimmedCategory.isEmpty())
            s_memToolCategories.insert(name, trimmedCategory);
        return;
    }

    QJsonObject root = readToolUsageRoot();

    QJsonObject counts = root.value(QStringLiteral("counts")).toObject();
    counts.insert(name, counts.value(name).toInt() + 1);
    root.insert(QStringLiteral("counts"), counts);

    if (!projectKey.isEmpty()) {
        QJsonObject projects = root.value(QStringLiteral("projects")).toObject();
        QJsonObject projectCounts = projects.value(projectKey).toObject();
        projectCounts.insert(name, projectCounts.value(name).toInt() + 1);
        projects.insert(projectKey, projectCounts);
        root.insert(QStringLiteral("projects"), projects);
    }

    if (!trimmedCategory.isEmpty()) {
        QJsonObject categories = root.value(QStringLiteral("categories")).toObject();
        categories.insert(name, trimmedCategory);
        root.insert(QStringLiteral("categories"), categories);
    }

    root.insert(QStringLiteral("version"), 1);
    writeJsonFile(toolUsageFilePath(), root);
}

void AgentMemoryStore::flushToolUsage() {
    QMutexLocker locker(&s_mutex);
    if (s_memGlobalToolCounts.isEmpty() && s_memProjectToolCounts.isEmpty())
        return;
    QJsonObject root = readToolUsageRoot();
    QJsonObject counts = root.value(QStringLiteral("counts")).toObject();
    for (auto it = s_memGlobalToolCounts.constBegin(); it != s_memGlobalToolCounts.constEnd(); ++it)
        counts.insert(it.key(), counts.value(it.key()).toInt() + it.value());
    root.insert(QStringLiteral("counts"), counts);

    QJsonObject projects = root.value(QStringLiteral("projects")).toObject();
    for (auto pIt = s_memProjectToolCounts.constBegin(); pIt != s_memProjectToolCounts.constEnd(); ++pIt) {
        QJsonObject projectCounts = projects.value(pIt.key()).toObject();
        for (auto it = pIt.value().constBegin(); it != pIt.value().constEnd(); ++it)
            projectCounts.insert(it.key(), projectCounts.value(it.key()).toInt() + it.value());
        projects.insert(pIt.key(), projectCounts);
    }
    root.insert(QStringLiteral("projects"), projects);

    QJsonObject categories = root.value(QStringLiteral("categories")).toObject();
    for (auto it = s_memToolCategories.constBegin(); it != s_memToolCategories.constEnd(); ++it)
        categories.insert(it.key(), it.value());
    root.insert(QStringLiteral("categories"), categories);

    root.insert(QStringLiteral("version"), 1);
    if (writeJsonFile(toolUsageFilePath(), root)) {
        s_memGlobalToolCounts.clear();
        s_memProjectToolCounts.clear();
    }
}

QHash<QString, int> AgentMemoryStore::toolUsageCountsLocked(const Project* project) {
    QHash<QString, int> counts;
    const QJsonObject root = readToolUsageRoot();
    QJsonObject source;
    if (project) {
        const QString projectKey = AgentSessionStore::projectKeyFor(project);
        source = root.value(QStringLiteral("projects")).toObject().value(projectKey).toObject();
        for (auto it = source.constBegin(); it != source.constEnd(); ++it)
            counts.insert(it.key(), it.value().toInt());
        const auto memIt = s_memProjectToolCounts.constFind(projectKey);
        if (memIt != s_memProjectToolCounts.constEnd()) {
            for (auto it = memIt.value().constBegin(); it != memIt.value().constEnd(); ++it)
                counts[it.key()] += it.value();
        }
    } else {
        source = root.value(QStringLiteral("counts")).toObject();
        for (auto it = source.constBegin(); it != source.constEnd(); ++it)
            counts.insert(it.key(), it.value().toInt());
        for (auto it = s_memGlobalToolCounts.constBegin(); it != s_memGlobalToolCounts.constEnd(); ++it)
            counts[it.key()] += it.value();
    }
    return counts;
}

QHash<QString, int> AgentMemoryStore::toolUsageCounts(const Project* project) {
    QMutexLocker locker(&s_mutex);
    return toolUsageCountsLocked(project);
}

QStringList AgentMemoryStore::topToolCategories(const Project* project, int maxCategories) {
    QStringList result;
    if (maxCategories <= 0)
        return result;

    QMutexLocker locker(&s_mutex);
    const QHash<QString, int> counts = toolUsageCountsLocked(project);
    const QJsonObject categories = readToolUsageRoot().value(QStringLiteral("categories")).toObject();

    QHash<QString, int> categoryTotals;
    for (auto it = counts.constBegin(); it != counts.constEnd(); ++it) {
        QString category = categories.value(it.key()).toString().trimmed();
        if (category.isEmpty())
            category = s_memToolCategories.value(it.key()).trimmed();
        if (category.isEmpty() || category.compare(QStringLiteral("core"), Qt::CaseInsensitive) == 0)
            continue;
        categoryTotals[category] += it.value();
    }

    QList<QPair<QString, int>> ranked;
    for (auto it = categoryTotals.constBegin(); it != categoryTotals.constEnd(); ++it)
        ranked.append(qMakePair(it.key(), it.value()));
    std::stable_sort(ranked.begin(), ranked.end(), [](const QPair<QString, int>& a, const QPair<QString, int>& b) {
        if (a.second != b.second)
            return a.second > b.second;
        return a.first < b.first; // 用量相同按类别名稳定排序
    });
    for (const QPair<QString, int>& item : ranked.mid(0, maxCategories))
        result.append(item.first);
    return result;
}

QString AgentMemoryStore::exportPlaybookToUserKnowledge(const Project* project, const QString& entryId,
                                                        const QString& knowledgeDir, QString* outError) {
    const QString id = entryId.trimmed();
    if (id.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("entryId 为空");
        return {};
    }
    if (knowledgeDir.trimmed().isEmpty()) {
        if (outError)
            *outError = QStringLiteral("knowledgeDir 为空");
        return {};
    }

    QMutexLocker locker(&s_mutex);

    // 跨 Project/Domain/User 作用域查找条目
    AgentMemoryEntry found;
    bool foundEntry = false;
    for (MemoryScope scope : {MemoryScope::Project, MemoryScope::Domain, MemoryScope::User}) {
        const QString path = memoryFilePathFor(project, scope);
        if (path.isEmpty())
            continue;
        for (const AgentMemoryEntry& entry : loadEntries(path)) {
            if (entry.id == id) {
                found = entry;
                foundEntry = true;
                break;
            }
        }
        if (foundEntry)
            break;
    }
    if (!foundEntry) {
        if (outError)
            *outError = QStringLiteral("未找到记忆条目: %1").arg(id);
        return {};
    }

    // 文件名白名单：仅保留 ASCII 字母数字，从源头消除路径穿越可能
    QString safeId;
    for (const QChar ch : id) {
        const bool alnum = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
                           (ch >= QLatin1Char('a') && ch <= QLatin1Char('z')) ||
                           (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'));
        if (alnum)
            safeId.append(ch);
    }
    if (safeId.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("entryId 清洗后为空: %1").arg(id);
        return {};
    }
    const QString fileName = QStringLiteral("playbook_") + safeId + QStringLiteral(".md");

    QDir dir(knowledgeDir.trimmed());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (outError)
            *outError = QStringLiteral("无法创建知识库目录: %1").arg(knowledgeDir);
        return {};
    }
    const QString baseCanonical = dir.canonicalPath();
    if (baseCanonical.isEmpty()) {
        if (outError)
            *outError = QStringLiteral("无法解析知识库目录: %1").arg(knowledgeDir);
        return {};
    }
    const QString targetPath = QDir(baseCanonical).filePath(fileName);
    // 双保险：规范化目标路径必须严格位于知识库目录内
    if (!targetPath.startsWith(baseCanonical + QDir::separator()) || targetPath.contains(QStringLiteral(".."))) {
        if (outError)
            *outError = QStringLiteral("Playbook 路径校验失败: %1").arg(targetPath);
        return {};
    }

    QSaveFile file(targetPath);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (outError)
            *outError = QStringLiteral("无法写入 playbook 文件: %1").arg(targetPath);
        return {};
    }
    const QByteArray bytes = buildPlaybookMarkdown(found).toUtf8();
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        if (outError)
            *outError = QStringLiteral("playbook 文件写入失败: %1").arg(targetPath);
        return {};
    }
    if (!file.commit()) {
        if (outError)
            *outError = QStringLiteral("playbook 文件提交失败: %1").arg(targetPath);
        return {};
    }
    return targetPath;
}

} // namespace DeepLux