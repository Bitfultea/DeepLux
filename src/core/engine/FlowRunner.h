#pragma once

#include "../platform/Platform.h"
#include "RunEngine.h"
#include "RunSnapshot.h"

#include <QMap>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <memory>

namespace DeepLux {

/**
 * @brief 可实例化的流程执行器（按 flowId / 工位 / 子流程彻底隔离状态）
 *
 * 每个 FlowRunner 独占一个 RunEngine 实例，支持独立构建拓扑、同步或异步运行、
 * 停止控制，并在每轮结束后产出绑定对应 flowId 的不可变 RunSnapshot。
 */
class DEEPLUX_API FlowRunner : public QObject {
    Q_OBJECT

public:
    explicit FlowRunner(const QString& flowId = QStringLiteral("main"), QObject* parent = nullptr);
    ~FlowRunner() override;

    QString flowId() const;
    RunEngine* engine() const {
        return m_engine.get();
    }

    bool runOnce(QString* reason = nullptr);
    bool runOnceAsync(QString* acceptedRunId = nullptr);
    void stop();
    bool isRunning() const;

    RunSnapshot latestSnapshot() const;

signals:
    void runFinished(const QString& flowId, const RunResult& result);
    void snapshotReady(const QString& flowId, const RunSnapshot& snapshot);

private:
    QString m_flowId;
    std::unique_ptr<RunEngine> m_engine;
    mutable QMutex m_snapshotMutex;
    RunSnapshot m_latestSnapshot;
};

/**
 * @brief 多工位/多流程调度器
 *
 * 维护 flowId -> FlowRunner 映射，协调多工位独立或并发执行并收集最新快照。
 */
class DEEPLUX_API FlowScheduler : public QObject {
    Q_OBJECT

public:
    explicit FlowScheduler(QObject* parent = nullptr);
    ~FlowScheduler() override;

    FlowRunner* createRunner(const QString& flowId);
    FlowRunner* runner(const QString& flowId) const;
    bool removeRunner(const QString& flowId);
    QStringList flowIds() const;

    bool runFlow(const QString& flowId, QString* reason = nullptr);
    QStringList runAllFlowsAsync();
    void stopAll();

    QMap<QString, RunSnapshot> latestSnapshots() const;

signals:
    void flowRunFinished(const QString& flowId, const RunResult& result);
    void flowSnapshotReady(const QString& flowId, const RunSnapshot& snapshot);

private:
    QMap<QString, FlowRunner*> m_runners;
};

} // namespace DeepLux
