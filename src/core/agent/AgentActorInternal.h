#pragma once

#include "AgentActor.h"
#include "common/Logger.h"
#include "common/Types.h"
#include "interface/IModule.h"
#include "manager/GlobalVarManager.h"
#include "model/ImageData.h"
#include "model/Project.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariant>

namespace DeepLux {

class FlowExecutionService;
struct SamPredictOutcome;

namespace AgentActorDetail {

constexpr int kOutputResponseLimit = 65536;
constexpr int kDefaultOutputPageSize = 100;
constexpr int kMaxOutputPageSize = 1000;
constexpr int kMaxAgentCycleIterations = 10;

struct ParamNormalizeResult {
    bool ok = false;
    QJsonValue value;
    QString error;
};

struct NodeRef {
    QString runtimeName; // 引擎侧运行名（§4.0 解析规则）
    QString instanceId;  // 工程实例 id
    QString nodeName;    // 工程显示名
    QString moduleId;
};

struct PortOutputsPayload {
    QJsonObject outputs;
    QStringList unsupported;
};

void ensureAgentResources();

QJsonObject dataSourceFileSnapshot(const QString& path);
bool sameDataSourceFileSnapshot(const QJsonObject& approved, const QJsonObject& current);
QByteArray dataSourceImportProjectFingerprint(QJsonObject projectJson);
bool hasSafeSourceImageId(const ImageCoordinateProvenance& provenance);
QJsonObject detectionToJson(const Detection& detection, const ImageCoordinateProvenance& provenance);
QJsonObject imageOutputSummary(const ImageData& image);
QJsonValue outputValueToJson(const QVariant& value, bool* supported,
                             const ImageCoordinateProvenance& imageProvenance = ImageCoordinateProvenance());
bool waitForServiceIdleViaEvents(FlowExecutionService& service, int timeoutMs);
QString validationError(const QString& toolName, const QJsonObject& params);
QJsonObject makeToolError(const QString& message, const QString& errorCode, bool retryable = false,
                          const QJsonObject& details = QJsonObject());
QJsonObject makeSamUncertainToolResult(const SamPredictOutcome& outcome);
QString validationErrorCode(const QString& message);
QJsonObject makeToolValidationError(const QString& toolName, const QString& message);
QJsonObject makeSkippedToolError(const QString& toolName, const QString& message, const QString& failedCallId);
QJsonObject toolNoOp(const QString& reason);
const PortSpec* findPort(const QList<PortSpec>& ports, const QString& id);
bool portTypesCompatible(const PortSpec& output, const PortSpec& input);
QJsonArray portSpecsToJson(const QList<PortSpec>& ports);
QList<PortSpec> resolveModuleOutputPorts(const ModuleInstance& instance, const PluginInfo& fallbackInfo);
QByteArray projectFingerprint(const Project* project);
bool isAgentVariableType(VarDataType type);
QJsonValue variableValueToJson(const QVariant& value);
bool jsonValueToVariableValue(VarDataType type, const QJsonValue& json, QVariant& value, QString& errorCode);
QJsonObject variableDto(const GlobalVariableSnapshot& snapshot, bool includeValue);
QJsonObject errorObject(const QString& error, const QString& code);
QJsonObject invalidParameter(const QString& error, const QString& parameter);
QString scalarToString(const QJsonValue& value);
QJsonObject mergedParams(IModule* mod, const ModuleInstance& inst);
ParamNormalizeResult normalizeParamValue(IModule* mod, const ModuleInstance& inst, const QString& key,
                                         const QJsonValue& raw);
bool resolveProjectModule(const Project* project, const QString& nodeName, ModuleInstance* out);
bool resolveNodeRef(const Project* project, const QString& nodeName, NodeRef* ref);
bool serializePortValue(const QVariant& value, QJsonValue* out);
PortOutputsPayload serializePortOutputs(const PortValueMap& ports);
QString logLevelName(LogLevel level);

} // namespace AgentActorDetail

} // namespace DeepLux
