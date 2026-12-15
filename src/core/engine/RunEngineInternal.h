#pragma once

#include "RunEngine.h"
#include "base/ModuleBase.h"
#include "common/Logger.h"
#include "manager/PluginManager.h"
#include "model/Project.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QSet>
#include <QThread>
#include <atomic>
#include <exception>

namespace DeepLux::RunEngineDetail {

/// T2.2：GUI 回投记录。状态机 Pending→Running→Finished，或 Pending→Cancelled。
/// 回调自持有该记录（QSharedPointer），与发起方的栈帧解耦。
struct GuiDispatchRecord {
    enum Phase { Pending = 0, Running = 1, Finished = 2, Cancelled = 3 };
    std::atomic<int> phase{Pending};
    ExecutionResult result;
    PortValueMap outputs;
    QSemaphore done;
};

#ifdef DEEPLUX_BUILD_TESTS
extern std::atomic<int> g_parallelPoolStartCountForTest;
void invokeBeforeFinalDisplayFrameHookForTest();
#endif

inline QString runtimeModuleName(ModuleBase* module) {
    if (!module) {
        return QString();
    }
    return module->instanceName().isEmpty() ? module->name() : module->instanceName();
}

inline void logWorkerExecutionThread(const QString& moduleName) {
#ifndef NDEBUG
    const quintptr threadId = reinterpret_cast<quintptr>(QThread::currentThreadId());
    Logger::instance().debug(
        QStringLiteral("worker_execution module=%1 thread_id=0x%2").arg(moduleName, QString::number(threadId, 16)),
        QStringLiteral("Run"));
#else
    Q_UNUSED(moduleName);
#endif
}

inline QString runtimePluginId(ModuleBase* module) {
    if (!module)
        return QString();
    const QVariant declaredPluginId = module->property("deeplux.pluginId");
    return declaredPluginId.isValid() ? declaredPluginId.toString() : module->moduleId();
}

inline bool authorizationRequiresFreshResume(const QJsonObject& authorization) {
    if (!authorization.value(QStringLiteral("fileOutputs")).toObject().isEmpty())
        return true;
    const QJsonObject folders = authorization.value(QStringLiteral("folders")).toObject();
    for (auto it = folders.begin(); it != folders.end(); ++it) {
        const QString operation = it.value().toObject().value(QStringLiteral("operation")).toString();
        if (operation == QLatin1String("Create") || operation == QLatin1String("Delete"))
            return true;
    }
    return false;
}

inline const PortSpec* findPort(const QList<PortSpec>& ports, const QString& id) {
    for (const PortSpec& port : ports) {
        if (port.id == id)
            return &port;
    }
    return nullptr;
}

inline bool portTypesCompatible(DataType outputType, DataType inputType) {
    return dataTypesCompatible(outputType, inputType);
}

// 统一捕获模块执行抛出的 C++ 异常，防止线程池/GUI 回投路径跳过完成信号导致死锁或 std::terminate。
inline ExecutionResult executeModuleSafe(ModuleBase* module, const PortValueMap& inputs, PortValueMap& outputs,
                                         ExecutionContext& context) {
    try {
        return module->execute(inputs, outputs, context);
    } catch (const std::exception& e) {
        return ExecutionResult::fail(ExecError::Processing,
                                     QStringLiteral("Module threw exception: %1").arg(QString::fromUtf8(e.what())),
                                     QStringLiteral("module_exception"));
    } catch (...) {
        return ExecutionResult::fail(ExecError::Processing, QStringLiteral("Module threw unknown exception"),
                                     QStringLiteral("module_exception"));
    }
}

// 后台执行（设计 §6.1）：未注册/测试模块默认 gui；已注册模块读 metadata 解析结果。
inline ExecutionAffinity affinityForModule(ModuleBase* module) {
    if (!module) {
        return ExecutionAffinity::Gui;
    }
    const PluginInfo info = PluginManager::instance().pluginInfo(module->moduleId());
    return info.executionAffinity;
}

inline QString connectionKey(const ModuleConnection& connection) {
    return connection.fromModuleId + QLatin1Char('\x1f') + connection.toModuleId + QLatin1Char('\x1f') +
           connection.fromPort + QLatin1Char('\x1f') + connection.toPort;
}

inline QByteArray projectDigest(const Project* project) {
    return project ? project->executionFingerprint() : QByteArray();
}

// 可旁路输出端口 = image 载体 + 同名且类型兼容的输入/输出端口对
inline QSet<QString> bypassableOutputPorts(const QList<PortSpec>& inPorts, const QList<PortSpec>& outPorts) {
    QSet<QString> r;
    r.insert(QStringLiteral("image"));
    for (const PortSpec& out : outPorts)
        for (const PortSpec& in : inPorts)
            if (in.id == out.id && portTypesCompatible(in.type, out.type))
                r.insert(out.id);
    return r;
}

// 检查模块是否存在声明了 requiredForExecution=true 且当前为空的交互输入参数。
// 若插件元数据未加载（例如测试直接构造 CropImagePlugin），回退检查其已知必填数组参数。
inline bool moduleNeedsUserInput(ModuleBase* module) {
    if (!module) {
        return false;
    }
    const QString rtId = runtimePluginId(module);
    const QString modId = module->moduleId();
    const QString cacheKey = rtId + QLatin1Char('\x1f') + modId;

    struct CacheState {
        QMutex mutex;
        int pluginCount = -1;
        QHash<QString, QStringList> requiredKeysByPlugin;
    };
    static CacheState cache;

    QStringList requiredKeys;
    const int currentPluginCount = PluginManager::instance().availableModules().size();
    {
        QMutexLocker locker(&cache.mutex);
        if (cache.pluginCount != currentPluginCount) {
            cache.requiredKeysByPlugin.clear();
            cache.pluginCount = currentPluginCount;
        }
        auto it = cache.requiredKeysByPlugin.constFind(cacheKey);
        if (it != cache.requiredKeysByPlugin.constEnd()) {
            requiredKeys = *it;
        } else {
            locker.unlock();
            PluginInfo info = PluginManager::instance().pluginInfo(rtId);
            QJsonObject uiParams = info.ui.value(QStringLiteral("parameters")).toObject();
            if (uiParams.isEmpty()) {
                info = PluginManager::instance().pluginInfo(modId);
                uiParams = info.ui.value(QStringLiteral("parameters")).toObject();
            }
            if (!uiParams.isEmpty()) {
                for (auto pit = uiParams.constBegin(); pit != uiParams.constEnd(); ++pit) {
                    const QJsonObject meta = pit.value().toObject();
                    if (meta.value(QStringLiteral("requiredForExecution")).toBool(false)) {
                        requiredKeys.append(pit.key());
                    }
                }
            } else if (modId == QLatin1String("com.deeplux.plugin.cropimage")) {
                requiredKeys.append(QStringLiteral("rectangles"));
            }
            locker.relock();
            if (cache.pluginCount == currentPluginCount) {
                cache.requiredKeysByPlugin.insert(cacheKey, requiredKeys);
            }
        }
    }

    if (requiredKeys.isEmpty()) {
        return false;
    }
    const QJsonObject current = module->currentParams();
    for (const QString& key : requiredKeys) {
        const QJsonValue value = current.value(key);
        if (value.isUndefined() || value.isNull()) {
            return true;
        }
        if (value.isArray() && value.toArray().isEmpty()) {
            return true;
        }
        if (value.isString() && value.toString().trimmed().isEmpty()) {
            return true;
        }
    }
    return false;
}

} // namespace DeepLux::RunEngineDetail
