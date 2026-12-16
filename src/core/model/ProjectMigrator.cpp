#include "ProjectMigrator.h"

#include "core/manager/PluginManager.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <atomic>

namespace DeepLux {

namespace {
#ifdef DEEPLUX_ENABLE_TEST_HOOKS
std::atomic<qint64> g_failNextProjectBackupAfterBytes{-1};
#endif
} // namespace

QPair<QString, QString> ProjectMigrator::defaultPortLookup(const QString& moduleId) {
    const PluginInfo info = PluginManager::instance().pluginInfo(moduleId);
    QString outPort = QStringLiteral("image");
    QString inPort = QStringLiteral("image");
    if (!info.outputPorts.isEmpty())
        outPort = info.outputPorts.first().id;
    if (!info.inputPorts.isEmpty())
        inPort = info.inputPorts.first().id;
    return {outPort, inPort};
}

int ProjectMigrator::ensureCropRegionSpecs(Project& project) {
    int updatedModules = 0;
    for (const ModuleInstance& inst : project.modules()) {
        const bool isCrop =
            inst.moduleId.compare(QStringLiteral("CropImage"), Qt::CaseInsensitive) == 0 ||
            inst.moduleId.compare(QStringLiteral("com.deeplux.plugin.cropimage"), Qt::CaseInsensitive) == 0;
        if (!isCrop) {
            continue;
        }
        const QJsonArray rects = inst.params.value(QStringLiteral("rectangles")).toArray();
        if (rects.isEmpty()) {
            continue;
        }
        const QJsonArray existingSpecs = inst.params.value(QStringLiteral("regionSpecs")).toArray();
        QJsonArray normalizedSpecs;
        QSet<QString> usedIds;
        bool changed = (existingSpecs.size() != rects.size());
        for (int i = 0; i < rects.size(); ++i) {
            QJsonObject entry;
            QString id;
            QString label;
            if (i < existingSpecs.size() && existingSpecs.at(i).isObject()) {
                entry = existingSpecs.at(i).toObject();
                id = entry.value(QStringLiteral("id")).toString().trimmed();
                label = entry.value(QStringLiteral("label")).toString().trimmed();
            }
            if (id.isEmpty() || usedIds.contains(id)) {
                int suffix = i;
                do {
                    id = QStringLiteral("rect_%1").arg(suffix++);
                } while (usedIds.contains(id));
                changed = true;
            }
            usedIds.insert(id);
            if (label.isEmpty()) {
                label = QStringLiteral("区域 %1").arg(i + 1);
                changed = true;
            }
            entry.insert(QStringLiteral("id"), id);
            entry.insert(QStringLiteral("label"), label);
            normalizedSpecs.append(entry);
        }
        if (changed) {
            QJsonObject params = inst.params;
            params.insert(QStringLiteral("regionSpecs"), normalizedSpecs);
            project.setModuleParam(inst.id, QStringLiteral("regionSpecs"), normalizedSpecs,
                                   Project::ParameterChangeSource::Unknown);
            ++updatedModules;
        }
    }
    return updatedModules;
}

MigrationReport ProjectMigrator::migrate(Project& project, const PortLookup& lookup) {
    MigrationReport report;
    const QString originalVersion = project.formatVersion();

    // 3.0 工程已经持久化稳定端口，重复打开不应改写流程、时间戳或脏状态。
    if (originalVersion == QStringLiteral("3.0")) {
        report.succeeded << QStringLiteral("工程已为 3.0，无需迁移");
        return report;
    }

    const int upgradedCrops = ensureCropRegionSpecs(project);
    if (upgradedCrops > 0) {
        report.autoFixed << QStringLiteral("为 %1 个图像裁剪模块补充稳定区域标识 regionSpecs").arg(upgradedCrops);
    }

    // 1. 所有节点放入 main 流程
    ProjectFlow main;
    main.id = QStringLiteral("main");
    main.name = QStringLiteral("主流程");
    for (const ModuleInstance& m : project.modules())
        main.nodeIds.append(m.id);
    QList<ProjectFlow> flows;
    flows.append(main);
    project.setFlows(flows);
    project.setFormatVersion(QStringLiteral("3.0"));

    // 建立 moduleId 索引
    auto moduleTypeOf = [&](const QString& id) {
        for (const ModuleInstance& m : project.modules())
            if (m.id == id)
                return m.moduleId;
        return QString();
    };

    // 2. 连接端口映射
    QList<ModuleConnection> conns = project.connections();
    for (ModuleConnection& conn : conns) {
        const QString fromType = moduleTypeOf(conn.fromModuleId);
        const QString toType = moduleTypeOf(conn.toModuleId);
        const auto fromPorts = lookup(fromType);
        const auto toPorts = lookup(toType);

        // 下游若声明必需命名输入（非 image）而上游未声明对应输出，视为歧义，禁止猜测
        const PluginInfo downInfo = PluginManager::instance().pluginInfo(toType);
        bool ambiguous = false;
        for (const PortSpec& in : downInfo.inputPorts) {
            if (!in.required || in.id == QLatin1String("image"))
                continue;
            const PluginInfo upInfo = PluginManager::instance().pluginInfo(fromType);
            bool provided = false;
            for (const PortSpec& out : upInfo.outputPorts)
                if (out.id == in.id)
                    provided = true;
            if (!provided) {
                ambiguous = true;
                report.blockers << QStringLiteral("连接 %1->%2 的必需输入 %3 无法由上游确定（待修复）")
                                       .arg(conn.fromModuleId, conn.toModuleId, in.id);
            }
        }

        if (ambiguous) {
            conn.edgeType = QStringLiteral("pending");
            continue;
        }

        if (conn.fromPort.isEmpty() || conn.toPort.isEmpty()) {
            conn.fromPort = fromPorts.first;
            conn.toPort = toPorts.second;
            conn.edgeType = QStringLiteral("data");
            report.autoFixed << QStringLiteral("连接 %1->%2 端口映射为 %3->%4")
                                    .arg(conn.fromModuleId, conn.toModuleId, conn.fromPort, conn.toPort);
        } else {
            report.succeeded << QStringLiteral("连接 %1->%2 已具端口").arg(conn.fromModuleId, conn.toModuleId);
        }
    }
    // 写回带字符串端口的连接
    project.setConnections(conns);

    // 3. 迁移记录
    MigrationRecord rec;
    rec.originalVersion = originalVersion;
    rec.migratedAt = QDateTime::currentDateTime();
    rec.warnings = report.warnings + report.autoFixed + report.blockers;
    project.setMigration(rec);

    project.setModified(true);
    return report;
}

bool ProjectMigrator::saveWithBackup(Project& project, const QString& path) {
    QFileInfo targetInfo(path);
    if (targetInfo.exists() || targetInfo.isSymLink()) {
        QFile existing(path);
        if (!existing.open(QIODevice::ReadOnly))
            return false;
        const QByteArray originalBytes = existing.readAll();
        const bool readSucceeded = existing.error() == QFileDevice::NoError;
        existing.close();
        if (!readSucceeded)
            return false;

        const QJsonDocument doc = QJsonDocument::fromJson(originalBytes);
        const QString oldVersion = doc.object().value(QStringLiteral("version")).toString(QStringLiteral("2.0"));
        if (oldVersion != QStringLiteral("3.0")) {
            QSaveFile backup(path + QStringLiteral(".v2.bak"));
            backup.setDirectWriteFallback(false);
            if (!backup.open(QIODevice::WriteOnly))
                return false;
#ifdef DEEPLUX_ENABLE_TEST_HOOKS
            const qint64 failAfterBytes = g_failNextProjectBackupAfterBytes.exchange(-1, std::memory_order_acq_rel);
            if (failAfterBytes >= 0 && failAfterBytes < originalBytes.size()) {
                backup.write(originalBytes.constData(), failAfterBytes);
                backup.cancelWriting();
                return false;
            }
#endif
            if (backup.write(originalBytes) != originalBytes.size()) {
                backup.cancelWriting();
                return false;
            }
            if (!backup.commit())
                return false;
        }
    }
    return project.save(path);
}

#ifdef DEEPLUX_ENABLE_TEST_HOOKS
void ProjectMigrator::failNextBackupAfterBytesForTesting(qint64 bytes) {
    g_failNextProjectBackupAfterBytes.store(qMax<qint64>(0, bytes), std::memory_order_release);
}
#endif

} // namespace DeepLux
