#include "ImageRefreshCoalescer.h"

#include <QTimer>
#include <algorithm>

namespace DeepLux {

ImageRefreshCoalescer::ImageRefreshCoalescer(QObject* parent) : QObject(parent) {
    m_clock.start();
}

void ImageRefreshCoalescer::setRenderCallback(RenderCallback callback) {
    m_renderCallback = std::move(callback);
}

void ImageRefreshCoalescer::setExpectedIdentity(quint64 jobId, const QString& runId) {
    const bool jobChanged = (jobId != 0 && jobId != m_jobId);
    const bool runChanged = !runId.isEmpty() && runId != m_expectedRunId;
    if (jobChanged || runChanged) {
        // 新 job：丢弃旧 job 的待渲染帧，避免旧帧被渲染到新 job 画面上（设计 §7.3）。
        clearPending();
    }
    m_jobId = jobId;
    m_expectedRunId = runId;
}

void ImageRefreshCoalescer::clearExpectedIdentity() {
    // 保留 m_jobId 作为“最近 job”高水位（设计 §7.3 加固）：即使解除身份锁定，
    // 更旧 job 的迟到帧仍会被 accepts() 丢弃；新 job（jobId 更大）照常接管。
    m_expectedRunId.clear();
}

bool ImageRefreshCoalescer::accepts(const DisplayFrame& frame) const {
    if (frame.jobId == 0) {
        // 无 Service job 的同步运行（CLI/测试兼容路径）：不受 job 身份限制。
        return true;
    }
    if (m_jobId != 0 && frame.jobId < m_jobId) {
        return false; // 更旧 job 的迟到帧：无活动 job 时同样丢弃，避免污染当前画面
    }
    if (!m_expectedRunId.isEmpty() && frame.jobId == m_jobId && frame.runId != m_expectedRunId) {
        return false; // 同一 job 下身份不匹配的帧
    }
    return true;
}

void ImageRefreshCoalescer::schedule(const DisplayFrame& frame) {
    if (!accepts(frame)) {
        return;
    }
    if (frame.jobId != 0 && m_jobId != 0 && frame.jobId > m_jobId) {
        // 未显式锁定时也要保证“新 job 到来清空旧 pending”（设计 §7.2/§7.3）。
        clearPending();
        m_jobId = frame.jobId;
        if (!m_expectedRunId.isEmpty()) {
            m_expectedRunId.clear();
        }
    } else if (frame.jobId != 0 && m_jobId == 0) {
        m_jobId = frame.jobId;
    }

    Slot& slot = slotFor(frame.flowId, frame.viewportId);
    if (!slot.hasPending) {
        slot.pendingAtMs = m_clock.elapsed();
    }
    slot.pending = frame;
    slot.hasPending = true;
    scheduleSlot(slot);
}

void ImageRefreshCoalescer::scheduleSlot(Slot& slot) {
    const qint64 now = m_clock.elapsed();
    qint64 deadline = qMax(now, slot.pendingAtMs + qMax(0, slot.pending.delayMs));
    if (slot.lastRenderMs >= 0) {
        deadline = qMax(deadline, slot.lastRenderMs + ThrottleMs);
    }
    if (!slot.timer) {
        return;
    }
    slot.timer->start(static_cast<int>(qMax<qint64>(0, deadline - now)));
}

void ImageRefreshCoalescer::renderSlot(const QString& key) {
    auto it = m_slots.find(key);
    if (it == m_slots.end()) {
        return;
    }
    Slot& slot = it.value();
    if (!slot.hasPending) {
        return;
    }
    DisplayFrame frame = slot.pending;
    slot.pending = DisplayFrame();
    slot.hasPending = false;
    slot.lastRenderMs = m_clock.elapsed();
    if (m_renderCallback && accepts(frame)) {
        m_renderCallback(frame);
    }
}

void ImageRefreshCoalescer::forceFlush() {
    const QStringList keys = m_slots.keys();
    for (const QString& key : keys) {
        auto it = m_slots.find(key);
        if (it == m_slots.end()) {
            continue;
        }
        if (it.value().timer) {
            if (it.value().hasPending && it.value().pending.delayMs > 0) {
                scheduleSlot(it.value());
                continue;
            }
            it.value().timer->stop();
        }
        renderSlot(key);
    }
}

void ImageRefreshCoalescer::clearPending() {
    for (auto it = m_slots.begin(); it != m_slots.end(); ++it) {
        if (it.value().timer) {
            it.value().timer->stop();
        }
        it.value().pending = DisplayFrame();
        it.value().hasPending = false;
    }
}

QString ImageRefreshCoalescer::slotKey(const QString& flowId, const QString& viewportId) {
    const QString normFlow = flowId.isEmpty() ? QStringLiteral("main") : flowId;
    const QString normVp = viewportId.isEmpty() ? QStringLiteral("main") : viewportId;
    return normFlow + QLatin1Char('\x1f') + normVp;
}

bool ImageRefreshCoalescer::hasPending(const QString& viewportId) const {
    return hasPending(QStringLiteral("main"), viewportId);
}

bool ImageRefreshCoalescer::hasPending(const QString& flowId, const QString& viewportId) const {
    const Slot* slot = findSlot(flowId, viewportId);
    return slot && slot->hasPending;
}

quint64 ImageRefreshCoalescer::pendingFrameId(const QString& viewportId) const {
    return pendingFrameId(QStringLiteral("main"), viewportId);
}

quint64 ImageRefreshCoalescer::pendingFrameId(const QString& flowId, const QString& viewportId) const {
    const Slot* slot = findSlot(flowId, viewportId);
    return slot ? slot->pending.frameId : 0;
}

QString ImageRefreshCoalescer::pendingRunId(const QString& viewportId) const {
    return pendingRunId(QStringLiteral("main"), viewportId);
}

QString ImageRefreshCoalescer::pendingRunId(const QString& flowId, const QString& viewportId) const {
    const Slot* slot = findSlot(flowId, viewportId);
    return slot ? slot->pending.runId : QString();
}

ImageRefreshCoalescer::Slot& ImageRefreshCoalescer::slotFor(const QString& flowId, const QString& viewportId) {
    const QString key = slotKey(flowId, viewportId);
    auto it = m_slots.find(key);
    if (it != m_slots.end()) {
        return it.value();
    }
    Slot slot;
    slot.timer = new QTimer(this);
    slot.timer->setSingleShot(true);
    connect(slot.timer, &QTimer::timeout, this, [this, key]() { renderSlot(key); });
    return m_slots.insert(key, slot).value();
}

const ImageRefreshCoalescer::Slot* ImageRefreshCoalescer::findSlot(const QString& flowId,
                                                                   const QString& viewportId) const {
    const auto it = m_slots.constFind(slotKey(flowId, viewportId));
    return it == m_slots.constEnd() ? nullptr : &it.value();
}

} // namespace DeepLux
