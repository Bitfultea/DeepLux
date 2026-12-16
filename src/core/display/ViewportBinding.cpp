#include "ViewportBinding.h"

#include <QJsonArray>

namespace DeepLux {

namespace {

QString sourceModeToString(ViewportSourceMode mode) {
    switch (mode) {
    case ViewportSourceMode::PinnedNode:
        return QStringLiteral("pinned");
    case ViewportSourceMode::FlowOverview:
        return QStringLiteral("overview");
    case ViewportSourceMode::FollowSelection:
    default:
        return QStringLiteral("follow");
    }
}

ViewportSourceMode sourceModeFromString(const QString& text) {
    if (text == QLatin1String("pinned")) {
        return ViewportSourceMode::PinnedNode;
    }
    if (text == QLatin1String("overview")) {
        return ViewportSourceMode::FlowOverview;
    }
    return ViewportSourceMode::FollowSelection;
}

} // namespace

QJsonObject ViewportBinding::toJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("viewportId"), viewportId);
    obj.insert(QStringLiteral("flowId"), flowId.isEmpty() ? QStringLiteral("main") : flowId);
    obj.insert(QStringLiteral("sourceMode"), sourceModeToString(sourceMode));
    if (!pinnedNodeId.isEmpty()) {
        obj.insert(QStringLiteral("pinnedNodeId"), pinnedNodeId);
    }
    if (!pinnedRegionId.isEmpty()) {
        obj.insert(QStringLiteral("pinnedRegionId"), pinnedRegionId);
    }
    if (!visibleLayers.isEmpty()) {
        QJsonArray layers;
        for (SceneLayer layer : visibleLayers) {
            layers.append(static_cast<int>(layer));
        }
        obj.insert(QStringLiteral("visibleLayers"), layers);
    }
    obj.insert(QStringLiteral("desaturateBaseMediaInOverview"), desaturateBaseMediaInOverview);
    obj.insert(QStringLiteral("shareHeatmapColorScale"), shareHeatmapColorScale);
    return obj;
}

ViewportBinding ViewportBinding::fromJson(const QJsonObject& json) {
    ViewportBinding binding;
    binding.viewportId = json.value(QStringLiteral("viewportId")).toString();
    binding.flowId = json.value(QStringLiteral("flowId")).toString(QStringLiteral("main"));
    if (binding.flowId.isEmpty()) {
        binding.flowId = QStringLiteral("main");
    }
    binding.sourceMode = sourceModeFromString(json.value(QStringLiteral("sourceMode")).toString());
    binding.pinnedNodeId = json.value(QStringLiteral("pinnedNodeId")).toString();
    binding.pinnedRegionId = json.value(QStringLiteral("pinnedRegionId")).toString();
    for (const QJsonValue& val : json.value(QStringLiteral("visibleLayers")).toArray()) {
        const int raw = val.toInt(-1);
        if (raw >= static_cast<int>(SceneLayer::BaseMedia) && raw <= static_cast<int>(SceneLayer::Callout)) {
            binding.visibleLayers.insert(static_cast<SceneLayer>(raw));
        }
    }
    binding.desaturateBaseMediaInOverview = json.value(QStringLiteral("desaturateBaseMediaInOverview")).toBool(true);
    binding.shareHeatmapColorScale = json.value(QStringLiteral("shareHeatmapColorScale")).toBool(true);
    return binding;
}

} // namespace DeepLux
