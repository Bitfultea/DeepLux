#include "FlowRunner.h"

#include <QMutexLocker>

namespace DeepLux {

FlowRunner::FlowRunner(const QString& flowId, QObject* parent)
    : QObject(parent), m_flowId(flowId.isEmpty() ? QStringLiteral("main") : flowId),
      m_engine(RunEngine::createInstance(m_flowId)) {
    connect(
        m_engine.get(), &RunEngine::runFinished, this,
        [this](const RunResult& result) {
            const RunSnapshot snapshot = m_engine->buildRunSnapshot(result.runId);
            {
                QMutexLocker locker(&m_snapshotMutex);
                m_latestSnapshot = snapshot;
            }
            emit snapshotReady(m_flowId, snapshot);
            emit runFinished(m_flowId, result);
        },
        Qt::DirectConnection);
}

FlowRunner::~FlowRunner() {
    if (m_engine) {
        m_engine->stop();
        m_engine->clearModules();
    }
}

QString FlowRunner::flowId() const {
    return m_flowId;
}

bool FlowRunner::runOnce(QString* reason) {
    return m_engine && m_engine->runOnceChecked(reason);
}

bool FlowRunner::runOnceAsync(QString* acceptedRunId) {
    return m_engine && m_engine->runOnceAsync(acceptedRunId);
}

void FlowRunner::stop() {
    if (m_engine) {
        m_engine->stop();
    }
}

bool FlowRunner::isRunning() const {
    return m_engine && m_engine->isBusy();
}

RunSnapshot FlowRunner::latestSnapshot() const {
    QMutexLocker locker(&m_snapshotMutex);
    return m_latestSnapshot;
}

FlowScheduler::FlowScheduler(QObject* parent) : QObject(parent) {}

FlowScheduler::~FlowScheduler() {
    stopAll();
    qDeleteAll(m_runners);
    m_runners.clear();
}

FlowRunner* FlowScheduler::createRunner(const QString& flowId) {
    const QString normalizedId = flowId.isEmpty() ? QStringLiteral("main") : flowId;
    if (m_runners.contains(normalizedId)) {
        return m_runners.value(normalizedId);
    }
    auto* runner = new FlowRunner(normalizedId, this);
    m_runners.insert(normalizedId, runner);
    connect(runner, &FlowRunner::runFinished, this, &FlowScheduler::flowRunFinished);
    connect(runner, &FlowRunner::snapshotReady, this, &FlowScheduler::flowSnapshotReady);
    return runner;
}

FlowRunner* FlowScheduler::runner(const QString& flowId) const {
    return m_runners.value(flowId, nullptr);
}

bool FlowScheduler::removeRunner(const QString& flowId) {
    FlowRunner* r = m_runners.take(flowId);
    if (!r) {
        return false;
    }
    r->stop();
    delete r;
    return true;
}

QStringList FlowScheduler::flowIds() const {
    return m_runners.keys();
}

bool FlowScheduler::runFlow(const QString& flowId, QString* reason) {
    FlowRunner* r = m_runners.value(flowId, nullptr);
    if (!r) {
        if (reason) {
            *reason = QStringLiteral("flow_not_found");
        }
        return false;
    }
    return r->runOnce(reason);
}

QStringList FlowScheduler::runAllFlowsAsync() {
    QStringList started;
    for (auto it = m_runners.constBegin(); it != m_runners.constEnd(); ++it) {
        if (it.value() && it.value()->runOnceAsync()) {
            started.append(it.key());
        }
    }
    return started;
}

void FlowScheduler::stopAll() {
    for (FlowRunner* r : m_runners) {
        if (r) {
            r->stop();
        }
    }
}

QMap<QString, RunSnapshot> FlowScheduler::latestSnapshots() const {
    QMap<QString, RunSnapshot> result;
    for (auto it = m_runners.constBegin(); it != m_runners.constEnd(); ++it) {
        if (it.value()) {
            result.insert(it.key(), it.value()->latestSnapshot());
        }
    }
    return result;
}

} // namespace DeepLux
