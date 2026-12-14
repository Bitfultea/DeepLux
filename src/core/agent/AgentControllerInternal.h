#pragma once

#include "AgentController.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace DeepLux {

class AgentActor;
class Project;

namespace AgentControllerDetail {

constexpr int kMaxAgentToolTurns = 20;
constexpr int kMaxToolCallsPerTurn = 10;
constexpr int kMaxParameterCorrectionRetries = 3;
constexpr int kMaxImageAttachments = 4;
constexpr qint64 kMaxImageAttachmentBytes = 8LL * 1024 * 1024;
constexpr int kMaxToolImagesPerTurn = 2;
constexpr int kMaxToolImageLongEdge = 1280;
constexpr qint64 kMaxToolImageBytes = 4LL * 1024 * 1024;

struct ToolOutcome {
    QString callId;
    QString toolName;
    QJsonObject result;
    bool executed = false;
    bool denied = false;
};

int takeElapsedMs(QJsonObject& result);
bool isImageProducingTool(const QString& toolName);
QString batchFailureSummary(const QString& heading, const QList<ToolOutcome>& outcomes, bool sideEffectsMayRemain);
bool isReadOnlyToolName(const QString& toolName);
QString toolCallName(const QJsonObject& tc);
QString permissionLevelName(AgentController::PermissionLevel level);
QJsonObject toolCallParams(const QJsonObject& tc, bool* valid = nullptr);
QJsonArray pendingToolCallsForUiAndBridge(const QJsonArray& calls);
QJsonObject preConfirmationParameterError(const QString& toolName, const QJsonObject& params);
QString compactAuditParams(const QString& toolName, const QJsonObject& params);
QString compactAuditResultParams(const QString& toolName, const QJsonObject& params, const QJsonObject& result);
QString variableSnapshotKey(int callIndex);
QJsonArray uniqueToolCallIds(const QJsonArray& calls);
bool isDangerousToolName(const QString& toolName);
bool isExecutionEntryPoint(const QString& toolName, const QJsonObject& params = {});
bool isUndoCapableToolName(const QString& toolName);
bool isUndoableChange(const QString& toolName, const QJsonObject& result);
QString confirmedToolAuditOutcome(const QJsonObject& result);
QString safeSamServerOrigin(const QString& serverUrl);
QString resolvedFileTargetPath(const QString& configuredPath);
bool hasImplicitProjectSaveTarget(const QString& toolName, const QJsonObject& params, const Project* project);
bool pluginLifecycleTargetsAreHashable(const QJsonObject& targets);
bool containsInvalidatedExecutionImageSnapshot(const QJsonObject& targets);
QByteArray projectFingerprint(const Project* proj);
QJsonObject cameraCycleCapabilitySnapshot(const Project* project);
QJsonObject cameraExecutionSnapshot(const QString& toolName, const Project* project);
QJsonObject fileTargetPathsForCalls(const QJsonArray& calls, const Project* project);
QJsonObject executionSideEffectAuthorization(const QJsonObject& call, const QString& confirmationId,
                                             const QJsonObject& frozenTargets);
QStringList sideEffectsForToolCall(
    const QString& toolName, const QJsonObject& params, const QJsonObject& frozenFileTargets = QJsonObject(),
    const QString& directFileTarget = QString(), const QJsonObject& samImageSnapshot = QJsonObject(),
    const QJsonObject& cameraSnapshot = QJsonObject(), const QJsonObject& projectInputSnapshot = QJsonObject(),
    const QJsonObject& knowledgeSnapshot = QJsonObject(), const QJsonObject& dataSourceImportSnapshot = QJsonObject());
QJsonObject deniedToolResult(const QString& toolName, const QString& levelName, const AgentActor* actor,
                             const QJsonObject& params);
QJsonObject makeToolCall(const QString& toolName, const QJsonObject& params);

} // namespace AgentControllerDetail

} // namespace DeepLux
